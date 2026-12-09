#include "terminal_input.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "log.h"

static const short kVkBack = 0x08;
static const short kVkTab = 0x09;
static const short kVkReturn = 0x0D;
static const short kVkEscape = 0x1B;
static const short kVkPageUp = 0x21;
static const short kVkPageDown = 0x22;
static const short kVkEnd = 0x23;
static const short kVkHome = 0x24;
static const short kVkLeft = 0x25;
static const short kVkUp = 0x26;
static const short kVkRight = 0x27;
static const short kVkDown = 0x28;
static const short kVkInsert = 0x2D;
static const short kVkDelete = 0x2E;
static const short kVkSpace = 0x20;
static const short kVkF1 = 0x70;

static const short kVkSemicolon = 0xBA;
static const short kVkEquals = 0xBB;
static const short kVkComma = 0xBC;
static const short kVkMinus = 0xBD;
static const short kVkPeriod = 0xBE;
static const short kVkSlash = 0xBF;
static const short kVkBacktick = 0xC0;
static const short kVkLeftBracket = 0xDB;
static const short kVkBackslash = 0xDC;
static const short kVkRightBracket = 0xDD;
static const short kVkQuote = 0xDE;

static const char kModifierShift = 0x01;
static const char kModifierControl = 0x02;
static const char kModifierAlt = 0x04;

static const int kReferenceSize = 32767;

static const char kEscapeByte = 0x1D;

enum { kSequenceCapacity = 64 };
static const int kScrollStep = 120;
static const int kReleaseCaptureByte = 0x1A;
static const int kDiscontinuityCells = 6;
enum { kMaxUtf8Bytes = 4 };

static const long kKittyEscape = 57344;
static const long kKittyEnter = 57345;
static const long kKittyTab = 57346;
static const long kKittyBackspace = 57347;
static const long kKittyInsert = 57348;
static const long kKittyDelete = 57349;
static const long kKittyLeft = 57350;
static const long kKittyRight = 57351;
static const long kKittyUp = 57352;
static const long kKittyDown = 57353;
static const long kKittyPageUp = 57354;
static const long kKittyPageDown = 57355;
static const long kKittyHome = 57356;
static const long kKittyEnd = 57357;
static const long kKittyF1 = 57364;

typedef enum {
  PARSE_NORMAL,
  PARSE_ESCAPE,
  PARSE_CSI,
  PARSE_SS3,
} parse_state_t;

struct input {
  input_sink_t sink;
  parse_state_t state;
  char sequence[kSequenceCapacity];
  size_t sequence_length;
  char utf8[kMaxUtf8Bytes];
  size_t utf8_length;
  size_t utf8_expected;
  bool exit_requested;
  bool button_down[3];
  bool swallow_release[3];
  bool captured;
  bool have_last;
  int last_x;
  int last_y;
};

static void emit_key(input_t *input, short virtual_key, bool down, unsigned char modifiers)
{
  if (input->sink.key != NULL) {
    input->sink.key(input->sink.context, virtual_key, down, modifiers);
  }
}

static void send_keypress(input_t *input, short virtual_key, unsigned char modifiers)
{
  emit_key(input, virtual_key, true, modifiers);
  emit_key(input, virtual_key, false, modifiers);
}

