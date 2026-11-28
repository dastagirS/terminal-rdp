// Session handshake and video ingestion via moonlight-common-c.
//
// This ticket connects and drains frames. The renderer is a pull renderer that
// completes every frame immediately, which exercises the real receive path
// (encrypted control stream, encrypted RTSP, depacketisation, FEC) with no
// decoder in the way. Decoding and painting arrive with the decoder/presenter
// tickets.

#include "stream.h"

#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "Limelight.h"
#include "terminal_input.h"
#include "decoder.h"
#include "http.h"
#include "log.h"
#include "memory.h"
#include "presenter.h"

// 1024 avoids MTU problems on paths where Moonlight's connection test would
// otherwise choose a larger packet size. Bitrate travels over RTSP, not /launch.
static const int kPacketSize = 1024;
static const int kBitrateDefaultKbps = 5000;
static const int kStatsIntervalSeconds = 2;
static const long kPollSleepNanoseconds = 2 * 1000 * 1000;
// Frames consumed per loop pass before painting. Consuming the whole backlog and
// painting only the newest keeps latency bounded without ever dropping an encoded
// frame: skipping one breaks the decoder's reference chain, and every frame after
// it is then undecodable until a fresh keyframe arrives.
static const int kMaxDrainPerPass = 16;

typedef struct {
  bool active;
  volatile sig_atomic_t interrupted;
  bool terminated;
  int termination_error;
  char stage_failure[MAX_TEXT * 2];

  int video_format;
  int width;
  int height;
  int fps;

  unsigned long long frames;
  unsigned long long idr_frames;
  unsigned long long bytes;
  unsigned long long frames_at_last_stats;
  unsigned long long bytes_at_last_stats;
  unsigned long long painted_at_last_stats;
  double paint_ms_at_last_stats;

  decoder_t *decoder;
  presenter_t *presenter;
  bool painting;
  unsigned long long decoded;
  unsigned long long painted;
  unsigned long long coalesced;
  double paint_ms_total;
  // Newest decoded frame, held until the loop paints it.
  CVPixelBufferRef pending_paint;
  double decode_ms_total;
  input_t *input;
  bool show_stats;

  bool verbose;
  struct timespec start_time;
  struct timespec last_stats_time;
} stream_state_t;

// The callbacks carry no user pointer (that is the common-c API) and
// LiStartConnection is not reentrant, so one session at a time is the contract.
static stream_state_t g_stream;

static double seconds_between(const struct timespec *from, const struct timespec *to)
{
  return (double)(to->tv_sec - from->tv_sec) + (double)(to->tv_nsec - from->tv_nsec) / 1e9;
}

static void now_monotonic(struct timespec *out)
{
  clock_gettime(CLOCK_MONOTONIC, out);
}

static void describe_port_flags(unsigned int port_flags, char *out, size_t out_size)
{
  if (port_flags == 0) {
    snprintf(out, out_size, "none");
    return;
  }
  LiStringifyPortFlags(port_flags, ", ", out, (int)out_size);
}

static void on_stage_starting(int stage)
{
  if (g_stream.verbose) {
    log_debug("stage: %s", LiGetStageName(stage));
  }
}

static void on_stage_failed(int stage, int error_code)
{
  char ports[128];
  describe_port_flags(LiGetPortFlagsFromStage(stage), ports, sizeof(ports));
  snprintf(g_stream.stage_failure, sizeof(g_stream.stage_failure), "%s failed (error %d, ports %s)",
           LiGetStageName(stage), error_code, ports);
}

static void on_connection_started(void)
{
  log_info("connected: %dx%d @%d fps", g_stream.width, g_stream.height, g_stream.fps);
}

static void on_connection_terminated(int error_code)
{
  g_stream.terminated = true;
  g_stream.termination_error = error_code;
  if (error_code == ML_ERROR_GRACEFUL_TERMINATION) {
    log_info("session ended by the host");
    return;
  }
  char ports[128];
  describe_port_flags(LiGetPortFlagsFromTerminationErrorCode(error_code), ports, sizeof(ports));
  log_error("session terminated (error %d, ports %s)", error_code, ports);
}

