// Kitty-graphics presenter.
//
// Frames arrive as CVPixelBuffers, get scaled to the terminal's pixel area with
// vImage, compressed with zlib and shipped as `\033_Ga=T,f=24,o=z` escapes in
// 4096-character chunks. Nothing here creates a window: the image is placed at
// the cursor with C=1, so successive frames replace each other in place.

#include "presenter.h"

#include "log.h"

#include <Accelerate/Accelerate.h>
#include <CoreFoundation/CoreFoundation.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#include <zlib.h>

#define IMAGE_ID 1
#define KITTY_CHUNK_CHARS 4096
#define KITTY_BASE64_CHUNK_BYTES (KITTY_CHUNK_CHARS / 4 * 3)
#define PROBE_TIMEOUT_MS 200
#define ZLIB_LEVEL 1

// Set by SIGWINCH: the pane changed size and the destination rectangle has to be
// recomputed before the next frame.
static volatile sig_atomic_t g_resize_pending;

static void handle_resize_signal(int signal_number)
{
  (void)signal_number;
  g_resize_pending = 1;
}

// The terminal's replies arrive on stdin. Leaving the tty in canonical mode with
// echo on makes those replies show up as text in the pane, so raw mode is held
// from the first query until the presenter is torn down.
static struct termios g_saved_termios;
static bool g_raw_active;

static void enter_raw_mode(void)
{
  if (g_raw_active || !isatty(STDIN_FILENO)) {
    return;
  }
  if (tcgetattr(STDIN_FILENO, &g_saved_termios) != 0) {
    return;
  }
  struct termios raw = g_saved_termios;
  raw.c_lflag &= (tcflag_t) ~(ICANON | ECHO);
  raw.c_cc[VMIN] = 0;
  raw.c_cc[VTIME] = 0;
  if (tcsetattr(STDIN_FILENO, TCSANOW, &raw) == 0) {
    g_raw_active = true;
  }
}

static void leave_raw_mode(void)
{
  if (!g_raw_active) {
    return;
  }
  tcsetattr(STDIN_FILENO, TCSANOW, &g_saved_termios);
  g_raw_active = false;
}

struct presenter {
  presenter_scale_t scale;
  presenter_transport_t transport;
  double scale_ms_total;
  double compress_ms_total;
  double encode_ms_total;
  double timings_frames;
  int pixels_divisor;
  int image_x;
  int image_y;
  int image_width;
  int image_height;
  presenter_geometry_t geometry;
  int target_width;
  int target_height;
  bool active;

  unsigned char *scaled_bgra;
  size_t scaled_capacity;
  unsigned char *rgb;
  size_t rgb_capacity;
  unsigned char *compressed;
  size_t compressed_capacity;
  unsigned char *encoded;
  size_t encoded_capacity;
  unsigned char *escape;
  size_t escape_capacity;
  // Kitty only answers when asked: q=2 suppresses everything but errors, which is
  // what a stream wants. The self-test asks for acknowledgements so it can prove
  // the terminal parsed the frames.
  int quiet_level;
  struct sigaction previous_resize;

  // Retained so a resize can be painted immediately instead of waiting for the
  // host to produce another frame.
  CVPixelBufferRef last_frame;
};

static void fill_geometry_from_ioctl(presenter_geometry_t *geometry)
{
  struct winsize size;
  if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &size) != 0) {
    return;
  }
  geometry->columns = size.ws_col;
  geometry->rows = size.ws_row;
  // ws_xpixel/ws_ypixel are frequently zero on macOS terminals.
  if (size.ws_xpixel > 0 && size.ws_ypixel > 0) {
    geometry->pixel_width = size.ws_xpixel;
    geometry->pixel_height = size.ws_ypixel;
  }
}

