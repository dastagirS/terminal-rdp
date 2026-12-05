#define _GNU_SOURCE
#include "capture.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <wayland-client.h>

#include "log.h"
#include "wlr-screencopy-unstable-v1-client-protocol.h"

enum {
  kBufferMax = 2,
  kManagerVersionMax = 3,
  kPollTimeoutMs = 2000,
  kBytesPerPixel = 4,
  kErrorMax = 256,
};

struct capture {
  struct wl_display *display;
  struct wl_registry *registry;
  struct wl_shm *shm;
  struct wl_output *output;
  struct zwlr_screencopy_manager_v1 *manager;
  bool include_cursor;
  bool have_buffers;
  struct wl_buffer *buffers[kBufferMax];
  uint8_t *mapped[kBufferMax];
  size_t mapped_bytes[kBufferMax];
  uint32_t width;
  uint32_t height;
  uint32_t stride;
  uint32_t format;
  size_t next_buffer;
  struct zwlr_screencopy_frame_v1 *inflight;
  bool buffer_announced;
  bool copy_ready;
  bool copy_failed;
  uint32_t announced_format;
  uint32_t announced_width;
  uint32_t announced_height;
  uint32_t announced_stride;
};

static void release_buffers(capture_t *capture) {
  for (int index = 0; index < kBufferMax; index++) {
    if (capture->buffers[index] != NULL) {
      wl_buffer_destroy(capture->buffers[index]);
      capture->buffers[index] = NULL;
    }
    if (capture->mapped[index] != NULL) {
      munmap(capture->mapped[index], capture->mapped_bytes[index]);
      capture->mapped[index] = NULL;
      capture->mapped_bytes[index] = 0;
    }
  }
  capture->have_buffers = false;
}

static int create_shm_file(size_t bytes) {
  int descriptor = memfd_create("terminal-rdp-shm", MFD_CLOEXEC);
  if (descriptor < 0) {
    return -1;
  }
  if (ftruncate(descriptor, (off_t)bytes) != 0) {
    close(descriptor);
    return -1;
  }
  return descriptor;
}

static bool create_buffers(capture_t *capture, char *error, size_t error_size) {
  release_buffers(capture);
  size_t frame_bytes = (size_t)capture->stride * capture->height;
  size_t total_bytes = frame_bytes * kBufferMax;

  int descriptor = create_shm_file(total_bytes);
  if (descriptor < 0) {
    snprintf(error, error_size, "cannot create shared memory for capture: %s", strerror(errno));
    return false;
  }
  void *mapped = mmap(NULL, total_bytes, PROT_READ | PROT_WRITE, MAP_SHARED, descriptor, 0);
  if (mapped == MAP_FAILED) {
    close(descriptor);
    snprintf(error, error_size, "cannot map capture memory: %s", strerror(errno));
    return false;
  }

  struct wl_shm_pool *pool = wl_shm_create_pool(capture->shm, descriptor, (int32_t)total_bytes);
  close(descriptor);
  if (pool == NULL) {
    munmap(mapped, total_bytes);
    snprintf(error, error_size, "the compositor refused a shared memory pool");
    return false;
  }

  for (int index = 0; index < kBufferMax; index++) {
    capture->mapped[index] = (uint8_t *)mapped + (size_t)index * frame_bytes;
    capture->mapped_bytes[index] = frame_bytes;
    capture->buffers[index] = wl_shm_pool_create_buffer(
        pool, (int32_t)((size_t)index * frame_bytes), (int32_t)capture->width,
        (int32_t)capture->height, (int32_t)capture->stride, capture->format);
    if (capture->buffers[index] == NULL) {
      wl_shm_pool_destroy(pool);
      release_buffers(capture);
      snprintf(error, error_size, "the compositor refused a capture buffer");
      return false;
    }
  }
  wl_shm_pool_destroy(pool);
  capture->have_buffers = true;
  return true;
}

static void on_frame_buffer(void *data, struct zwlr_screencopy_frame_v1 *frame, uint32_t format,
                            uint32_t width, uint32_t height, uint32_t stride) {
  (void)frame;
  capture_t *capture = data;
  capture->announced_format = format;
  capture->announced_width = width;
  capture->announced_height = height;
  capture->announced_stride = stride;
  capture->buffer_announced = true;
}

static void on_frame_flags(void *data, struct zwlr_screencopy_frame_v1 *frame, uint32_t flags) {
  (void)data;
  (void)frame;
  (void)flags;
}

