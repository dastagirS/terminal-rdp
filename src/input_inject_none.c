#include "input_inject.h"

#include <stdio.h>

input_inject_t *input_inject_open(int screen_width, int screen_height, char *error,
                                  size_t error_size)
{
  (void)screen_width;
  (void)screen_height;
  snprintf(error, error_size, "input injection is not built for this platform");
  return NULL;
}

bool input_inject_send(input_inject_t *inject, const input_event_t *event, char *error,
                       size_t error_size)
{
  (void)inject;
  (void)event;
  snprintf(error, error_size, "input injection is not built for this platform");
  return false;
}

void input_inject_close(input_inject_t *inject)
{
  (void)inject;
}

const char *input_inject_name(void)
{
  return "none";
}
