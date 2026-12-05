#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct capture capture_t;

typedef struct {
  bool include_cursor;
} capture_config_t;

typedef struct {
  const uint8_t *bgra;
  size_t stride;
  uint32_t width;
  uint32_t height;
} capture_frame_t;

capture_t *capture_open(const capture_config_t *config, char *error, size_t error_size);

bool capture_next(capture_t *capture, capture_frame_t *frame, char *error, size_t error_size);

void capture_close(capture_t *capture);

const char *capture_name(const capture_t *capture);

bool capture_available(void);