static void on_frame_ready(void *data, struct zwlr_screencopy_frame_v1 *frame, uint32_t seconds_high,
                           uint32_t seconds_low, uint32_t nanoseconds) {
  (void)frame;
  (void)seconds_high;
  (void)seconds_low;
  (void)nanoseconds;
  ((capture_t *)data)->copy_ready = true;
}

static void on_frame_failed(void *data, struct zwlr_screencopy_frame_v1 *frame) {
  (void)frame;
  ((capture_t *)data)->copy_failed = true;
}

static void on_frame_damage(void *data, struct zwlr_screencopy_frame_v1 *frame, uint32_t x,
                            uint32_t y, uint32_t width, uint32_t height) {
  (void)data;
  (void)frame;
  (void)x;
  (void)y;
  (void)width;
  (void)height;
}

static void on_frame_linux_dmabuf(void *data, struct zwlr_screencopy_frame_v1 *frame, uint32_t format,
                                  uint32_t width, uint32_t height) {
  (void)data;
  (void)frame;
  (void)format;
  (void)width;
  (void)height;
}

static void on_frame_buffer_done(void *data, struct zwlr_screencopy_frame_v1 *frame) {
  (void)data;
  (void)frame;
}

static const struct zwlr_screencopy_frame_v1_listener kFrameListener = {
    .buffer = on_frame_buffer,
    .flags = on_frame_flags,
    .ready = on_frame_ready,
    .failed = on_frame_failed,
    .damage = on_frame_damage,
    .linux_dmabuf = on_frame_linux_dmabuf,
    .buffer_done = on_frame_buffer_done,
};

static void on_registry_global(void *data, struct wl_registry *registry, uint32_t name,
                               const char *interface, uint32_t version) {
  capture_t *capture = data;
  if (strcmp(interface, wl_shm_interface.name) == 0) {
    capture->shm = wl_registry_bind(registry, name, &wl_shm_interface, 1);
    return;
  }
  if (strcmp(interface, zwlr_screencopy_manager_v1_interface.name) == 0 && capture->manager == NULL) {
    uint32_t bound = version < kManagerVersionMax ? version : kManagerVersionMax;
    capture->manager = wl_registry_bind(registry, name, &zwlr_screencopy_manager_v1_interface, bound);
    return;
  }
  if (strcmp(interface, wl_output_interface.name) == 0 && capture->output == NULL) {
    capture->output = wl_registry_bind(registry, name, &wl_output_interface, 1);
  }
}

static void on_registry_remove(void *data, struct wl_registry *registry, uint32_t name) {
  (void)data;
  (void)registry;
  (void)name;
}

static const struct wl_registry_listener kRegistryListener = {
    .global = on_registry_global,
    .global_remove = on_registry_remove,
};

static bool dispatch_until(capture_t *capture, const bool *flag, const char *what, char *error,
                           size_t error_size) {
  for (;;) {
    if (*flag) {
      return true;
    }
    if (capture->copy_failed) {
      snprintf(error, error_size, "the compositor failed the %s", what);
      return false;
    }
    if (wl_display_dispatch_pending(capture->display) < 0) {
      snprintf(error, error_size, "the compositor connection broke: %s", strerror(errno));
      return false;
    }
    if (*flag) {
      return true;
    }
    struct pollfd descriptor;
    memset(&descriptor, 0, sizeof descriptor);
    descriptor.fd = wl_display_get_fd(capture->display);
    descriptor.events = POLLIN;
    int ready = poll(&descriptor, 1, kPollTimeoutMs);
    if (ready < 0) {
      snprintf(error, error_size, "waiting for the %s failed: %s", what, strerror(errno));
      return false;
    }
    if (ready == 0) {
      snprintf(error, error_size, "the compositor did not send the %s in time", what);
      return false;
    }
    if (wl_display_dispatch(capture->display) < 0) {
      snprintf(error, error_size, "the compositor connection broke: %s", strerror(errno));
      return false;
    }
  }
}

enum { kDisplayCandidateMax = 16, kDisplayNameMax = 32 };

static const char *runtime_directory(void) {
  static char fallback[kErrorMax];
  const char *runtime = getenv("XDG_RUNTIME_DIR");
  if (runtime != NULL && runtime[0] != '\0') {
    return runtime;
  }
  snprintf(fallback, sizeof fallback, "/run/user/%u", (unsigned)getuid());
  return fallback;
}