static bool ascii_to_virtual_key(unsigned char byte, short *virtual_key, unsigned char *modifiers)
{
  *modifiers = 0;
  if (byte >= 'a' && byte <= 'z') {
    *virtual_key = (short)('A' + (byte - 'a'));
    return true;
  }
  if (byte >= 'A' && byte <= 'Z') {
    *virtual_key = (short)byte;
    *modifiers = kModifierShift;
    return true;
  }
  if (byte >= '0' && byte <= '9') {
    *virtual_key = (short)byte;
    return true;
  }

  static const struct {
    unsigned char plain;
    unsigned char shifted;
    short virtual_key;
  } punctuation[] = {
      {';', ':', kVkSemicolon},   {'=', '+', kVkEquals},    {',', '<', kVkComma},
      {'-', '_', kVkMinus},       {'.', '>', kVkPeriod},    {'/', '?', kVkSlash},
      {'`', '~', kVkBacktick},    {'[', '{', kVkLeftBracket},
      {'\\', '|', kVkBackslash},  {']', '}', kVkRightBracket},
      {'\'', '"', kVkQuote},      {'!', '!', '1'},          {'@', '@', '2'},
      {'#', '#', '3'},            {'$', '$', '4'},          {'%', '%', '5'},
      {'^', '^', '6'},            {'&', '&', '7'},          {'*', '*', '8'},
      {'(', '(', '9'},            {')', ')', '0'},
  };

  if (byte == ' ') {
    *virtual_key = kVkSpace;
    return true;
  }
  if (byte == '!') {
    *virtual_key = '1';
    *modifiers = kModifierShift;
    return true;
  }
  if (byte == '@') {
    *virtual_key = '2';
    *modifiers = kModifierShift;
    return true;
  }
  if (byte == '#') {
    *virtual_key = '3';
    *modifiers = kModifierShift;
    return true;
  }
  if (byte == '$') {
    *virtual_key = '4';
    *modifiers = kModifierShift;
    return true;
  }
  if (byte == '%') {
    *virtual_key = '5';
    *modifiers = kModifierShift;
    return true;
  }
  if (byte == '^') {
    *virtual_key = '6';
    *modifiers = kModifierShift;
    return true;
  }
  if (byte == '&') {
    *virtual_key = '7';
    *modifiers = kModifierShift;
    return true;
  }
  if (byte == '*') {
    *virtual_key = '8';
    *modifiers = kModifierShift;
    return true;
  }
  if (byte == '(') {
    *virtual_key = '9';
    *modifiers = kModifierShift;
    return true;
  }
  if (byte == ')') {
    *virtual_key = '0';
    *modifiers = kModifierShift;
    return true;
  }

  for (size_t index = 0; index < sizeof(punctuation) / sizeof(punctuation[0]); index++) {
    if (byte == punctuation[index].plain) {
      *virtual_key = punctuation[index].virtual_key;
      return true;
    }
    if (byte == punctuation[index].shifted) {
      *virtual_key = punctuation[index].virtual_key;
      *modifiers = kModifierShift;
      return true;
    }
  }
  return false;
}

static bool kitty_functional_key(long codepoint, short *virtual_key)
{
  if (codepoint == kKittyEscape) {
    *virtual_key = kVkEscape;
  } else if (codepoint == kKittyEnter) {
    *virtual_key = kVkReturn;
  } else if (codepoint == kKittyTab) {
    *virtual_key = kVkTab;
  } else if (codepoint == kKittyBackspace) {
    *virtual_key = kVkBack;
  } else if (codepoint == kKittyInsert) {
    *virtual_key = kVkInsert;
  } else if (codepoint == kKittyDelete) {
    *virtual_key = kVkDelete;
  } else if (codepoint == kKittyLeft) {
    *virtual_key = kVkLeft;
  } else if (codepoint == kKittyRight) {
    *virtual_key = kVkRight;
  } else if (codepoint == kKittyUp) {
    *virtual_key = kVkUp;
  } else if (codepoint == kKittyDown) {
    *virtual_key = kVkDown;
  } else if (codepoint == kKittyPageUp) {
    *virtual_key = kVkPageUp;
  } else if (codepoint == kKittyPageDown) {
    *virtual_key = kVkPageDown;
  } else if (codepoint == kKittyHome) {
    *virtual_key = kVkHome;
  } else if (codepoint == kKittyEnd) {
    *virtual_key = kVkEnd;
  } else if (codepoint >= kKittyF1 && codepoint < kKittyF1 + 12) {
    *virtual_key = (short)(kVkF1 + (codepoint - kKittyF1));
  } else {
    return false;
  }
  return true;
}

bool input_mouse_captured(const input_t *input)
{
  return input->captured;
}