// Terminals answer two queries: CSI 4 ; height ; width t for the text area in
// pixels and CSI 6 ; height ; width t for one cell. Kitty/Ghostty implement both;
// anything else simply times out and we fall back to cell arithmetic.
static bool probe_terminal_pixels(presenter_geometry_t *geometry)
{
  if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO)) {
    return false;
  }

  enter_raw_mode();

  static const char request[] = "\033[14t\033[16t";
  ssize_t ignored = write(STDOUT_FILENO, request, sizeof(request) - 1);
  (void)ignored;

  char response[128];
  size_t filled = 0;
  bool window_seen = false;
  bool cell_seen = false;

  for (;;) {
    fd_set readable;
    FD_ZERO(&readable);
    FD_SET(STDIN_FILENO, &readable);
    struct timeval timeout = {0, PROBE_TIMEOUT_MS * 1000};
    int ready = select(STDIN_FILENO + 1, &readable, NULL, NULL, &timeout);
    if (ready <= 0 || filled >= sizeof(response) - 1) {
      break;
    }
    ssize_t bytes = read(STDIN_FILENO, response + filled, sizeof(response) - 1 - filled);
    if (bytes <= 0) {
      break;
    }
    filled += (size_t)bytes;
    response[filled] = '\0';

    int height = 0;
    int width = 0;
    if (!window_seen && sscanf(response, "\033[4;%d;%dt", &height, &width) == 2) {
      geometry->pixel_height = height;
      geometry->pixel_width = width;
      window_seen = true;
    }
    if (!cell_seen && sscanf(response, "\033[6;%d;%dt", &height, &width) == 2) {
      geometry->cell_height = height;
      geometry->cell_width = width;
      cell_seen = true;
    }
    if (window_seen || cell_seen) {
      break;
    }
  }

  return window_seen || cell_seen;
}

bool presenter_measure(presenter_geometry_t *geometry)
{
  memset(geometry, 0, sizeof(*geometry));
  fill_geometry_from_ioctl(geometry);

  // A pane created by a split reports 80x24 until the window lays it out; asking
  // the host for a mode based on that default would size the stream wrongly.
  const int settle_attempts = 6;
  for (int attempt = 0; attempt < settle_attempts; attempt++) {
    bool settled = geometry->columns != 80 || geometry->rows != 24;
    if (settled) {
      break;
    }
    struct timespec pause = {0, 100 * 1000 * 1000};
    nanosleep(&pause, NULL);
    fill_geometry_from_ioctl(geometry);
  }

  probe_terminal_pixels(geometry);
  return geometry->columns > 0 && geometry->rows > 0;
}

presenter_t *presenter_create(presenter_scale_t scale, presenter_transport_t transport,
                              int pixels_divisor, char *error, size_t error_size)
{
  presenter_t *presenter = calloc(1, sizeof(*presenter));
  if (presenter == NULL) {
    snprintf(error, error_size, "out of memory");
    return NULL;
  }
  presenter->scale = scale;
  presenter->transport = transport;
  presenter->pixels_divisor = pixels_divisor > 0 ? pixels_divisor : 1;
  presenter->quiet_level = 2;
  return presenter;
}

// Chooses the destination rectangle for a frame, plus the source crop COVER needs.
typedef struct {
  int target_width;
  int target_height;
  size_t crop_x;
  size_t crop_y;
  size_t crop_width;
  size_t crop_height;
} frame_mapping_t;