static void on_log_message(const char *format, ...)
{
  if (!g_stream.verbose) {
    return;
  }
  va_list arguments;
  va_start(arguments, format);
  char message[1024];
  vsnprintf(message, sizeof(message), format, arguments);
  log_debug("common-c: %s", message);
  va_end(arguments);
}

static void on_connection_status(int status)
{
  if (g_stream.verbose) {
    log_warn("connection status: %s", status == CONN_STATUS_POOR ? "poor" : "ok");
  }
}

static int on_video_setup(int video_format, int width, int height, int fps, void *context,
                          int dr_flags)
{
  (void)context;
  (void)dr_flags;
  g_stream.video_format = video_format;
  g_stream.width = width;
  g_stream.height = height;
  g_stream.fps = fps;
  return 0;
}

static void on_video_start(void) {}
static void on_video_stop(void) {}
static void on_video_cleanup(void) {}

static const char *video_format_name(int video_format)
{
  switch (video_format) {
    case VIDEO_FORMAT_H264:
      return "H.264";
    case VIDEO_FORMAT_H265:
      return "HEVC";
    default:
      return "unknown";
  }
}

static void on_decoded_frame(void *context, CVPixelBufferRef frame, uint64_t presentation_time_us)
{
  (void)presentation_time_us;
  stream_state_t *state = context;
  state->decoded++;
  // Without a terminal there is nothing to paint into, and writing kitty escapes
  // to a pipe would just corrupt the output.
  if (!state->painting || state->presenter == NULL) {
    return;
  }
  if (state->pending_paint != NULL) {
    CVPixelBufferRelease(state->pending_paint);
    state->coalesced++;
  }
  state->pending_paint = (CVPixelBufferRef)CFRetain(frame);
}

static void paint_pending_frame(void)
{
  if (g_stream.pending_paint == NULL) {
    return;
  }
  double milliseconds = presenter_draw(g_stream.presenter, g_stream.pending_paint);
  CVPixelBufferRelease(g_stream.pending_paint);
  g_stream.pending_paint = NULL;
  if (milliseconds >= 0) {
    g_stream.painted++;
    g_stream.paint_ms_total += milliseconds;
  }
}

static void print_progress(void)
{
  struct timespec now;
  now_monotonic(&now);
  double interval = seconds_between(&g_stream.last_stats_time, &now);
  if (interval < (double)kStatsIntervalSeconds) {
    return;
  }

  double elapsed = seconds_between(&g_stream.start_time, &now);
  double interval_fps = (double)(g_stream.frames - g_stream.frames_at_last_stats) / interval;
  double interval_mbps = (double)(g_stream.bytes - g_stream.bytes_at_last_stats) * 8.0 / interval / 1e6;
  uint32_t rtt = 0;
  uint32_t variance = 0;
  LiGetEstimatedRttInfo(&rtt, &variance);
  if (!g_stream.show_stats) {
    g_stream.last_stats_time = now;
    g_stream.frames_at_last_stats = g_stream.frames;
    g_stream.bytes_at_last_stats = g_stream.bytes;
    g_stream.painted_at_last_stats = g_stream.painted;
    g_stream.paint_ms_at_last_stats = g_stream.paint_ms_total;
    return;
  }
  // Interval deltas, not session averages: after a resize or a settings change a
  // session average hides what is happening now.
  unsigned long long painted_now = g_stream.painted - g_stream.painted_at_last_stats;
  double paint_total_now = g_stream.paint_ms_total - g_stream.paint_ms_at_last_stats;
  double paint_ms = painted_now > 0 ? paint_total_now / (double)painted_now : 0;
  double painted_fps = interval > 0 ? (double)painted_now / interval : 0;
  double decode_ms =
      g_stream.decoded > 0 ? g_stream.decode_ms_total / (double)g_stream.decoded : 0;
  double scale_ms = 0;
  double compress_ms = 0;
  double encode_ms = 0;
  if (g_stream.presenter != NULL) {
    presenter_timings(g_stream.presenter, &scale_ms, &compress_ms, &encode_ms);
  }
  log_info("[%6.1fs] host %.0f fps %.1f Mbps rtt %u+/-%u | painted %.0f fps at %.1f ms "
           "(scale %.1f compress %.1f encode %.1f) | decode %.1f | coalesced %llu | footprint %.1f MB",
           elapsed, interval_fps, interval_mbps, rtt, variance, painted_fps, paint_ms, scale_ms,
           compress_ms, encode_ms, decode_ms, g_stream.coalesced, (double)memory_sample() / 1e6);
  g_stream.last_stats_time = now;
  g_stream.frames_at_last_stats = g_stream.frames;
  g_stream.bytes_at_last_stats = g_stream.bytes;
  g_stream.painted_at_last_stats = g_stream.painted;
  g_stream.paint_ms_at_last_stats = g_stream.paint_ms_total;
}

