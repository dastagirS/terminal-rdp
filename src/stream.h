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
  int bitrate;  // kbps
  int seconds;  // 0 runs until the host ends the session or SIGINT
  bool verbose;
  bool show_stats;
  presenter_scale_t scale;
  presenter_transport_t transport;
  int pixels_divisor;
  bool input_enabled;
  // Ask the host for a mode matching the pane's aspect so nothing is cropped and
  // no bars are needed.
  bool fit_pane;
} stream_options_t;

// Launches (or resumes) the application, decodes with VideoToolbox and paints
// into the terminal through the kitty graphics protocol. Without a terminal it
// still decodes and reports statistics, which is what the headless checks use.
//
// Returns 0 when the session ended without an error, 1 on failure, 2 when the
// user interrupted it.
int stream_run(const identity_t *identity, const host_entry_t *host, const app_entry_t *app,
               const stream_options_t *options, char *error, size_t error_size);