static frame_mapping_t compute_mapping(const presenter_t *presenter, int video_width,
                                       int video_height)
{
  const presenter_geometry_t *geometry = &presenter->geometry;
  frame_mapping_t mapping = {video_width, video_height, 0, 0, (size_t)video_width,
                             (size_t)video_height};

  int area_width = geometry->pixel_width;
  int area_height = geometry->pixel_height;
  if ((area_width <= 0 || area_height <= 0) && geometry->cell_width > 0 &&
      geometry->cell_height > 0 && geometry->columns > 0 && geometry->rows > 0) {
    area_width = geometry->cell_width * geometry->columns;
    area_height = geometry->cell_height * geometry->rows;
  }
  // Without a usable area, send native frames and let the terminal clip.
  if (area_width <= 0 || area_height <= 0) {
    return mapping;
  }

  if (presenter->scale == PRESENTER_SCALE_FILL) {
    mapping.target_width = area_width;
    mapping.target_height = area_height;
    return mapping;
  }

  double scale_x = (double)area_width / (double)video_width;
  double scale_y = (double)area_height / (double)video_height;

  if (presenter->scale == PRESENTER_SCALE_COVER) {
    // Scale so the smaller dimension covers the area, then crop the overflow
    // from the centre: no distortion, no bars.
    double scale = scale_x > scale_y ? scale_x : scale_y;
    size_t crop_width = (size_t)((double)area_width / scale);
    size_t crop_height = (size_t)((double)area_height / scale);
    if (crop_width > (size_t)video_width) {
      crop_width = (size_t)video_width;
    }
    if (crop_height > (size_t)video_height) {
      crop_height = (size_t)video_height;
    }
    mapping.crop_x = ((size_t)video_width - crop_width) / 2;
    mapping.crop_y = ((size_t)video_height - crop_height) / 2;
    mapping.crop_width = crop_width;
    mapping.crop_height = crop_height;
    mapping.target_width = area_width;
    mapping.target_height = area_height;
    return mapping;
  }

  // FIT fills the pane along the smaller ratio, so a zoomed pane gets a full-width
  // frame with bars only where the aspect differs. Upscaling costs sharpness but
  // keeps the whole desktop visible; refusing to upscale left a small frame
  // floating in a large pane.
  double scale = scale_x < scale_y ? scale_x : scale_y;
  mapping.target_width = (int)((double)video_width * scale);
  mapping.target_height = (int)((double)video_height * scale);
  if (mapping.target_width < 1) {
    mapping.target_width = video_width;
  }
  if (mapping.target_height < 1) {
    mapping.target_height = video_height;
  }
  return mapping;
}

static bool refresh_geometry(presenter_t *presenter, bool probe_pixels)
{
  presenter_geometry_t before = presenter->geometry;
  fill_geometry_from_ioctl(&presenter->geometry);
  if (probe_pixels) {
    probe_terminal_pixels(&presenter->geometry);
  }
  return presenter->geometry.columns != before.columns ||
         presenter->geometry.rows != before.rows ||
         presenter->geometry.pixel_width != before.pixel_width ||
         presenter->geometry.pixel_height != before.pixel_height;
}

bool presenter_begin(presenter_t *presenter, char *error, size_t error_size)
{
  if (presenter->active) {
    return true;
  }

  fill_geometry_from_ioctl(&presenter->geometry);
  probe_terminal_pixels(&presenter->geometry);
  if (presenter->geometry.columns <= 0 || presenter->geometry.rows <= 0) {
    snprintf(error, error_size, "not a terminal: cannot size frames");
    return false;
  }

  // Alternate screen keeps the conversation intact underneath the stream.
  struct sigaction resize_action;
  memset(&resize_action, 0, sizeof(resize_action));
  resize_action.sa_handler = handle_resize_signal;
  sigemptyset(&resize_action.sa_mask);
  sigaction(SIGWINCH, &resize_action, &presenter->previous_resize);

  static const char enter[] = "\033[?1049h\033[?25l\033[H\033[2J";
  if (write(STDOUT_FILENO, enter, sizeof(enter) - 1) < 0) {
    snprintf(error, error_size, "cannot write to the terminal");
    return false;
  }
  presenter->active = true;
  return true;
}

static bool reserve(unsigned char **buffer, size_t *capacity, size_t needed)
{
  if (needed <= *capacity) {
    return true;
  }
  unsigned char *grown = realloc(*buffer, needed);
  if (grown == NULL) {
    return false;
  }
  *buffer = grown;
  *capacity = needed;
  return true;
}

static size_t encode_base64(const unsigned char *input, size_t length, char *output)
{
  static const char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  size_t written = 0;
  size_t index = 0;
  for (; index + 2 < length; index += 3) {
    unsigned int group = ((unsigned int)input[index] << 16) | ((unsigned int)input[index + 1] << 8) |
                         input[index + 2];
    output[written++] = alphabet[(group >> 18) & 0x3F];
    output[written++] = alphabet[(group >> 12) & 0x3F];
    output[written++] = alphabet[(group >> 6) & 0x3F];
    output[written++] = alphabet[group & 0x3F];
  }
  if (index < length) {
    unsigned int group = (unsigned int)input[index] << 16;
    bool has_second = index + 1 < length;
    if (has_second) {
      group |= (unsigned int)input[index + 1] << 8;
    }
    output[written++] = alphabet[(group >> 18) & 0x3F];
    output[written++] = alphabet[(group >> 12) & 0x3F];
    output[written++] = has_second ? alphabet[(group >> 6) & 0x3F] : '=';
    output[written++] = '=';
  }
  return written;
}