static void set_captured(input_t *input, bool captured)
{
  if (input->captured == captured) {
    return;
  }
  input->captured = captured;
  input->have_last = false;
  if (input->sink.capture != NULL) {
    input->sink.capture(input->sink.context, captured);
  }
}

static void send_absolute(input_t *input, double pane_x, double pane_y,
                          const input_viewport_t *viewport)
{
  if (input->sink.position == NULL) {
    return;
  }

  double relative_x = (pane_x - (double)viewport->image_x) / (double)viewport->image_width;
  double relative_y = (pane_y - (double)viewport->image_y) / (double)viewport->image_height;
  int x = (int)(relative_x * (double)kReferenceSize);
  int y = (int)(relative_y * (double)kReferenceSize);
  if (x < 0) {
    x = 0;
  }
  if (y < 0) {
    y = 0;
  }
  if (x > kReferenceSize) {
    x = kReferenceSize;
  }
  if (y > kReferenceSize) {
    y = kReferenceSize;
  }
  input->sink.position(input->sink.context, x, y, kReferenceSize, kReferenceSize);
}

static void handle_mouse(input_t *input, int buttons, int column, int row, bool release,
                         const input_viewport_t *viewport)
{
  if (viewport == NULL || viewport->pane_width <= 0 || viewport->pane_height <= 0 ||
      viewport->columns <= 0 || viewport->rows <= 0 || viewport->image_width <= 0 ||
      viewport->image_height <= 0) {
    return;
  }

  double pane_x = ((double)column - 0.5) * (double)viewport->pane_width / (double)viewport->columns;
  double pane_y = ((double)row - 0.5) * (double)viewport->pane_height / (double)viewport->rows;
  bool inside = pane_x >= (double)viewport->image_x && pane_y >= (double)viewport->image_y &&
                pane_x <= (double)(viewport->image_x + viewport->image_width) &&
                pane_y <= (double)(viewport->image_y + viewport->image_height);

  bool wheel = (buttons & 0x40) != 0;
  bool motion = (buttons & 0x20) != 0;
  int button_index = buttons & 0x03;
  log_debug("mouse: buttons %d at %d,%d release %d inside %d captured %d", buttons, column, row,
            release, inside, input->captured);

  if (wheel) {
    if (inside && !release && input->sink.scroll != NULL) {
      input->sink.scroll(input->sink.context, button_index == 0 ? kScrollStep : -kScrollStep);
    }
  } else if (!motion && button_index < 3) {
    bool down = !release;
    if (input->swallow_release[button_index]) {
      if (!down) {
        input->swallow_release[button_index] = false;
        input->button_down[button_index] = false;
      }
      return;
    }
    if (down && inside && !input->captured) {
      input->swallow_release[button_index] = true;
      input->button_down[button_index] = true;
      set_captured(input, true);
    } else if (input->button_down[button_index] != down) {
      input->button_down[button_index] = down;
      if (input->sink.button != NULL) {
        input->sink.button(input->sink.context, button_index + 1, down);
      }
    }
  }

  if (!inside && !input->captured) {
    input->have_last = false;
    return;
  }

  if (input->captured) {
    int reach_x = viewport->pane_width / viewport->columns * kDiscontinuityCells;
    int reach_y = viewport->pane_height / viewport->rows * kDiscontinuityCells;
    bool jumped = !input->have_last || abs((int)pane_x - input->last_x) > reach_x ||
                  abs((int)pane_y - input->last_y) > reach_y;
    if (jumped) {
      send_absolute(input, pane_x, pane_y, viewport);
    } else if (input->sink.relative != NULL) {
      int delta_x = (int)((pane_x - (double)input->last_x) * (double)kReferenceSize /
                          (double)viewport->image_width);
      int delta_y = (int)((pane_y - (double)input->last_y) * (double)kReferenceSize /
                          (double)viewport->image_height);
      if (delta_x != 0 || delta_y != 0) {
        input->sink.relative(input->sink.context, delta_x, delta_y);
      }
    }
    input->last_x = (int)pane_x;
    input->last_y = (int)pane_y;
    input->have_last = true;
    return;
  }

  send_absolute(input, pane_x, pane_y, viewport);
}

