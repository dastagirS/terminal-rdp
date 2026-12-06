#include "video_sender.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "log.h"
#include "test_pattern.h"
#include "scale.h"
#include "video_packet.h"

enum {

  kNanosecondsPerSecond = 1000000000,

  kRtpClockHz = 90000,
  kSsrc = 0x54445250,
  kFrameTypeIdr = 2,
  kFrameTypePFrame = 1,
};

static const int kPacketBufferBytes = 2048;

enum {
  kLiveErrorMax = 256,
  kEncodeWidthMin = 16,
  kEncodeWidthMax = 7680,
  kEncodeHeightMax = 4320,
};

struct video_sender {
  int fd;
  struct sockaddr_in target;
  bool has_peer;
  int fps;
  size_t packet_size;
  capture_t *capture;
  encoder_t *encoder;
  uint32_t encode_width;
  uint32_t encode_height;
  uint8_t *scaled;
  pthread_t thread;
  atomic_bool stop;
  atomic_bool running;
  atomic_ullong frames_sent;
  atomic_ullong bytes_sent;
};

static void now_monotonic(struct timespec *value)
{
  clock_gettime(CLOCK_MONOTONIC, value);
}

static int64_t nanoseconds_since(const struct timespec *start, const struct timespec *now)
{
  return (int64_t)(now->tv_sec - start->tv_sec) * kNanosecondsPerSecond +
         (int64_t)(now->tv_nsec - start->tv_nsec);
}

static void sleep_nanoseconds(int64_t duration)
{
  if (duration <= 0) {
    return;
  }
  struct timespec request;
  request.tv_sec = (time_t)(duration / kNanosecondsPerSecond);
  request.tv_nsec = (long)(duration % kNanosecondsPerSecond);

  nanosleep(&request, NULL);
}

static bool send_picture(video_sender_t *sender, const unsigned char *data, size_t size,
                         bool keyframe, uint32_t frame_index, uint16_t *sequence_number,
                         uint32_t *stream_packet_index, unsigned char *packet) {
  size_t count = video_packet_count(size, sender->packet_size);
  if (count == 0) {
    log_error("video: a frame needs more than %d packets", VIDEO_MAX_PACKETS_PER_FRAME);
    return false;
  }
  const uint32_t timestamp_step = kRtpClockHz / (uint32_t)sender->fps;
  video_packet_state_t state;
  memset(&state, 0, sizeof(state));
  state.packet_size = sender->packet_size;
  state.ssrc = kSsrc;
  state.frame_index = frame_index;
  state.timestamp = frame_index * timestamp_step;
  state.frame_type = keyframe ? kFrameTypeIdr : kFrameTypePFrame;

  for (size_t index = 0; index < count; index++) {
    video_packet_result_t result;
    state.sequence_number = *sequence_number;
    state.stream_packet_index = *stream_packet_index;
    if (!video_packet_build(&state, data, size, index, count, packet, kPacketBufferBytes,
                            &result)) {
      log_error("video: cannot build packet %zu of frame %u", index, (unsigned int)frame_index);
      return false;
    }
    ssize_t written = sendto(sender->fd, packet, result.length, 0,
                             (struct sockaddr *)&sender->target, sizeof(sender->target));
    if (written != (ssize_t)result.length) {
      return false;
    }
    (*sequence_number)++;
    (*stream_packet_index)++;
    atomic_fetch_add(&sender->bytes_sent, (unsigned long long)result.length);
  }
  atomic_fetch_add(&sender->frames_sent, 1);
  return true;
}

bool video_sender_is_live(const video_sender_t *sender) {
  if (sender == NULL) {
    return false;
  }
  return sender->capture != NULL && sender->encoder != NULL;
}