static bool write_all(const char *data, size_t length)
{
  size_t written = 0;
  while (written < length) {
    ssize_t chunk = write(STDOUT_FILENO, data + written, length - written);
    if (chunk <= 0) {
      return false;
    }
    written += (size_t)chunk;
  }
  return true;
}

static double now_milliseconds(void)
{
  struct timespec timestamp;
  clock_gettime(CLOCK_MONOTONIC, &timestamp);
  return (double)timestamp.tv_sec * 1000.0 + (double)timestamp.tv_nsec / 1e6;
}

static bool scale_frame(presenter_t *presenter, CVPixelBufferRef frame,
                        const frame_mapping_t *mapping)
{
  if (CVPixelBufferLockBaseAddress(frame, kCVPixelBufferLock_ReadOnly) != kCVReturnSuccess) {
    return false;
  }


  size_t scaled_needed = (size_t)mapping->target_width * (size_t)mapping->target_height * 4;
  size_t rgb_needed = (size_t)mapping->target_width * (size_t)mapping->target_height * 3;
  if (!reserve(&presenter->scaled_bgra, &presenter->scaled_capacity, scaled_needed) ||
      !reserve(&presenter->rgb, &presenter->rgb_capacity, rgb_needed)) {
    CVPixelBufferUnlockBaseAddress(frame, kCVPixelBufferLock_ReadOnly);
    return false;
  }

  size_t row_bytes = CVPixelBufferGetBytesPerRow(frame);
  vImage_Buffer source = {
      .data = (unsigned char *)CVPixelBufferGetBaseAddress(frame) + mapping->crop_y * row_bytes +
              mapping->crop_x * 4,
      .height = mapping->crop_height,
      .width = mapping->crop_width,
      .rowBytes = row_bytes,
  };
  vImage_Buffer scaled = {
      .data = presenter->scaled_bgra,
      .height = (vImagePixelCount)mapping->target_height,
      .width = (vImagePixelCount)mapping->target_width,
      .rowBytes = (size_t)mapping->target_width * 4,
  };

  vImage_Error status = kvImageNoError;
  if (source.width == scaled.width && source.height == scaled.height) {
    status = vImageCopyBuffer(&source, &scaled, 4, kvImageNoFlags);
  } else {
    status = vImageScale_ARGB8888(&source, &scaled, NULL, kvImageNoFlags);
  }
  CVPixelBufferUnlockBaseAddress(frame, kCVPixelBufferLock_ReadOnly);
  if (status != kvImageNoError) {
    return false;
  }

  vImage_Buffer packed = {
      .data = presenter->rgb,
      .height = (vImagePixelCount)mapping->target_height,
      .width = (vImagePixelCount)mapping->target_width,
      .rowBytes = (size_t)mapping->target_width * 3,
  };
  return vImageConvert_BGRA8888toRGB888(&scaled, &packed, kvImageNoFlags) == kvImageNoError;
}