static void print_rtp_stats(void)
{
  RTP_VIDEO_STATS video;
  memset(&video, 0, sizeof(video));
  LiGetRTPVideoStats(&video);
  log_info("rtp video: %u packets, %u fec, %u recovered, %u oos, %u invalid, %u fec invalid",
           video.packetCountVideo, video.packetCountFec, video.packetCountFecRecovered,
           video.packetCountOOS, video.packetCountInvalid, video.packetCountFecInvalid);
}

static void print_summary(void)
{
  struct timespec now;
  now_monotonic(&now);
  double elapsed = seconds_between(&g_stream.start_time, &now);
  double mbps = elapsed > 0 ? (double)g_stream.bytes * 8.0 / elapsed / 1e6 : 0;
  uint32_t rtt = 0;
  uint32_t variance = 0;
  LiGetEstimatedRttInfo(&rtt, &variance);
  log_info("summary: %llu frames (%llu keyframes), %.1f MB, %.1f Mbps over %.1fs, rtt %u+/-%u ms",
           g_stream.frames, g_stream.idr_frames, (double)g_stream.bytes / 1e6, mbps, elapsed, rtt,
           variance);
  double paint_ms = g_stream.painted > 0 ? g_stream.paint_ms_total / (double)g_stream.painted : 0;
  log_info("render: %llu decoded, %llu painted, %llu coalesced, %.1f ms per frame",
           g_stream.decoded, g_stream.painted, g_stream.coalesced, paint_ms);
  log_info("memory: footprint %.1f MB, peak %.1f MB", (double)memory_sample() / 1e6,
           (double)memory_footprint_peak_bytes() / 1e6);

  // Control-plane cost, which is where connection setup time actually goes before
  // any video arrives: DNS, TCP, TLS and HTTP are all measurable, the RTSP and
  // video stages only report progress.
  http_timings_t timings;
  unsigned long long requests = 0;
  http_timings_summary(&timings, &requests);
  if (requests > 0) {
    log_info("control plane: %llu requests, dns %.1f connect %.1f tls %.1f write %.1f ttfb %.1f "
             "total %.1f ms",
             requests, timings.dns_ms, timings.connect_ms, timings.tls_ms, timings.write_ms,
             timings.ttfb_ms, timings.total_ms);
  }
  if (g_stream.painting) {
    int width = 0;
    int height = 0;
    presenter_target_size(g_stream.presenter, &width, &height);
    log_info("painted at %dx%d", width, height);
  }
  print_rtp_stats();
}

static void handle_signal(int signal_number)
{
  (void)signal_number;
  g_stream.interrupted = 1;
}

static void install_signal_handlers(struct sigaction *previous_interrupt,
                                    struct sigaction *previous_terminate)
{
  struct sigaction action;
  memset(&action, 0, sizeof(action));
  action.sa_handler = handle_signal;
  sigemptyset(&action.sa_mask);
  sigaction(SIGINT, &action, previous_interrupt);
  sigaction(SIGTERM, &action, previous_terminate);
}

static void restore_signal_handlers(const struct sigaction *previous_interrupt,
                                    const struct sigaction *previous_terminate)
{
  sigaction(SIGINT, previous_interrupt, NULL);
  sigaction(SIGTERM, previous_terminate, NULL);
}