static void *sender_thread(void *context)
{
  video_sender_t *sender = context;
  const test_pattern_frame_t *frames = test_pattern_frames();
  const int frame_count = test_pattern_frame_count();
  if (!video_sender_is_live(sender) && frame_count <= 0) {
    atomic_store(&sender->running, false);
    return NULL;
  }

  unsigned char packet[kPacketBufferBytes];
  unsigned char inbound[512];
  struct timespec start;
  now_monotonic(&start);

  uint32_t frame_index = 0;
  uint16_t sequence_number = 0;
  uint32_t stream_packet_index = 0;
  const int64_t frame_interval_ns = kNanosecondsPerSecond / sender->fps;

  while (!atomic_load(&sender->stop)) {

    for (;;) {
      struct sockaddr_in source;
      socklen_t source_length = sizeof(source);
      ssize_t received = recvfrom(sender->fd, inbound, sizeof(inbound), MSG_DONTWAIT,
                                  (struct sockaddr *)&source, &source_length);
      if (received < 0) {
        break;
      }
      if (!sender->has_peer) {
        char address[INET_ADDRSTRLEN];
        if (inet_ntop(AF_INET, &source.sin_addr, address, sizeof(address)) != NULL) {
          log_info("video: client listening at %s:%u", address, ntohs(source.sin_port));
        }
        sender->has_peer = true;
      }
      sender->target = source;
    }

    if (!sender->has_peer) {

      sleep_nanoseconds(frame_interval_ns);
      continue;
    }

    if (video_sender_is_live(sender)) {
      capture_frame_t picture;
      memset(&picture, 0, sizeof(picture));
      char live_error[kLiveErrorMax];
      live_error[0] = '\0';
      if (!capture_next(sender->capture, &picture, live_error, sizeof(live_error))) {
        log_error("capture: %s", live_error);
        break;
      }
      const uint8_t *pixels = picture.bgra;
      size_t stride = picture.stride;
      if (picture.width != sender->encode_width || picture.height != sender->encode_height) {
        if (sender->scaled == NULL) {
          log_error("video: no scale buffer for %ux%u", sender->encode_width,
                    sender->encode_height);
          break;
        }
        scale_bgra_to(picture.bgra, picture.width, picture.height, picture.stride, sender->scaled,
                      sender->encode_width, sender->encode_height);
        pixels = sender->scaled;
        stride = (size_t)sender->encode_width * 4;
      }
      const uint8_t *encoded = NULL;
      size_t encoded_size = 0;
      bool keyframe = false;
      if (encoder_encode(sender->encoder, pixels, stride, &encoded, &encoded_size, &keyframe)) {
        if (!send_picture(sender, encoded, encoded_size, keyframe, frame_index, &sequence_number,
                          &stream_packet_index, packet)) {
          break;
        }
      }
    } else {
      const test_pattern_frame_t *frame = &frames[frame_index % frame_count];
      if (!send_picture(sender, frame->data, frame->size, frame->keyframe, frame_index,
                        &sequence_number, &stream_packet_index, packet)) {
        break;
      }
    }

    frame_index++;

    int64_t due = (int64_t)frame_index * frame_interval_ns;
    struct timespec now;
    now_monotonic(&now);
    int64_t remaining = due - nanoseconds_since(&start, &now);
    sleep_nanoseconds(remaining);
  }

  atomic_store(&sender->running, false);
  return NULL;
}