static double render_frame(presenter_t *presenter, CVPixelBufferRef frame)
{
  double started = now_milliseconds();

  // A resize changes the destination rectangle; re-read the terminal before
  // mapping this frame. The pixel probe is skipped when the cell grid did not
  // move, which keeps the common case to one ioctl.
  bool cells_changed = refresh_geometry(presenter, false);
  if (g_resize_pending || cells_changed) {
    // The cached pixel area belongs to the old grid, so ask the terminal again.
    // A pane created by a split starts at 80x24 and settles a moment later, which
    // is why this cannot be a one-off probe at begin.
    g_resize_pending = 0;
    probe_terminal_pixels(&presenter->geometry);
  }

  frame_mapping_t mapping =
      compute_mapping(presenter, (int)CVPixelBufferGetWidth(frame),
                      (int)CVPixelBufferGetHeight(frame));
  // The rectangle the frame must occupy on screen, before any divisor: this is
  // what the cell placement has to describe so the terminal can scale the
  // reduced image back up to the same area.
  int display_width = mapping.target_width;
  int display_height = mapping.target_height;
  // A divided image is placed by cell rectangle (centred); a full-size one is
  // drawn from the home position.
  presenter->image_width = display_width;
  presenter->image_height = display_height;
  presenter->image_x = 0;
  presenter->image_y = 0;
  if (presenter->pixels_divisor > 1 && presenter->geometry.pixel_width > 0 &&
      presenter->geometry.pixel_height > 0) {
    presenter->image_x = (presenter->geometry.pixel_width - display_width) / 2;
    presenter->image_y = (presenter->geometry.pixel_height - display_height) / 2;
  }
  if (presenter->pixels_divisor > 1) {
    // Draw at a fraction of the pane and let the terminal scale the image up to
    // the cell grid, which is the only cheap way to cut per-frame cost.
    mapping.target_width = mapping.target_width / presenter->pixels_divisor;
    mapping.target_height = mapping.target_height / presenter->pixels_divisor;
  }
  presenter->target_width = mapping.target_width;
  presenter->target_height = mapping.target_height;

  double scale_started = now_milliseconds();
  if (!scale_frame(presenter, frame, &mapping)) {
    return -1;
  }
  presenter->scale_ms_total += now_milliseconds() - scale_started;

  size_t raw_size = (size_t)mapping.target_width * (size_t)mapping.target_height * 3;
  double compress_started = now_milliseconds();
  size_t payload_size = raw_size;
  if (presenter->transport == PRESENTER_TRANSPORT_ZLIB) {
    uLongf compressed_size = compressBound((uLong)raw_size);
    if (!reserve(&presenter->compressed, &presenter->compressed_capacity, (size_t)compressed_size)) {
      return -1;
    }
    if (compress2(presenter->compressed, &compressed_size, presenter->rgb, (uLong)raw_size,
                  ZLIB_LEVEL) != Z_OK) {
      return -1;
    }
    payload_size = (size_t)compressed_size;
  }
  presenter->compress_ms_total += now_milliseconds() - compress_started;

  const unsigned char *payload =
      presenter->transport == PRESENTER_TRANSPORT_ZLIB ? presenter->compressed : presenter->rgb;
  size_t encoded_capacity = (payload_size + 2) / 3 * 4 + 4;
  if (!reserve(&presenter->encoded, &presenter->encoded_capacity, encoded_capacity)) {
    return -1;
  }
  double encode_started = now_milliseconds();
  size_t encoded_length = encode_base64(payload, payload_size, (char *)presenter->encoded);

  size_t escape_capacity = KITTY_CHUNK_CHARS + 128;
  if (!reserve(&presenter->escape, &presenter->escape_capacity, escape_capacity)) {
    return -1;
  }

  char *escape = (char *)presenter->escape;
  size_t offset = 0;
  bool first = true;
  while (offset < encoded_length) {
    size_t chunk = encoded_length - offset;
    if (chunk > KITTY_CHUNK_CHARS) {
      chunk = KITTY_CHUNK_CHARS;
    }
    bool last = offset + chunk >= encoded_length;
    int header;
    if (first) {
      // With a pixel divisor the image is smaller than the pane, so the cell
      // rectangle is stated explicitly and the terminal scales it to fit. The
      // rectangle is derived from the mapping, not from the whole grid: a
      // letterboxed frame must keep its bars instead of being stretched.
      bool upscaled = presenter->pixels_divisor > 1;
      int place_columns = 0;
      int place_rows = 0;
      int place_column = 1;
      int place_row = 1;
      if (upscaled) {
        int columns = presenter->geometry.columns;
        int rows = presenter->geometry.rows;
        int area_width = presenter->geometry.pixel_width;
        int area_height = presenter->geometry.pixel_height;
        if (columns <= 0 || rows <= 0 || area_width <= 0 || area_height <= 0) {
          upscaled = false;
        } else {
          double cell_width = (double)area_width / (double)columns;
          double cell_height = (double)area_height / (double)rows;
          place_columns = (int)((double)display_width / cell_width + 0.5);
          place_rows = (int)((double)display_height / cell_height + 0.5);
          if (place_columns < 1) {
            place_columns = 1;
          }
          if (place_rows < 1) {
            place_rows = 1;
          }
          if (place_columns > columns) {
            place_columns = columns;
          }
          if (place_rows > rows) {
            place_rows = rows;
          }
          place_column = (columns - place_columns) / 2 + 1;
          place_row = (rows - place_rows) / 2 + 1;
        }
      }
      const char *zlib_header =
          upscaled ? "\033[%d;%dH\033_Ga=T,f=24,o=z,s=%d,v=%d,i=%d,C=1,q=%d,m=%d,c=%d,r=%d;"
                   : "\033[H\033_Ga=T,f=24,o=z,s=%d,v=%d,i=%d,C=1,q=%d,m=%d;";
      const char *raw_header =
          upscaled ? "\033[%d;%dH\033_Ga=T,f=24,s=%d,v=%d,i=%d,C=1,q=%d,m=%d,c=%d,r=%d;"
                   : "\033[H\033_Ga=T,f=24,s=%d,v=%d,i=%d,C=1,q=%d,m=%d;";
      if (upscaled && presenter->timings_frames < 2.0) {
        log_debug("placement: grid %dx%d area %dx%d target %dx%d divisor %d -> cell %d,%d %dx%d",
                  presenter->geometry.columns, presenter->geometry.rows,
                  presenter->geometry.pixel_width, presenter->geometry.pixel_height,
                  mapping.target_width, mapping.target_height, presenter->pixels_divisor,
                  place_row, place_column, place_columns, place_rows);
      }
      if (upscaled) {
        header = snprintf(escape, escape_capacity,
                          presenter->transport == PRESENTER_TRANSPORT_ZLIB ? zlib_header : raw_header,
                          place_row, place_column, mapping.target_width, mapping.target_height,
                          IMAGE_ID, presenter->quiet_level, last ? 0 : 1, place_columns,
                          place_rows);
      } else {
        header = snprintf(escape, escape_capacity,
                          presenter->transport == PRESENTER_TRANSPORT_ZLIB ? zlib_header : raw_header,
                          mapping.target_width, mapping.target_height, IMAGE_ID,
                          presenter->quiet_level, last ? 0 : 1);
      }
    } else {
      header = snprintf(escape, escape_capacity, "\033_Gm=%d;", last ? 0 : 1);
    }
    if (header < 0 || (size_t)header + chunk + 2 > escape_capacity) {
      return -1;
    }
    memcpy(escape + header, presenter->encoded + offset, chunk);
    escape[header + chunk] = '\033';
    escape[header + chunk + 1] = '\\';
    if (!write_all(escape, (size_t)header + chunk + 2)) {
      return -1;
    }
    offset += chunk;
    first = false;
  }

  double finished = now_milliseconds();
  presenter->encode_ms_total += finished - encode_started;
  presenter->timings_frames += 1.0;
  return finished - started;
}

