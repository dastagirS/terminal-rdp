#ifndef TERMINAL_RDP_INPUT_H
#define TERMINAL_RDP_INPUT_H

#include <stdbool.h>
#include <stddef.h>

// Where decoded input goes. Keeping the sink abstract lets the terminal parser be
// tested without a host connection, which is the only way to check escape
// sequences deterministically.
typedef struct {
  void (*key)(void *context, int virtual_key, bool down, unsigned char modifiers);
  void (*position)(void *context, int x, int y, int reference_width, int reference_height);
  void (*button)(void *context, int button, bool down);
  void (*scroll)(void *context, int amount);
  void (*text)(void *context, const char *utf8);
  void *context;
} input_sink_t;

// Where the frame was painted and how the terminal divides the pane into cells.
// The terminal reports the mouse in cells, so cells have to be turned back into
// pane pixels before they can be related to the frame.
typedef struct {
  int columns;
  int rows;
  int pane_width;
  int pane_height;
  int image_x;
  int image_y;
  int image_width;
  int image_height;
} input_viewport_t;

typedef struct input input_t;

input_t *input_create(input_sink_t sink, char *error, size_t error_size);
void input_destroy(input_t *input);

// Enables SGR all-motion mouse reporting and the kitty keyboard protocol. Writes
// to stdout, so it must only be used while painting.
bool input_begin(input_t *input, char *error, size_t error_size);

// Disables what begin enabled and releases anything still held, so the host is
// not left with a stuck key or a stuck button.
void input_end(input_t *input);

// Feeds bytes read from the terminal. Partial escape sequences are kept until the
// rest of the bytes arrive.
void input_feed(input_t *input, const char *bytes, size_t count, const input_viewport_t *viewport);

// True once the local escape (Ctrl+]) was pressed.
bool input_exit_requested(const input_t *input);

// The same parser without any terminal involved, for the tests.
void input_parse_for_test(input_t *input, const char *bytes, size_t count,
                          const input_viewport_t *viewport);

#endif
