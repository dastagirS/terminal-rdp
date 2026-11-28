#pragma once

#include <stdbool.h>
#include <stddef.h>

#include <CoreVideo/CoreVideo.h>

typedef struct presenter presenter_t;

// How the frame is mapped onto the terminal's pixel area.
typedef enum {
  PRESENTER_SCALE_FIT,    // whole frame visible, bars where the aspects differ
  PRESENTER_SCALE_COVER,  // fills the area, cropping the frame's edges
  PRESENTER_SCALE_FILL,   // fills the area, distorting the frame
} presenter_scale_t;

// zlib shrinks what goes to the terminal but costs CPU per frame; raw ships RGB
// bytes directly. Which wins depends on frame size and content, so it is a flag
// rather than a fixed choice.
typedef enum {
  PRESENTER_TRANSPORT_ZLIB,
  PRESENTER_TRANSPORT_RAW,
} presenter_transport_t;

typedef struct {
  int columns;    // terminal cells
  int rows;
  int cell_width;   // pixels per cell, 0 when the terminal did not answer
  int cell_height;
  int pixel_width;  // text-area size in pixels, 0 when unknown
  int pixel_height;
} presenter_geometry_t;

// Measures the terminal without touching the screen: cell grid from TIOCGWINSZ,
// pixel area and cell size from CSI 14t / CSI 16t when the terminal answers.
// Returns false when stdout is not a terminal.
bool presenter_measure(presenter_geometry_t *geometry);
// pixels_divisor draws at 1/N of the pane's pixel area and lets the terminal
// scale the image up to the cell grid. Full resolution costs zlib work per frame,
// which is what caps the frame rate on large panes.
presenter_t *presenter_create(presenter_scale_t scale, presenter_transport_t transport,
                              int pixels_divisor, char *error, size_t error_size);

// Switches the terminal into its alternate screen, hides the cursor, and probes
// the text area size. Must be paired with presenter_end on every exit path.
bool presenter_begin(presenter_t *presenter, char *error, size_t error_size);

// Paints one frame, scaled to fit the terminal. Returns the milliseconds spent,
// or -1 when the frame could not be prepared.
double presenter_draw(presenter_t *presenter, CVPixelBufferRef frame);

// Repaints the last frame if the pane was resized since it was drawn. A static
// remote desktop sends no frames, so without this the image keeps its old size
// until something on the host changes.
bool presenter_repaint(presenter_t *presenter);

// Restores the terminal. Safe to call when begin failed.
void presenter_end(presenter_t *presenter);

void presenter_destroy(presenter_t *presenter);

presenter_geometry_t presenter_geometry(const presenter_t *presenter);

// Where the last frame was drawn inside the pane, in pane pixels. Input needs it
// to map the pointer onto the frame rather than onto the whole terminal.
void presenter_drawn_rect(const presenter_t *presenter, int *x, int *y, int *width, int *height);

// The size frames are scaled to, which is the video size clamped to the terminal.
void presenter_target_size(const presenter_t *presenter, int *width, int *height);

// Self-check that needs no host: paints a moving pattern through the same
// transport the stream uses, so kitty support can be verified on its own.
// Where the last frames' paint time went, averaged since the previous call.
void presenter_timings(presenter_t *presenter, double *scale_ms, double *compress_ms,
                       double *encode_ms);

int presenter_run_test(int seconds, int fps, presenter_scale_t scale,
                       presenter_transport_t transport, int pixels_divisor, bool noise, char *error,
                       size_t error_size);