void presenter_timings(presenter_t *presenter, double *scale_ms, double *compress_ms,
                       double *encode_ms)
{
  double frames = presenter->timings_frames > 0 ? presenter->timings_frames : 1;
  *scale_ms = presenter->scale_ms_total / frames;
  *compress_ms = presenter->compress_ms_total / frames;
  *encode_ms = presenter->encode_ms_total / frames;
  presenter->scale_ms_total = 0;
  presenter->compress_ms_total = 0;
  presenter->encode_ms_total = 0;
  presenter->timings_frames = 0;
}

double presenter_draw(presenter_t *presenter, CVPixelBufferRef frame)
{
  if (presenter->last_frame != NULL) {
    CVPixelBufferRelease(presenter->last_frame);
  }
  presenter->last_frame = (CVPixelBufferRef)CFRetain(frame);
  return render_frame(presenter, frame);
}

bool presenter_repaint(presenter_t *presenter)
{
  if (!g_resize_pending || presenter->last_frame == NULL) {
    return false;
  }
  g_resize_pending = 0;
  return render_frame(presenter, presenter->last_frame) >= 0;
}

void presenter_end(presenter_t *presenter)
{
  if (!presenter->active) {
    return;
  }
  static const char leave[] = "\033_Ga=d,d=i,i=1\033\\\033[?25h\033[?1049l";
  (void)write(STDOUT_FILENO, leave, sizeof(leave) - 1);
  sigaction(SIGWINCH, &presenter->previous_resize, NULL);
  leave_raw_mode();
  presenter->active = false;
}

