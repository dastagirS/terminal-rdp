#ifndef TERMINAL_RDP_INPUT_EVENT_H
#define TERMINAL_RDP_INPUT_EVENT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
  kInputEventNone = 0,
  kInputEventKey,
  kInputEventPointerMove,
  kInputEventPointerAbsolute,
  kInputEventPointerButton,
  kInputEventScroll,
} input_event_kind_t;

typedef enum {
  kInputModifierShift = 0x01,
  kInputModifierControl = 0x02,
  kInputModifierAlt = 0x04,
  kInputModifierMeta = 0x08,
} input_modifier_t;

typedef struct {
  input_event_kind_t kind;
  int code;
  int modifiers;
  bool down;
  int x;
  int y;
  int width;
  int height;
  int horizontal;
  int vertical;
} input_event_t;

size_t input_event_parse_next(const uint8_t *packet, size_t size, input_event_t *event);

int input_event_evdev_keycode(int virtual_key);

#endif