static short tilde_key(int number)
{
  switch (number) {
    case 1:
    case 7:
      return kVkHome;
    case 2:
      return kVkInsert;
    case 3:
      return kVkDelete;
    case 4:
    case 8:
      return kVkEnd;
    case 5:
      return kVkPageUp;
    case 6:
      return kVkPageDown;
    case 11:
      return kVkF1;
    case 12:
      return kVkF1 + 1;
    case 13:
      return kVkF1 + 2;
    case 14:
      return kVkF1 + 3;
    case 15:
      return kVkF1 + 4;
    case 17:
      return kVkF1 + 5;
    case 18:
      return kVkF1 + 6;
    case 19:
      return kVkF1 + 7;
    case 20:
      return kVkF1 + 8;
    case 21:
      return kVkF1 + 9;
    case 23:
      return kVkF1 + 10;
    case 24:
      return kVkF1 + 11;
    default:
      return 0;
  }
}

static void handle_csi(input_t *input, const input_viewport_t *viewport)
{
  input->sequence[input->sequence_length] = '\0';
  const char *sequence = input->sequence;
  char final = sequence[input->sequence_length - 1];

  if (sequence[0] == '<') {
    int buttons = 0;
    int column = 0;
    int row = 0;
    if (sscanf(sequence + 1, "%d;%d;%d", &buttons, &column, &row) == 3) {
      handle_mouse(input, buttons, column, row, final == 'm', viewport);
    }
    return;
  }

  if (final == 'u') {
    long codepoint = 0;
    long kitty_modifiers = 1;
    if (sscanf(sequence, "%ld;%ld", &codepoint, &kitty_modifiers) < 1) {
      return;
    }
    unsigned char modifiers = 0;
    long bits = kitty_modifiers > 1 ? kitty_modifiers - 1 : 0;
    if ((bits & 1) != 0) {
      modifiers |= kModifierShift;
    }
    if ((bits & 2) != 0) {
      modifiers |= kModifierAlt;
    }
    if ((bits & 4) != 0) {
      modifiers |= kModifierControl;
    }

    if ((codepoint == 'z' || codepoint == 'Z') && (bits & 4) != 0 && input->captured) {
      set_captured(input, false);
      return;
    }

    short virtual_key = 0;
    if (kitty_functional_key(codepoint, &virtual_key)) {
      send_keypress(input, virtual_key, modifiers);
      return;
    }
    if (codepoint >= 32 && codepoint < 127) {

      unsigned char character_modifiers = 0;
      if (ascii_to_virtual_key((unsigned char)codepoint, &virtual_key, &character_modifiers)) {
        send_keypress(input, virtual_key, (unsigned char)(modifiers | character_modifiers));
      }
      return;
    }

    char utf8[kMaxUtf8Bytes + 1];
    int length = 0;
    if (codepoint < 0x80) {
      utf8[length++] = (char)codepoint;
    } else if (codepoint < 0x800) {
      utf8[length++] = (char)(0xC0 | (codepoint >> 6));
      utf8[length++] = (char)(0x80 | (codepoint & 0x3F));
    } else if (codepoint < 0x10000) {
      utf8[length++] = (char)(0xE0 | (codepoint >> 12));
      utf8[length++] = (char)(0x80 | ((codepoint >> 6) & 0x3F));
      utf8[length++] = (char)(0x80 | (codepoint & 0x3F));
    } else {
      utf8[length++] = (char)(0xF0 | (codepoint >> 18));
      utf8[length++] = (char)(0x80 | ((codepoint >> 12) & 0x3F));
      utf8[length++] = (char)(0x80 | ((codepoint >> 6) & 0x3F));
      utf8[length++] = (char)(0x80 | (codepoint & 0x3F));
    }
    utf8[length] = '\0';
    if (input->sink.text != NULL) {
      input->sink.text(input->sink.context, utf8);
    }
    return;
  }

  if (final == '~') {
    int number = atoi(sequence);
    short virtual_key = tilde_key(number);
    if (virtual_key != 0) {
      send_keypress(input, virtual_key, 0);
    }
    return;
  }

  switch (final) {
    case 'A':
      send_keypress(input, kVkUp, 0);
      break;
    case 'B':
      send_keypress(input, kVkDown, 0);
      break;
    case 'C':
      send_keypress(input, kVkRight, 0);
      break;
    case 'D':
      send_keypress(input, kVkLeft, 0);
      break;
    case 'H':
      send_keypress(input, kVkHome, 0);
      break;
    case 'F':
      send_keypress(input, kVkEnd, 0);
      break;
    case 'Z':
      send_keypress(input, kVkTab, kModifierShift);
      break;
    default:

      break;
  }
}