// Fits the pane's aspect into a sane encoder box. The host renders at this size,
// which is what keeps the frame edge-to-edge with neither crop nor bars: with a
// matching aspect the FIT mapping lands exactly on the pane.
static bool choose_pane_size(stream_request_t *request, int *pane_width, int *pane_height)
{
  presenter_geometry_t geometry;
  if (!presenter_measure(&geometry)) {
    return false;
  }

  int area_width = geometry.pixel_width;
  int area_height = geometry.pixel_height;
  if ((area_width <= 0 || area_height <= 0) && geometry.cell_width > 0 &&
      geometry.cell_height > 0) {
    area_width = geometry.cell_width * geometry.columns;
    area_height = geometry.cell_height * geometry.rows;
  }
  if (area_width <= 0 || area_height <= 0) {
    return false;
  }

  // Ask for the pane's own size so the stream is drawn 1:1: no upscaling blur,
  // no aspect mismatch that would force a crop or bars. Only clamp exotic panes.
  const double max_width = 1920.0;
  const double max_height = 1920.0;
  double scale_x = max_width / (double)area_width;
  double scale_y = max_height / (double)area_height;
  double scale = scale_x < scale_y ? scale_x : scale_y;
  if (scale > 1.0) {
    scale = 1.0;
  }

  int width = (int)((double)area_width * scale) & ~1;
  int height = (int)((double)area_height * scale) & ~1;
  if (width < 320) {
    width = 320;
  }
  if (height < 240) {
    height = 240;
  }
  request->width = width;
  request->height = height;
  *pane_width = area_width;
  *pane_height = area_height;
  return true;
}

static void on_input_key(void *context, int virtual_key, bool down, unsigned char modifiers)
{
  (void)context;
  LiSendKeyboardEvent((short)virtual_key, down ? KEY_ACTION_DOWN : KEY_ACTION_UP,
                      (char)modifiers);
}

static void on_input_position(void *context, int x, int y, int reference_width, int reference_height)
{
  (void)context;
  LiSendMousePositionEvent((short)x, (short)y, (short)reference_width, (short)reference_height);
}

static void on_input_button(void *context, int button, bool down)
{
  (void)context;
  LiSendMouseButtonEvent(down ? BUTTON_ACTION_PRESS : BUTTON_ACTION_RELEASE, button);
}

static void on_input_scroll(void *context, int amount)
{
  (void)context;
  LiSendHighResScrollEvent((short)amount);
}

static void on_input_text(void *context, const char *utf8)
{
  (void)context;
  LiSendUtf8TextEvent(utf8, (unsigned int)strlen(utf8));
}

static const input_sink_t kMoonlightSink = {
    on_input_key, on_input_position, on_input_button, on_input_scroll, on_input_text, NULL};

// Reads whatever the terminal has queued and forwards it. The tty is in raw mode
// with VMIN 0, so this never blocks the frame loop.
static void pump_input(const stream_options_t *options)
{
  if (g_stream.input == NULL || g_stream.presenter == NULL || !options->input_enabled) {
    return;
  }

  input_viewport_t viewport;
  memset(&viewport, 0, sizeof(viewport));
  presenter_geometry_t geometry = presenter_geometry(g_stream.presenter);
  viewport.columns = geometry.columns;
  viewport.rows = geometry.rows;
  viewport.pane_width = geometry.pixel_width;
  viewport.pane_height = geometry.pixel_height;
  presenter_drawn_rect(g_stream.presenter, &viewport.image_x, &viewport.image_y,
                       &viewport.image_width, &viewport.image_height);

  char bytes[256];
  for (int pass = 0; pass < 4; pass++) {
    ssize_t count = read(STDIN_FILENO, bytes, sizeof(bytes));
    if (count <= 0) {
      return;
    }
    input_feed(g_stream.input, bytes, (size_t)count, &viewport);
  }
}

static bool parse_rikey(const char *hex, unsigned char key[16])
{
  if (strlen(hex) != 32) {
    return false;
  }
  for (int index = 0; index < 16; index++) {
    unsigned int byte = 0;
    if (sscanf(hex + index * 2, "%2x", &byte) != 1) {
      return false;
    }
    key[index] = (unsigned char)byte;
  }
  return true;
}