static bool socket_exists(const char *runtime, const char *name) {
  char path[kErrorMax];
  snprintf(path, sizeof path, "%.100s/%.60s", runtime, name);
  struct stat info;
  return stat(path, &info) == 0 && S_ISSOCK(info.st_mode);
}

static size_t scan_display_numbers(const char *runtime, int *numbers, size_t capacity) {
  DIR *directory = opendir(runtime);
  if (directory == NULL) {
    return 0;
  }
  size_t count = 0;
  struct dirent *entry = NULL;
  while (count < capacity && (entry = readdir(directory)) != NULL) {
    if (strncmp(entry->d_name, "wayland-", 8) != 0) {
      continue;
    }
    char *end = NULL;
    long number = strtol(entry->d_name + 8, &end, 10);
    if (end == NULL || *end != '\0' || number < 0 || !socket_exists(runtime, entry->d_name)) {
      continue;
    }
    numbers[count++] = (int)number;
  }
  closedir(directory);

  for (size_t index = 1; index < count; index++) {
    int value = numbers[index];
    size_t position = index;
    while (position > 0 && numbers[position - 1] < value) {
      numbers[position] = numbers[position - 1];
      position--;
    }
    numbers[position] = value;
  }
  return count;
}

static bool connect_display(capture_t *capture, char *chosen, size_t chosen_size) {
  const char *named = getenv("WAYLAND_DISPLAY");
  if (named != NULL && named[0] != '\0') {
    capture->display = wl_display_connect(named);
    if (capture->display != NULL) {
      snprintf(chosen, chosen_size, "%s", named);
      return true;
    }
  }

  const char *runtime = runtime_directory();
  int numbers[kDisplayCandidateMax];
  size_t count = scan_display_numbers(runtime, numbers, kDisplayCandidateMax);
  for (size_t index = 0; index < count; index++) {
    char name[kDisplayNameMax];
    snprintf(name, sizeof name, "wayland-%d", numbers[index]);
    capture->display = wl_display_connect(name);
    if (capture->display != NULL) {
      snprintf(chosen, chosen_size, "%s", name);
      return true;
    }
  }
  return false;
}

capture_t *capture_open(const capture_config_t *config, char *error, size_t error_size) {
  capture_t *capture = calloc(1, sizeof *capture);
  if (capture == NULL) {
    snprintf(error, error_size, "out of memory");
    return NULL;
  }
  capture->include_cursor = config->include_cursor;

  char chosen[kDisplayNameMax];
  chosen[0] = '\0';
  if (!connect_display(capture, chosen, sizeof chosen)) {
    const char *display_name = getenv("WAYLAND_DISPLAY");
    const char *runtime_dir = getenv("XDG_RUNTIME_DIR");
    char socket_path[kErrorMax];
    socket_path[0] = '\0';
    const char *socket_state = "no wayland socket found";
    if (display_name != NULL && display_name[0] != '\0') {
      snprintf(socket_path, sizeof socket_path, "%.100s/%.60s", runtime_directory(), display_name);
      socket_state = socket_exists(runtime_directory(), display_name) ? "socket present"
                                                                      : "socket missing";
    }
    snprintf(error, error_size,
             "cannot open the Wayland display: WAYLAND_DISPLAY=[%s] XDG_RUNTIME_DIR=[%s] "
             "socket [%s] (%s), and no other wayland-N socket in that directory answered",
             display_name != NULL ? display_name : "unset",
             runtime_dir != NULL ? runtime_dir : "unset",
             socket_path[0] != '\0' ? socket_path : "unset", socket_state);
    capture_close(capture);
    return NULL;
  }
  const char *declared = getenv("WAYLAND_DISPLAY");
  if (declared == NULL || declared[0] == '\0') {
    log_info("capture: WAYLAND_DISPLAY was unset, using %s", chosen);
  } else if (strcmp(declared, chosen) != 0) {
    log_warn("capture: WAYLAND_DISPLAY=[%s] did not answer, using %s", declared, chosen);
  }

  capture->registry = wl_display_get_registry(capture->display);
  if (capture->registry == NULL) {
    snprintf(error, error_size, "cannot reach the Wayland registry");
    capture_close(capture);
    return NULL;
  }
  wl_registry_add_listener(capture->registry, &kRegistryListener, capture);
  if (wl_display_roundtrip(capture->display) < 0) {
    snprintf(error, error_size, "the compositor did not answer the registry roundtrip");
    capture_close(capture);
    return NULL;
  }
  if (capture->shm == NULL) {
    snprintf(error, error_size, "the compositor offers no shared memory");
    capture_close(capture);
    return NULL;
  }
  if (capture->manager == NULL) {
    snprintf(error, error_size,
             "the compositor does not implement wlr-screencopy; Hyprland, Sway, river and "
             "Wayfire do, GNOME and KDE need the portal capture instead");
    capture_close(capture);
    return NULL;
  }
  if (capture->output == NULL) {
    snprintf(error, error_size, "the compositor reported no output to capture");
    capture_close(capture);
    return NULL;
  }
  log_info("capture: wlr-screencopy manager bound, capturing the first output");
  return capture;
}

