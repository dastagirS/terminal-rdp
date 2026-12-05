#pragma once

#include <stdbool.h>
#include <stddef.h>

#include <CoreVideo/CoreVideo.h>

typedef struct presenter presenter_t;

typedef enum {
  PRESENTER_SCALE_FIT,
  PRESENTER_SCALE_COVER,
  PRESENTER_SCALE_FILL,
} presenter_scale_t;

typedef enum {
  PRESENTER_TRANSPORT_ZLIB,
  PRESENTER_TRANSPORT_RAW,
} presenter_transport_t;

typedef struct {
  int columns;
  int rows;
  int cell_width;
  int cell_height;
  int pixel_width;
  int pixel_height;
} presenter_geometry_t;

bool presenter_measure(presenter_geometry_t *geometry);

presenter_t *presenter_create(presenter_scale_t scale, presenter_transport_t transport,
                              int pixels_divisor, char *error, size_t error_size);

bool presenter_begin(presenter_t *presenter, char *error, size_t error_size);

double presenter_draw(presenter_t *presenter, CVPixelBufferRef frame);

bool presenter_repaint(presenter_t *presenter);

void presenter_end(presenter_t *presenter);

void presenter_destroy(presenter_t *presenter);

presenter_geometry_t presenter_geometry(const presenter_t *presenter);

void presenter_drawn_rect(const presenter_t *presenter, int *x, int *y, int *width, int *height);

void presenter_target_size(const presenter_t *presenter, int *width, int *height);

void presenter_timings(presenter_t *presenter, double *scale_ms, double *compress_ms,
                       double *encode_ms);

int presenter_run_test(int seconds, int fps, presenter_scale_t scale,
                       presenter_transport_t transport, int pixels_divisor, bool noise, char *error,
                       size_t error_size);
