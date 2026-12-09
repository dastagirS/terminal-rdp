#include "input_event.h"

#include <string.h>

enum {
  kMagicKeyDown = 0x03,
  kMagicKeyUp = 0x04,
  kMagicPointerAbsolute = 0x05,
  kMagicPointerMoveRelative = 0x06,
  kMagicPointerMoveRelativeGen5 = 0x07,
  kMagicPointerButtonDown = 0x08,
  kMagicPointerButtonUp = 0x09,
  kMagicScroll = 0x0A,
  kMagicScrollHorizontal = 0x55000001,
  kHeaderBytes = 8,
  kDeclaredMinimum = 4,
  kKeyboardDeclared = 10,
  kKeyboardPaddedDeclared = 12,
  kKeyboardKeyOffset = 9,
  kKeyboardModifierOffset = 11,
  kPointerMoveDeclared = 8,
  kPointerAbsoluteDeclared = 14,
  kPointerButtonDeclared = 5,
  kScrollDeclared = 10,
  kScrollHorizontalDeclared = 6,
};

typedef struct {
  int virtual_key;
  int evdev;
} key_entry_t;

static const key_entry_t kKeys[] = {
    {'A', 30},        {'B', 48},        {'C', 46},        {'D', 32},         {'E', 18},
    {'F', 33},        {'G', 34},        {'H', 35},        {'I', 23},         {'J', 36},
    {'K', 37},        {'L', 38},        {'M', 50},        {'N', 49},         {'O', 24},
    {'P', 25},        {'Q', 16},        {'R', 19},        {'S', 31},         {'T', 20},
    {'U', 22},        {'V', 47},        {'W', 17},        {'X', 45},         {'Y', 21},
    {'Z', 44},        {'1', 2},         {'2', 3},         {'3', 4},          {'4', 5},
    {'5', 6},         {'6', 7},         {'7', 8},         {'8', 9},          {'9', 10},
    {'0', 11},        {0x20, 57},       {0x0D, 28},       {0x09, 15},        {0x08, 14},
    {0x1B, 1},        {0x25, 105},      {0x26, 103},      {0x27, 106},       {0x28, 108},
    {0x2D, 110},      {0x2E, 111},      {0x24, 102},      {0x23, 107},       {0x21, 104},
    {0x22, 109},      {0x10, 42},       {0x11, 29},       {0x12, 56},        {0x14, 58},
    {0x5B, 125},      {0x70, 59},       {0x71, 60},       {0x72, 61},        {0x73, 62},
    {0x74, 63},       {0x75, 64},       {0x76, 65},       {0x77, 66},        {0x78, 67},
    {0x79, 68},       {0x7A, 87},       {0x7B, 88},       {0xBA, 39},        {0xBB, 13},
    {0xBC, 51},       {0xBD, 12},       {0xBE, 52},       {0xBF, 53},        {0xC0, 41},
    {0xDB, 26},       {0xDC, 43},       {0xDD, 27},       {0xDE, 40},        {0xE2, 86},
};

static uint32_t read_u32_be(const uint8_t *source)
{
  return ((uint32_t)source[0] << 24) | ((uint32_t)source[1] << 16) | ((uint32_t)source[2] << 8) |
         (uint32_t)source[3];
}

static uint32_t read_u32_le(const uint8_t *source)
{
  return (uint32_t)source[0] | ((uint32_t)source[1] << 8) | ((uint32_t)source[2] << 16) |
         ((uint32_t)source[3] << 24);
}

static int read_i16_be(const uint8_t *source)
{
  return (int)(int16_t)(((uint16_t)source[0] << 8) | (uint16_t)source[1]);
}

static int read_i16_le(const uint8_t *source)
{
  return (int)(int16_t)((uint16_t)source[0] | ((uint16_t)source[1] << 8));
}

int input_event_evdev_keycode(int virtual_key)
{
  for (size_t index = 0; index < sizeof kKeys / sizeof kKeys[0]; index++) {
    if (kKeys[index].virtual_key == virtual_key) {
      return kKeys[index].evdev;
    }
  }
  return 0;
}

static bool declared_fits(uint32_t declared, size_t size, uint32_t minimum)
{
  if (declared < minimum) {
    return false;
  }
  return (size_t)declared + 4 <= size;
}

size_t input_event_parse_next(const uint8_t *packet, size_t size, input_event_t *event)
{
  if (packet == NULL || event == NULL || size < kHeaderBytes) {
    return 0;
  }
  memset(event, 0, sizeof(*event));

  uint32_t declared = read_u32_be(packet);
  if (!declared_fits(declared, size, kDeclaredMinimum)) {
    return 0;
  }
  size_t consumed = (size_t)declared + 4;

  switch (read_u32_le(packet + 4)) {
    case kMagicKeyDown:
    case kMagicKeyUp: {
      if (!declared_fits(declared, size, kKeyboardDeclared)) {
        return consumed;
      }
      int virtual_key = read_i16_le(packet + kKeyboardKeyOffset);
      int evdev = input_event_evdev_keycode(virtual_key);
      int modifiers = packet[kKeyboardModifierOffset];
      if (evdev == 0 && declared >= kKeyboardPaddedDeclared) {
        virtual_key = read_i16_le(packet + kKeyboardKeyOffset + 1);
        evdev = input_event_evdev_keycode(virtual_key);
        modifiers = packet[kKeyboardModifierOffset + 1];
      }
      if (evdev == 0) {
        return consumed;
      }
      event->kind = kInputEventKey;
      event->code = evdev;
      event->modifiers = modifiers;
      event->down = read_u32_le(packet + 4) == kMagicKeyDown;
      return consumed;
    }
    case kMagicPointerAbsolute: {
      if (!declared_fits(declared, size, kPointerAbsoluteDeclared)) {
        return consumed;
      }
      event->kind = kInputEventPointerAbsolute;
      event->x = read_i16_be(packet + 8);
      event->y = read_i16_be(packet + 10);
      event->width = read_i16_be(packet + 14);
      event->height = read_i16_be(packet + 16);
      if (event->width <= 0 || event->height <= 0) {
        event->kind = kInputEventNone;
      }
      return consumed;
    }
    case kMagicPointerMoveRelative:
    case kMagicPointerMoveRelativeGen5: {
      if (!declared_fits(declared, size, kPointerMoveDeclared)) {
        return consumed;
      }
      event->kind = kInputEventPointerMove;
      event->x = read_i16_be(packet + 8);
      event->y = read_i16_be(packet + 10);
      return consumed;
    }
    case kMagicPointerButtonDown:
    case kMagicPointerButtonUp: {
      if (!declared_fits(declared, size, kPointerButtonDeclared)) {
        return consumed;
      }
      event->kind = kInputEventPointerButton;
      event->code = packet[8];
      event->down = read_u32_le(packet + 4) == kMagicPointerButtonDown;
      return consumed;
    }
    case kMagicScroll: {
      if (!declared_fits(declared, size, kScrollDeclared)) {
        return consumed;
      }
      event->kind = kInputEventScroll;
      event->vertical = -read_i16_be(packet + 8);
      event->horizontal = read_i16_be(packet + 10);
      return consumed;
    }
    case kMagicScrollHorizontal: {
      if (!declared_fits(declared, size, kScrollHorizontalDeclared)) {
        return consumed;
      }
      event->kind = kInputEventScroll;
      event->horizontal = read_i16_be(packet + 8);
      return consumed;
    }
    default:
      return consumed;
  }
}