bool capture_next(capture_t *capture, capture_frame_t *frame, char *error, size_t error_size) {
  capture->buffer_announced = false;
  capture->copy_ready = false;
  capture->copy_failed = false;

  capture->inflight = zwlr_screencopy_manager_v1_capture_output(
      capture->manager, capture->include_cursor ? 1 : 0, capture->output);
  if (capture->inflight == NULL) {
    snprintf(error, error_size, "the compositor refused a capture request");
    return false;
  }
  zwlr_screencopy_frame_v1_add_listener(capture->inflight, &kFrameListener, capture);

  if (wl_display_flush(capture->display) < 0) {
    snprintf(error, error_size, "cannot send the capture request: %s", strerror(errno));
    zwlr_screencopy_frame_v1_destroy(capture->inflight);
    capture->inflight = NULL;
    return false;
  }
  if (!dispatch_until(capture, &capture->buffer_announced, "buffer description", error,
                      error_size)) {
    zwlr_screencopy_frame_v1_destroy(capture->inflight);
    capture->inflight = NULL;
    return false;
  }

  if (capture->announced_format != WL_SHM_FORMAT_XRGB8888 &&
      capture->announced_format != WL_SHM_FORMAT_ARGB8888) {
    snprintf(error, error_size, "the compositor offered pixel format 0x%x, not XRGB8888",
             capture->announced_format);
    zwlr_screencopy_frame_v1_destroy(capture->inflight);
    capture->inflight = NULL;
    return false;
  }

  if (!capture->have_buffers || capture->announced_width != capture->width ||
      capture->announced_height != capture->height || capture->announced_stride != capture->stride ||
      capture->announced_format != capture->format) {
    capture->width = capture->announced_width;
    capture->height = capture->announced_height;
    capture->stride = capture->announced_stride;
    capture->format = capture->announced_format;
    if (!create_buffers(capture, error, error_size)) {
      zwlr_screencopy_frame_v1_destroy(capture->inflight);
      capture->inflight = NULL;
      return false;
    }
    log_info("capture: %ux%u, stride %u", capture->width, capture->height, capture->stride);
  }

  size_t slot = capture->next_buffer % kBufferMax;
  capture->next_buffer = slot + 1;
  zwlr_screencopy_frame_v1_copy(capture->inflight, capture->buffers[slot]);
  if (wl_display_flush(capture->display) < 0) {
    snprintf(error, error_size, "cannot ask for the frame: %s", strerror(errno));
    zwlr_screencopy_frame_v1_destroy(capture->inflight);
    capture->inflight = NULL;
    return false;
  }
  if (!dispatch_until(capture, &capture->copy_ready, "frame", error, error_size)) {
    zwlr_screencopy_frame_v1_destroy(capture->inflight);
    capture->inflight = NULL;
    return false;
  }
  zwlr_screencopy_frame_v1_destroy(capture->inflight);
  capture->inflight = NULL;

  frame->bgra = capture->mapped[slot];
  frame->stride = capture->stride;
  frame->width = capture->width;
  frame->height = capture->height;
  return true;
}

void capture_close(capture_t *capture) {
  if (capture == NULL) {
    return;
  }
  if (capture->inflight != NULL) {
    zwlr_screencopy_frame_v1_destroy(capture->inflight);
  }
  release_buffers(capture);
  if (capture->manager != NULL) {
    zwlr_screencopy_manager_v1_destroy(capture->manager);
  }
  if (capture->output != NULL) {
    wl_output_destroy(capture->output);
  }
  if (capture->shm != NULL) {
    wl_shm_destroy(capture->shm);
  }
  if (capture->registry != NULL) {
    wl_registry_destroy(capture->registry);
  }
  if (capture->display != NULL) {
    wl_display_disconnect(capture->display);
  }
  free(capture);
}

const char *capture_name(const capture_t *capture) {
  (void)capture;
  return "wlr-screencopy";
}