static void handle_ss3(input_t *input, char final)
{
  switch (final) {
    case 'A':
      send_keypress(input, kVkUp, 0);
      break;
    case 'B':
      send_keypress(input, kVkDown, 0);
      break;
    case 'C':
      send_keypress(input, kVkRight, 0);
      break;
    case 'D':
      send_keypress(input, kVkLeft, 0);
      break;
    case 'H':
      send_keypress(input, kVkHome, 0);
      break;
    case 'F':
      send_keypress(input, kVkEnd, 0);
      break;
    case 'P':
      send_keypress(input, kVkF1, 0);
      break;
    case 'Q':
      send_keypress(input, kVkF1 + 1, 0);
      break;
    case 'R':
      send_keypress(input, kVkF1 + 2, 0);
      break;
    case 'S':
      send_keypress(input, kVkF1 + 3, 0);
      break;
    default:
      break;
  }
}

static void handle_control_byte(input_t *input, unsigned char byte)
{
  switch (byte) {
    case 0x00:
      send_keypress(input, 'A', kModifierControl);
      break;
    case 0x08:
    case 0x7F:
      send_keypress(input, kVkBack, 0);
      break;
    case 0x09:
      send_keypress(input, kVkTab, 0);
      break;
    case 0x0D:
    case 0x0A:
      send_keypress(input, kVkReturn, 0);
      break;
    case 0x1B:
      send_keypress(input, kVkEscape, 0);
      break;
    default:
      if (byte >= 0x01 && byte <= 0x1A) {
        send_keypress(input, (short)('A' + (byte - 1)), kModifierControl);
      }
      break;
  }
}

static void feed_byte(input_t *input, unsigned char byte, const input_viewport_t *viewport)
{
  switch (input->state) {
    case PARSE_NORMAL:
      if (byte == (unsigned char)kEscapeByte) {
        input->exit_requested = true;
        return;
      }
      if (byte == 0x1B) {
        input->state = PARSE_ESCAPE;
        return;
      }
      if (byte == (unsigned char)kReleaseCaptureByte && input->captured) {
        set_captured(input, false);
        return;
      }
      if (byte < 0x20 || byte == 0x7F) {
        handle_control_byte(input, byte);
        return;
      }
      if (byte < 0x80) {
        short virtual_key = 0;
        unsigned char modifiers = 0;
        if (ascii_to_virtual_key(byte, &virtual_key, &modifiers)) {
          send_keypress(input, virtual_key, modifiers);
        }
        return;
      }

      input->utf8[0] = (char)byte;
      input->utf8_length = 1;
      if ((byte & 0xE0) == 0xC0) {
        input->utf8_expected = 2;
      } else if ((byte & 0xF0) == 0xE0) {
        input->utf8_expected = 3;
      } else if ((byte & 0xF8) == 0xF0) {
        input->utf8_expected = 4;
      } else {
        input->utf8_expected = 0;
      }
      return;

    case PARSE_ESCAPE:
      if (byte == '[') {
        input->state = PARSE_CSI;
        input->sequence_length = 0;
        return;
      }
      if (byte == 'O') {
        input->state = PARSE_SS3;
        return;
      }

      input->state = PARSE_NORMAL;
      send_keypress(input, kVkEscape, 0);
      feed_byte(input, byte, viewport);
      return;

    case PARSE_CSI:
      if (input->sequence_length < (size_t)kSequenceCapacity - 1) {
        input->sequence[input->sequence_length++] = (char)byte;
      }

      if (byte >= 0x40 && byte <= 0x7E) {
        input->state = PARSE_NORMAL;
        handle_csi(input, viewport);
        input->sequence_length = 0;
      }
      return;

    case PARSE_SS3:
      input->state = PARSE_NORMAL;
      handle_ss3(input, (char)byte);
      return;
  }
}

