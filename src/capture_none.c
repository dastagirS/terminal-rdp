#include "capture.h"

#include <stdio.h>

capture_t *capture_open(const capture_config_t *config, char *error, size_t error_size) {
  (void)config;
  snprintf(error, error_size, "screen capture is not built for this platform");
  return NULL;
}

bool capture_next(capture_t *capture, capture_frame_t *frame, char *error, size_t error_size) {
  (void)capture;
  (void)frame;
  snprintf(error, error_size, "screen capture is not built for this platform");
  return false;
}

void capture_close(capture_t *capture) {
  (void)capture;
}

const char *capture_name(const capture_t *capture) {
  (void)capture;
  return "none";
}

bool capture_available(void) {
  return false;
}