// Ctrl+C during the self-test must still restore the terminal state.
static volatile sig_atomic_t g_test_interrupted;

static void handle_test_signal(int signal_number)
{
  (void)signal_number;
  g_test_interrupted = 1;
}

typedef struct {
  int errors;
  int responses;
} kitty_replies_t;

// Kitty answers on the tty's input side. The stream path suppresses replies with
// q=2, so anything showing up here is an error the terminal is reporting.
static void collect_kitty_replies(kitty_replies_t *replies)
{
  char buffer[512];
  for (;;) {
    ssize_t bytes = read(STDIN_FILENO, buffer, sizeof(buffer));
    if (bytes <= 0) {
      return;
    }
    for (ssize_t index = 0; index + 2 < bytes; index++) {
      if (buffer[index] == 0x1B && buffer[index + 1] == '_' && buffer[index + 2] == 'G') {
        replies->responses++;
        // An error reply carries a non-numeric message after the image id; OK is
        // reported as a bare "OK".
        for (ssize_t scan = index + 3; scan < bytes; scan++) {
          if (buffer[scan] == 'E' && scan + 2 < bytes) {
            replies->errors++;
            break;
          }
        }
      }
    }
  }
}

int presenter_run_test(int seconds, int fps, presenter_scale_t scale,
                       presenter_transport_t transport, int pixels_divisor, bool noise, char *error,
                       size_t error_size)
{
  g_test_interrupted = 0;
  presenter_t *presenter = presenter_create(scale, transport, pixels_divisor, error, error_size);
  if (presenter == NULL) {
    return 1;
  }
  if (!presenter_begin(presenter, error, error_size)) {
    presenter_destroy(presenter);
    return 1;
  }

  const int video_width = 960;
  const int video_height = 540;
  CVPixelBufferRef frame = NULL;
  if (CVPixelBufferCreate(kCFAllocatorDefault, (size_t)video_width, (size_t)video_height,
                          kCVPixelFormatType_32BGRA, NULL, &frame) != kCVReturnSuccess ||
      frame == NULL) {
    snprintf(error, error_size, "could not allocate a test frame");
    presenter_destroy(presenter);
    return 1;
  }

  enter_raw_mode();
  bool raw_enabled = g_raw_active;
  kitty_replies_t replies = {0, 0};
  presenter->quiet_level = 0;  // ask the terminal to acknowledge every frame

  struct sigaction previous_interrupt;
  struct sigaction previous_terminate;
  struct sigaction action;
  memset(&action, 0, sizeof(action));
  action.sa_handler = handle_test_signal;
  sigemptyset(&action.sa_mask);
  sigaction(SIGINT, &action, &previous_interrupt);
  sigaction(SIGTERM, &action, &previous_terminate);

  long frame_interval_ns = 1000000000L / (fps > 0 ? fps : 30);
  double draw_total = 0;
  int drawn = 0;
  double started = now_milliseconds();

  for (int frame_number = 0;
       !g_test_interrupted &&
       (seconds <= 0 || now_milliseconds() - started < (double)seconds * 1000.0);
       frame_number++) {
    if (CVPixelBufferLockBaseAddress(frame, 0) != kCVReturnSuccess) {
      break;
    }
    unsigned char *pixels = CVPixelBufferGetBaseAddress(frame);
    size_t row_bytes = CVPixelBufferGetBytesPerRow(frame);
    for (int y = 0; y < video_height; y++) {
      unsigned char *row = pixels + (size_t)y * row_bytes;
      for (int x = 0; x < video_width; x++) {
        unsigned char *pixel = row + (size_t)x * 4;
        if (noise) {
          // Incompressible by construction, which is how a real desktop behaves for
          // zlib: bars compress to almost nothing and would flatter the measurement.
          unsigned int state = ((unsigned int)y * 73856093u) ^ ((unsigned int)x * 19349663u) ^
                               ((unsigned int)frame_number * 83492791u);
          state ^= state >> 13;
          state *= 2654435761u;
          state ^= state >> 16;
          pixel[0] = (unsigned char)(state & 0xFFu);
          pixel[1] = (unsigned char)((state >> 8) & 0xFFu);
          pixel[2] = (unsigned char)((state >> 16) & 0xFFu);
          pixel[3] = 255;
          continue;
        }
        int bar = ((x + frame_number * 6) / 60) % 6;
        pixel[0] = (unsigned char)((bar == 0 || bar == 3) ? 255 : (bar == 1 ? 255 : 0));
        pixel[1] = (unsigned char)((bar == 1 || bar == 4) ? 255 : (bar == 2 ? 255 : 0));
        pixel[2] = (unsigned char)((bar == 2 || bar == 5) ? 255 : (bar == 0 ? 255 : 0));
        pixel[3] = 255;
      }
    }
    CVPixelBufferUnlockBaseAddress(frame, 0);

    double milliseconds = presenter_draw(presenter, frame);
    if (milliseconds < 0) {
      snprintf(error, error_size, "the terminal rejected a frame");
      break;
    }
    draw_total += milliseconds;
    drawn++;
    if (raw_enabled) {
      collect_kitty_replies(&replies);
    }

    struct timespec pause = {0, frame_interval_ns};
    nanosleep(&pause, NULL);
  }

  CVPixelBufferRelease(frame);
  sigaction(SIGINT, &previous_interrupt, NULL);
  sigaction(SIGTERM, &previous_terminate, NULL);
  presenter_end(presenter);

  int target_width = 0;
  int target_height = 0;
  presenter_target_size(presenter, &target_width, &target_height);
  presenter_geometry_t geometry = presenter_geometry(presenter);
  // Read the accumulated timings before the presenter is freed.
  double scale_ms = drawn > 0 ? presenter->scale_ms_total / (double)drawn : 0;
  double compress_ms = drawn > 0 ? presenter->compress_ms_total / (double)drawn : 0;
  presenter_destroy(presenter);

  if (drawn == 0) {
    return 1;
  }
  log_info("paint-test: %d frames at %dx%d, %.1f ms each; terminal %dx%d cells, %dx%d px area, "
          "%dx%d px cell; scale %.1f ms compress %.1f ms; %d kitty replies, %d errors",
          drawn, target_width, target_height, draw_total / (double)drawn, geometry.columns,
          geometry.rows, geometry.pixel_width, geometry.pixel_height, geometry.cell_width,
          geometry.cell_height, scale_ms, compress_ms, replies.responses, replies.errors);
  if (raw_enabled && replies.responses == 0) {
    // No acknowledgement at all means the terminal is not speaking the protocol,
    // which is worth failing on rather than reporting success.
    log_error("paint-test: terminal never acknowledged a frame");
    return 1;
  }
  return replies.errors == 0 ? 0 : 1;
}

void presenter_destroy(presenter_t *presenter)
{
  if (presenter == NULL) {
    return;
  }
  presenter_end(presenter);
  free(presenter->scaled_bgra);
  free(presenter->rgb);
  free(presenter->compressed);
  free(presenter->encoded);
  free(presenter->escape);
  if (presenter->last_frame != NULL) {
    CVPixelBufferRelease(presenter->last_frame);
    presenter->last_frame = NULL;
  }
  free(presenter);
}

void presenter_drawn_rect(const presenter_t *presenter, int *x, int *y, int *width, int *height)
{
  *x = presenter->image_x;
  *y = presenter->image_y;
  *width = presenter->image_width;
  *height = presenter->image_height;
}

presenter_geometry_t presenter_geometry(const presenter_t *presenter)
{
  return presenter->geometry;
}

void presenter_target_size(const presenter_t *presenter, int *width, int *height)
{
  *width = presenter->target_width;
  *height = presenter->target_height;
}
