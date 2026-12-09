#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "input_event.h"

static int g_failures;

static void check(bool condition, const char *description)
{
  if (!condition) {
    printf("FAIL: %s\n", description);
    g_failures++;
  }
}

static void put_u32_be(uint8_t *target, uint32_t value)
{
  target[0] = (uint8_t)(value >> 24);
  target[1] = (uint8_t)(value >> 16);
  target[2] = (uint8_t)(value >> 8);
  target[3] = (uint8_t)value;
}

static void put_u32_le(uint8_t *target, uint32_t value)
{
  target[0] = (uint8_t)value;
  target[1] = (uint8_t)(value >> 8);
  target[2] = (uint8_t)(value >> 16);
  target[3] = (uint8_t)(value >> 24);
}

static void put_i16_le(uint8_t *target, int value)
{
  uint16_t bits = (uint16_t)(int16_t)value;
  target[0] = (uint8_t)bits;
  target[1] = (uint8_t)(bits >> 8);
}

static void put_i16_be(uint8_t *target, int value)
{
  uint16_t bits = (uint16_t)(int16_t)value;
  target[0] = (uint8_t)(bits >> 8);
  target[1] = (uint8_t)bits;
}

static size_t build_key(uint8_t *packet, uint32_t magic, int virtual_key, int modifiers)
{
  memset(packet, 0, 32);
  put_u32_be(packet, 10);
  put_u32_le(packet + 4, magic);
  packet[8] = 0;
  put_i16_le(packet + 9, virtual_key);
  packet[11] = (uint8_t)modifiers;
  return 14;
}

int main(void)
{
  uint8_t packet[64];
  input_event_t event;

  size_t size = build_key(packet, 0x03, 'A', kInputModifierShift);
  check(input_event_parse_next(packet, size, &event) > 0, "a key down packet parses");
  check(event.kind == kInputEventKey, "the key packet reports a key event");
  check(event.code == 30, "the key maps to the evdev code for A");
  check(event.down, "the key down packet reports a press");
  check(event.modifiers == kInputModifierShift, "the shift modifier survives parsing");

  size = build_key(packet, 0x04, 'A', 0);
  check(input_event_parse_next(packet, size, &event) > 0, "a key up packet parses");
  check(!event.down, "the key up packet reports a release");

  size = build_key(packet, 0x03, 0x41 + 200, 0);
  check(input_event_parse_next(packet, size, &event) == size,
        "an unmapped virtual key is consumed without injecting");
  check(event.kind == kInputEventNone, "an unmapped virtual key asks for no injection");

  memset(packet, 0, sizeof packet);
  put_u32_be(packet, 14);
  put_u32_le(packet + 4, 0x05);
  put_i16_be(packet + 8, 640);
  put_i16_be(packet + 10, 360);
  put_i16_be(packet + 14, 1280);
  put_i16_be(packet + 16, 720);
  check(input_event_parse_next(packet, 18, &event) > 0, "an absolute pointer packet parses");
  check(event.kind == kInputEventPointerAbsolute, "the absolute packet reports a pointer");
  check(event.x == 640 && event.y == 360, "the absolute position survives parsing");
  check(event.width == 1280 && event.height == 720, "the reference size survives parsing");

  memset(packet, 0, sizeof packet);
  put_u32_be(packet, 8);
  put_u32_le(packet + 4, 0x07);
  put_i16_be(packet + 8, -12);
  put_i16_be(packet + 10, 7);
  check(input_event_parse_next(packet, 12, &event) > 0, "a relative pointer packet parses");
  check(event.x == -12 && event.y == 7, "the relative delta survives parsing");

  memset(packet, 0, sizeof packet);
  put_u32_be(packet, 8);
  put_u32_le(packet + 4, 0x08);
  packet[8] = 1;
  check(input_event_parse_next(packet, 12, &event) > 0, "a pointer button down packet parses");
  check(event.kind == kInputEventPointerButton && event.down && event.code == 1,
        "the button and direction survive parsing");

  memset(packet, 0, sizeof packet);
  put_u32_be(packet, 10);
  put_u32_le(packet + 4, 0x0A);
  put_i16_be(packet + 8, 3);
  put_i16_be(packet + 10, 0);
  check(input_event_parse_next(packet, 14, &event) > 0, "a scroll packet parses");
  check(event.vertical == -3, "scrolling up reports a negative step for the injector");

  memset(packet, 0, sizeof packet);
  put_u32_be(packet, 6);
  put_u32_le(packet + 4, 0x55000001);
  put_i16_be(packet + 8, -2);
  check(input_event_parse_next(packet, 10, &event) > 0, "a horizontal scroll packet parses");
  check(event.horizontal == -2, "the horizontal step survives parsing");

  memset(packet, 0, sizeof packet);
  put_u32_be(packet, 10);
  put_u32_le(packet + 4, 0x7F);
  check(input_event_parse_next(packet, 14, &event) == 14, "an unknown magic is consumed");
  check(event.kind == kInputEventNone, "an unknown magic asks for no injection");

  size = build_key(packet, 0x03, 'A', 0);
  check(input_event_parse_next(packet, 6, &event) == 0, "a truncated header is refused");
  put_u32_be(packet, 4000);
  check(input_event_parse_next(packet, size, &event) == 0,
        "a declared size past the buffer is refused");
  put_u32_be(packet, 2);
  check(input_event_parse_next(packet, size, &event) == 0,
        "a declared size below the header is refused");

  size_t batched = build_key(packet, 0x03, 'B', 0);
  memcpy(packet + batched, packet, batched);
  size_t consumed = input_event_parse_next(packet, batched * 2, &event);
  check(consumed == 14, "one packet of a batch reports its own size");
  check(event.code == 48, "the first packet of a batch parses");
  consumed = input_event_parse_next(packet + consumed, batched, &event);
  check(consumed == 14, "the second packet of a batch reports its own size");
  check(event.code == 48, "the second packet of a batch parses");

  memset(packet, 0, sizeof packet);
  put_u32_be(packet, 10);
  put_u32_le(packet + 4, 0x00000017);
  check(input_event_parse_next(packet, 14, &event) == 14, "an unhandled packet is consumed");
  check(event.kind == kInputEventNone, "an unhandled packet asks for no injection");

  check(input_event_evdev_keycode('Z') == 44, "Z maps to its evdev code");
  check(input_event_evdev_keycode(0x25) == 105, "the left arrow maps to its evdev code");
  check(input_event_evdev_keycode(0x1234) == 0, "an unknown virtual key maps to nothing");

  if (g_failures == 0) {
    printf("input_event: ALL OK\n");
    return 0;
  }
  printf("input_event: %d failure(s)\n", g_failures);
  return 1;
}