// The RI key id goes into the first four IV bytes big-endian, which is how
// Moonlight derives the /launch rikeyid parameter back out of the IV.
static void rikey_id_to_iv(unsigned int rikey_id, unsigned char iv[16])
{
  memset(iv, 0, 16);
  iv[0] = (unsigned char)(rikey_id >> 24);
  iv[1] = (unsigned char)(rikey_id >> 16);
  iv[2] = (unsigned char)(rikey_id >> 8);
  iv[3] = (unsigned char)(rikey_id);
}

static int drain_frames(const stream_options_t *options)
{
  struct timespec sleep_time = {0, kPollSleepNanoseconds};

  for (;;) {
    if (g_stream.interrupted) {
      log_info("interrupted");
      return 2;
    }
    if (g_stream.terminated) {
      return g_stream.termination_error == ML_ERROR_GRACEFUL_TERMINATION ? 0 : 1;
    }
    pump_input(options);
    if (input_exit_requested(g_stream.input)) {
      log_info("input: Ctrl+] pressed, ending the session");
      return 0;
    }
    if (options->seconds > 0) {
      struct timespec now;
      now_monotonic(&now);
      if (seconds_between(&g_stream.start_time, &now) >= (double)options->seconds) {
        return 0;
      }
    }

    bool polled = false;
    for (int drained = 0; drained < kMaxDrainPerPass; drained++) {
      VIDEO_FRAME_HANDLE handle = NULL;
      PDECODE_UNIT unit = NULL;
      if (!LiPollNextVideoFrame(&handle, &unit)) {
        break;
      }
      polled = true;
      int decode_status = DR_OK;
      if (unit != NULL) {
        g_stream.frames++;
        if (unit->frameType == FRAME_TYPE_IDR) {
          g_stream.idr_frames++;
        }
        g_stream.bytes += (unsigned long long)unit->fullLength;

        if (g_stream.decoder != NULL) {
          struct timespec decode_start;
          now_monotonic(&decode_start);
          decode_status = decoder_decode(g_stream.decoder, unit, on_decoded_frame, &g_stream);
          struct timespec decode_end;
          now_monotonic(&decode_end);
          g_stream.decode_ms_total += seconds_between(&decode_start, &decode_end) * 1000.0;
          if (decode_status == DECODER_FATAL) {
            LiCompleteVideoFrame(handle, DR_OK);
            log_error("decoder failed irrecoverably");
            return 1;
          }
        }
      }
      LiCompleteVideoFrame(handle, decode_status);
    }

    if (polled) {
      // Painting once per pass, from the newest decoded frame, is what keeps a
      // burst of host frames from turning into a latency queue.
      paint_pending_frame();
    } else {
      // No frame from the host: repaint the last one if the pane changed size.
      // A static desktop produces no frames at all, so this is the common case.
      if (g_stream.painting && presenter_repaint(g_stream.presenter)) {
        LiRequestIdrFrame();
      }
      nanosleep(&sleep_time, NULL);
    }
    print_progress();
  }
}

