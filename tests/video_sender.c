#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "video_sender.h"


#include "capture.h"
#include "encoder.h"
#include "log.h"
#include "scale.h"
#include "test_pattern.h"
#include "video_packet.h"

bool capture_next(capture_t *capture, capture_frame_t *frame, char *error, size_t error_size)
{
  (void)capture;
  (void)frame;
  (void)error;
  (void)error_size;
  return false;
}

bool encoder_encode(encoder_t *encoder, const uint8_t *bgra, size_t stride, const uint8_t **data,
                    size_t *size, bool *keyframe)
{
  (void)encoder;
  (void)bgra;
  (void)stride;
  (void)data;
  (void)size;
  (void)keyframe;
  return false;
}

void scale_bgra_to(const uint8_t *source, uint32_t source_width, uint32_t source_height,
                   size_t source_stride, uint8_t *target, uint32_t target_width,
                   uint32_t target_height)
{
  (void)source;
  (void)source_width;
  (void)source_height;
  (void)source_stride;
  (void)target;
  (void)target_width;
  (void)target_height;
}

size_t video_packet_count(size_t frame_size, size_t packet_size)
{
  (void)frame_size;
  (void)packet_size;
  return 0;
}

bool video_packet_build(const video_packet_state_t *state, const unsigned char *frame_data,
                        size_t frame_size, size_t packet_index, size_t packet_count,
                        unsigned char *output, size_t capacity, video_packet_result_t *result)
{
  (void)state;
  (void)frame_data;
  (void)frame_size;
  (void)packet_index;
  (void)packet_count;
  (void)output;
  (void)capacity;
  (void)result;
  return false;
}

const test_pattern_frame_t *test_pattern_frames(void)
{
  return NULL;
}

int test_pattern_frame_count(void)
{
  return 0;
}

void log_message(log_level_t level, const char *format, ...)
{
  (void)level;
  (void)format;
}

static int g_failures;

static void check(bool condition, const char *description)
{
  if (!condition) {
    printf("FAIL: %s\n", description);
    g_failures++;
  }
}

int main(void)
{
  char error[256];
  error[0] = '\0';

  capture_t *fake_capture = (capture_t *)&g_failures;
  encoder_t *fake_encoder = (encoder_t *)&error;

  video_sender_config_t canned;
  memset(&canned, 0, sizeof canned);
  canned.fps = 60;
  canned.frame_width = 1280;
  canned.frame_height = 720;
  canned.packet_size = 1024;

  video_sender_t *sender = video_sender_create(&canned, error, sizeof error);
  check(sender != NULL, "a canned sender is created");
  check(!video_sender_is_live(sender), "a sender without devices is not live");
  video_sender_destroy(sender);

  video_sender_config_t live = canned;
  live.capture = fake_capture;
  live.encoder = fake_encoder;

  sender = video_sender_create(&live, error, sizeof error);
  check(sender != NULL, "a live sender is created");
  check(video_sender_is_live(sender), "a sender with a capture and an encoder is live");
  video_sender_destroy(sender);

  video_sender_config_t half = canned;
  half.capture = fake_capture;

  sender = video_sender_create(&half, error, sizeof error);
  check(sender != NULL, "a sender with only a capture is created");
  check(!video_sender_is_live(sender), "a sender with only a capture is not live");
  video_sender_destroy(sender);

  video_sender_config_t oversized = live;
  oversized.frame_width = 100000;
  error[0] = '\0';
  sender = video_sender_create(&oversized, error, sizeof error);
  check(sender == NULL, "a live sender refuses an impossible width");
  check(strstr(error, "cannot encode") != NULL, "the refusal names the size");

  if (g_failures == 0) {
    printf("video_sender: ALL OK\n");
    return 0;
  }
  printf("video_sender: %d failure(s)\n", g_failures);
  return 1;
}