video_sender_t *video_sender_create(const video_sender_config_t *config, char *error,
                                    size_t error_size)
{
  if (config == NULL) {
    snprintf(error, error_size, "video sender needs a configuration");
    return NULL;
  }
  if (config->fps <= 0 || config->fps > 240) {
    snprintf(error, error_size, "video sender needs a frame rate between 1 and 240");
    return NULL;
  }

  video_sender_t *sender = calloc(1, sizeof(*sender));
  if (sender == NULL) {
    snprintf(error, error_size, "out of memory for the video sender");
    return NULL;
  }
  sender->fd = -1;
  sender->fps = config->fps;
  sender->packet_size = config->packet_size;
  sender->capture = config->capture;
  sender->encoder = config->encoder;
  sender->encode_width = (uint32_t)config->frame_width;
  sender->encode_height = (uint32_t)config->frame_height;
  if (sender->capture != NULL && sender->encoder != NULL) {
    if (config->frame_width < kEncodeWidthMin || config->frame_width > kEncodeWidthMax ||
        config->frame_height < kEncodeWidthMin || config->frame_height > kEncodeHeightMax) {
      snprintf(error, error_size, "video: cannot encode %dx%d", config->frame_width,
               config->frame_height);
      free(sender);
      return NULL;
    }
    size_t scale_bytes = (size_t)config->frame_width * (size_t)config->frame_height * 4;
    sender->scaled = malloc(scale_bytes);
    if (sender->scaled == NULL) {
      snprintf(error, error_size, "out of memory for the %dx%d scale buffer",
               config->frame_width, config->frame_height);
      free(sender);
      return NULL;
    }
  }

  sender->fd = socket(AF_INET, SOCK_DGRAM, 0);
  if (sender->fd < 0) {
    snprintf(error, error_size, "video: cannot create a socket: %s", strerror(errno));
    free(sender->scaled);
  free(sender);
    return NULL;
  }

  int reuse = 1;
  setsockopt(sender->fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
  struct sockaddr_in local;
  memset(&local, 0, sizeof(local));
  local.sin_family = AF_INET;
  local.sin_addr.s_addr = htonl(INADDR_ANY);
  local.sin_port = htons(config->listen_port);
  if (bind(sender->fd, (struct sockaddr *)&local, sizeof(local)) != 0) {
    snprintf(error, error_size, "video: cannot bind udp port %u: %s", config->listen_port,
             strerror(errno));
    close(sender->fd);
    free(sender->scaled);
  free(sender);
    return NULL;
  }
  memset(&sender->target, 0, sizeof(sender->target));
  sender->target.sin_family = AF_INET;
  sender->has_peer = false;

  atomic_init(&sender->stop, false);
  atomic_init(&sender->running, false);
  atomic_init(&sender->frames_sent, 0);
  atomic_init(&sender->bytes_sent, 0);
  return sender;
}

bool video_sender_start(video_sender_t *sender, char *error, size_t error_size)
{
  if (sender == NULL) {
    snprintf(error, error_size, "video sender is missing");
    return false;
  }
  atomic_store(&sender->stop, false);
  atomic_store(&sender->running, true);
  if (pthread_create(&sender->thread, NULL, sender_thread, sender) != 0) {
    atomic_store(&sender->running, false);
    snprintf(error, error_size, "video: cannot start the sending thread");
    return false;
  }
  return true;
}

void video_sender_stop(video_sender_t *sender)
{
  if (sender == NULL || !atomic_load(&sender->running)) {
    return;
  }
  atomic_store(&sender->stop, true);
  pthread_join(sender->thread, NULL);
  atomic_store(&sender->running, false);
}

void video_sender_destroy(video_sender_t *sender)
{
  if (sender == NULL) {
    return;
  }
  video_sender_stop(sender);
  if (sender->fd >= 0) {
    close(sender->fd);
    sender->fd = -1;
  }
  log_info("video: sent %llu frames, %llu bytes",

           (unsigned long long)atomic_load(&sender->frames_sent),
           (unsigned long long)atomic_load(&sender->bytes_sent));
  free(sender->scaled);
  free(sender);
}

bool video_sender_running(const video_sender_t *sender)
{
  return sender != NULL && atomic_load(&((video_sender_t *)sender)->running);
}

uint64_t video_sender_frames_sent(const video_sender_t *sender)
{
  return sender == NULL ? 0 : atomic_load(&((video_sender_t *)sender)->frames_sent);
}

uint64_t video_sender_bytes_sent(const video_sender_t *sender)
{
  return sender == NULL ? 0 : atomic_load(&((video_sender_t *)sender)->bytes_sent);
}
