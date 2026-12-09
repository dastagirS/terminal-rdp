#ifndef TERMINAL_RDP_INPUT_H
#define TERMINAL_RDP_INPUT_H

#include <stdbool.h>
#include <stddef.h>

typedef struct {
  void (*key)(void *context, int virtual_key, bool down, unsigned char modifiers);
  void (*position)(void *context, int x, int y, int reference_width, int reference_height);
  void (*relative)(void *context, int delta_x, int delta_y);
  void (*capture)(void *context, bool captured);
  void (*button)(void *context, int button, bool down);
  void (*scroll)(void *context, int amount);
  void (*text)(void *context, const char *utf8);
  void *context;
} input_sink_t;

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

bool input_begin(input_t *input, char *error, size_t error_size);

void input_end(input_t *input);

void input_feed(input_t *input, const char *bytes, size_t count, const input_viewport_t *viewport);

bool input_exit_requested(const input_t *input);

bool input_mouse_captured(const input_t *input);

void input_parse_for_test(input_t *input, const char *bytes, size_t count,
                          const input_viewport_t *viewport);

#endif
