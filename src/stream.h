#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "moonlight_import.h"
#include "presenter.h"
#include "sunshine.h"

typedef struct {
  int width;
  int height;
  int fps;
  int bitrate;
  int seconds;
  bool verbose;
  bool show_stats;
  presenter_scale_t scale;
  presenter_transport_t transport;
  int pixels_divisor;
  bool input_enabled;

  bool fit_pane;
} stream_options_t;

int stream_run(const identity_t *identity, const host_entry_t *host, const app_entry_t *app,
               const stream_options_t *options, char *error, size_t error_size);
