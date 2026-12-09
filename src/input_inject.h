#ifndef TERMINAL_RDP_INPUT_INJECT_H
#define TERMINAL_RDP_INPUT_INJECT_H

#include <stdbool.h>
#include <stddef.h>

#include "input_event.h"

typedef struct input_inject input_inject_t;

input_inject_t *input_inject_open(int screen_width, int screen_height, char *error,
                                  size_t error_size);

bool input_inject_send(input_inject_t *inject, const input_event_t *event, char *error,
                       size_t error_size);

void input_inject_close(input_inject_t *inject);

const char *input_inject_name(void);

#endif