input_t *input_create(input_sink_t sink, char *error, size_t error_size)
{
  input_t *input = calloc(1, sizeof(*input));
  if (input == NULL) {
    snprintf(error, error_size, "out of memory creating the input parser");
    return NULL;
  }
  input->sink = sink;
  return input;
}

void input_destroy(input_t *input) { free(input); }

bool input_begin(input_t *input, char *error, size_t error_size)
{
  (void)error;
  (void)error_size;

  static const char kEnable[] = "\033[?1003h\033[?1006h\033[>1u";
  ssize_t written = write(STDOUT_FILENO, kEnable, sizeof(kEnable) - 1);
  if (written != (ssize_t)(sizeof(kEnable) - 1)) {
    snprintf(error, error_size, "could not enable terminal input reporting");
    return false;
  }
  input->state = PARSE_NORMAL;
  input->sequence_length = 0;
  return true;
}

void input_end(input_t *input)
{
  if (input == NULL) {
    return;
  }

  for (int index = 0; index < 3; index++) {
    if (input->button_down[index]) {
      input->button_down[index] = false;
      if (input->sink.button != NULL) {
        input->sink.button(input->sink.context, index + 1, false);
      }
    }
  }

  static const char kDisable[] = "\033[<u\033[?1003l\033[?1006l";
  ssize_t ignored = write(STDOUT_FILENO, kDisable, sizeof(kDisable) - 1);
  (void)ignored;
  input->state = PARSE_NORMAL;
  input->sequence_length = 0;
}

void input_feed(input_t *input, const char *bytes, size_t count, const input_viewport_t *viewport)
{
  if (input == NULL || bytes == NULL) {
    return;
  }
  for (size_t index = 0; index < count; index++) {
    unsigned char byte = (unsigned char)bytes[index];

    if (input->utf8_length > 0) {
      if ((byte & 0xC0) == 0x80) {
        input->utf8[input->utf8_length++] = (char)byte;
        if (input->utf8_length >= input->utf8_expected) {
          input->utf8[input->utf8_length] = '\0';
          if (input->sink.text != NULL) {
            input->sink.text(input->sink.context, input->utf8);
          }
          input->utf8_length = 0;
          input->utf8_expected = 0;
        }
        continue;
      }

      log_debug("input: dropped a truncated UTF-8 sequence");
      input->utf8_length = 0;
      input->utf8_expected = 0;
    }

    if (input->state == PARSE_NORMAL && byte >= 0x80) {
      input->utf8[0] = (char)byte;
      input->utf8_length = 1;
      if ((byte & 0xE0) == 0xC0) {
        input->utf8_expected = 2;
      } else if ((byte & 0xF0) == 0xE0) {
        input->utf8_expected = 3;
      } else if ((byte & 0xF8) == 0xF0) {
        input->utf8_expected = 4;
      } else {
        input->utf8_expected = 0;
        input->utf8_length = 0;
      }
      continue;
    }

    feed_byte(input, byte, viewport);
  }
}

bool input_exit_requested(const input_t *input) { return input != NULL && input->exit_requested; }

void input_parse_for_test(input_t *input, const char *bytes, size_t count,
                          const input_viewport_t *viewport)
{
  input_feed(input, bytes, count, viewport);
}