int stream_run(const identity_t *identity, const host_entry_t *host, const app_entry_t *app,
               const stream_options_t *options, char *error, size_t error_size)
{
  if (g_stream.active) {
    snprintf(error, error_size, "a session is already running in this process");
    return 1;
  }
  memset(&g_stream, 0, sizeof(g_stream));
  g_stream.active = true;
  g_stream.verbose = options->verbose;
  g_stream.show_stats = options->show_stats;

  int status = 1;
  bool launched = false;
  struct sigaction previous_interrupt;
  struct sigaction previous_terminate;
  bool handlers_installed = false;
  bool started = false;
  char local_error[MAX_TEXT * 2];

  server_info_t info;
  if (!sunshine_server_info(identity, host, &info, local_error, sizeof(local_error))) {
    snprintf(error, error_size, "%s", local_error);
    goto done;
  }

  stream_request_t request = {options->width, options->height, options->fps};
  if (request.width <= 0 || request.height <= 0 || request.fps <= 0) {
    snprintf(error, error_size, "stream needs positive width, height and fps");
    goto done;
  }
  int pane_width = 0;
  int pane_height = 0;
  if (options->fit_pane && choose_pane_size(&request, &pane_width, &pane_height)) {
    log_info("pane is %dx%d px; requesting %dx%d from the host", pane_width, pane_height,
             request.width, request.height);
  }

  // Rejoining a session the host already considers ours keeps Sunshine from
  // tearing down a stream someone else is watching.
  const char *verb = strcmp(info.current_game, app->id) == 0 ? "resume" : "launch";
  stream_session_t session;
  if (!sunshine_start_app(identity, host, verb, atoi(app->id), &request, 0, NULL, &session,
                          local_error, sizeof(local_error))) {
    snprintf(error, error_size, "%s", local_error);
    goto done;
  }
  launched = strcmp(verb, "launch") == 0;

  STREAM_CONFIGURATION configuration;
  LiInitializeStreamConfiguration(&configuration);
  configuration.width = request.width;
  configuration.height = request.height;
  configuration.fps = request.fps;
  configuration.bitrate = options->bitrate > 0 ? options->bitrate : kBitrateDefaultKbps;
  configuration.packetSize = kPacketSize;
  configuration.streamingRemotely = STREAM_CFG_AUTO;
  configuration.audioConfiguration = AUDIO_CONFIGURATION_STEREO;
  // Only offer codecs the host says it can produce; a codec we advertise but the
  // host cannot encode makes the RTSP ANNOUNCE fail instead of falling back.
  int supported_formats = 0;
  if ((info.codec_mode_support & SCM_MASK_H264) != 0 || info.codec_mode_support == 0) {
    supported_formats |= VIDEO_FORMAT_H264;
  }
  if ((info.codec_mode_support & SCM_MASK_HEVC) != 0) {
    supported_formats |= VIDEO_FORMAT_H265;
  }
  const char *force_codec = getenv("TERMINAL_RDP_CODEC");
  if (force_codec != NULL && strcmp(force_codec, "h264") == 0) {
    supported_formats = VIDEO_FORMAT_H264;
  }
  configuration.supportedVideoFormats = supported_formats != 0 ? supported_formats : VIDEO_FORMAT_H264;
  configuration.clientRefreshRateX100 = request.fps * 100;
  configuration.colorSpace = COLORSPACE_REC_709;
  configuration.colorRange = COLOR_RANGE_LIMITED;
  configuration.encryptionFlags = ENCFLG_NONE;
  if (!parse_rikey(session.rikey, (unsigned char *)configuration.remoteInputAesKey)) {
    snprintf(error, error_size, "the launch reply carried an unusable rikey");
    goto done;
  }
  rikey_id_to_iv(session.rikey_id, (unsigned char *)configuration.remoteInputAesIv);

  if (info.version[0] == '\0') {
    snprintf(error, error_size, "%s did not report an appversion, which the handshake needs",
             host->name);
    goto done;
  }

  SERVER_INFORMATION server;
  LiInitializeServerInformation(&server);
  server.address = host->address;
  server.serverInfoAppVersion = info.version;
  server.rtspSessionUrl = session.session_url;
  // common-c refuses to start without a codec mask. Sunshine always reports one;
  // H.264 is the safe assumption if a host does not.
  server.serverCodecModeSupport = info.codec_mode_support != 0 ? info.codec_mode_support : SCM_H264;

  DECODER_RENDERER_CALLBACKS video;
  LiInitializeVideoCallbacks(&video);
  video.setup = on_video_setup;
  video.start = on_video_start;
  video.stop = on_video_stop;
  video.cleanup = on_video_cleanup;
  // Pull rendering means no submitDecodeUnit: common-c queues frames and we
  // drain them at our own pace, which is what a terminal presenter needs.
  video.submitDecodeUnit = NULL;
  video.capabilities = CAPABILITY_PULL_RENDERER;

  CONNECTION_LISTENER_CALLBACKS listeners;
  LiInitializeConnectionCallbacks(&listeners);
  listeners.stageStarting = on_stage_starting;
  listeners.stageFailed = on_stage_failed;
  listeners.connectionStarted = on_connection_started;
  listeners.connectionTerminated = on_connection_terminated;
  listeners.logMessage = on_log_message;
  listeners.connectionStatusUpdate = on_connection_status;

  install_signal_handlers(&previous_interrupt, &previous_terminate);
  handlers_installed = true;
  now_monotonic(&g_stream.start_time);
  g_stream.last_stats_time = g_stream.start_time;

  log_info("%s %s on %s: %dx%d @%d fps, %d kbps", verb, app->title, host->name,
          request.width, request.height, request.fps, configuration.bitrate);

  if (LiStartConnection(&server, &configuration, &listeners, &video, NULL, NULL, 0, NULL, 0) != 0) {
    snprintf(error, error_size, "%s", g_stream.stage_failure[0] != '\0' ? g_stream.stage_failure
                                                                       : "connection failed");
    goto done;
  }
  started = true;
  log_info("streaming %s at %dx%d", video_format_name(g_stream.video_format),
          g_stream.width, g_stream.height);

  char pipeline_error[MAX_TEXT * 2];
  g_stream.decoder = decoder_create(g_stream.video_format, g_stream.width, g_stream.height,
                                    pipeline_error, sizeof(pipeline_error));
  if (g_stream.decoder == NULL) {
    snprintf(error, error_size, "%s", pipeline_error);
    goto done;
  }
  g_stream.presenter = presenter_create(options->scale, options->transport, options->pixels_divisor,
                                       pipeline_error, sizeof(pipeline_error));
  if (g_stream.presenter != NULL) {
    if (presenter_begin(g_stream.presenter, pipeline_error, sizeof(pipeline_error))) {
      g_stream.painting = true;
      if (options->input_enabled) {
        g_stream.input = input_create(kMoonlightSink, pipeline_error, sizeof(pipeline_error));
        if (g_stream.input == NULL) {
          log_error("%s", pipeline_error);
        } else if (!input_begin(g_stream.input, pipeline_error, sizeof(pipeline_error))) {
          log_error("%s", pipeline_error);
          input_destroy(g_stream.input);
          g_stream.input = NULL;
        } else {
          log_info("input: mouse and keyboard forwarded; Ctrl+] ends the session");
        }
      }
      // Nothing may be printed from here on: text written over the image area
      // stays visible until the next frame repaints it.
    } else {
      // Headless run: decode and report, but leave the terminal alone.
      log_info("no terminal to paint into (%s); decoding only", pipeline_error);
    }
  }

  status = drain_frames(options);
  if (status == 1) {
    snprintf(error, error_size, "session ended with error %d", g_stream.termination_error);
  }

done:
  if (handlers_installed) {
    restore_signal_handlers(&previous_interrupt, &previous_terminate);
  }
  if (started) {
    // LiGetEstimatedRttInfo and the RTP statistics are only valid between
    // LiStartConnection and LiStopConnection, so read them first.
    print_summary();
    LiStopConnection();
  }
  if (g_stream.input != NULL) {
    input_end(g_stream.input);
    input_destroy(g_stream.input);
    g_stream.input = NULL;
  }
  if (g_stream.pending_paint != NULL) {
    CVPixelBufferRelease(g_stream.pending_paint);
    g_stream.pending_paint = NULL;
  }
  if (g_stream.painting) {
    presenter_end(g_stream.presenter);
  }
  presenter_destroy(g_stream.presenter);
  g_stream.presenter = NULL;
  decoder_destroy(g_stream.decoder);
  g_stream.decoder = NULL;

  // Sunshine keeps the app running after we disconnect unless told otherwise, so
  // release only the session we created. The cancel is unconditional because the
  // host reports no current game for a moment while it tears the stream down, and
  // gating on that check leaves the app pinned.
  if (launched) {
    char cancel_error[MAX_TEXT * 2];
    if (!sunshine_cancel(identity, host, cancel_error, sizeof(cancel_error))) {
      log_warn("could not release the host session: %s", cancel_error);
    }
  }

  g_stream.active = false;
  return status;
}
