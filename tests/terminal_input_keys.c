#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "terminal_input.h"

static const int kVkUp = 0x26;
static const int kVkReturn = 0x0D;
static const int kVkTab = 0x09;
static const int kVkBack = 0x08;
static const int kVkEscape = 0x1B;
static const int kVkF5 = 0x70 + 4;
static const int kModifierShift = 0x01;
static const int kModifierControl = 0x02;
static const int kReferenceSize = 32767;

typedef enum {
  EVENT_KEY,
  EVENT_POSITION,
  EVENT_BUTTON,
  EVENT_SCROLL,
  EVENT_TEXT,
  EVENT_RELATIVE,
  EVENT_CAPTURE
} event_kind_t;

typedef struct {
  event_kind_t kind;
  int virtual_key;
  bool down;
  int modifiers;
  int x;
  int y;
  int width;
  int height;
  int button;
  int amount;
  char text[8];
} event_t;

enum { kMaxEvents = 32 };

typedef struct {
  event_t events[kMaxEvents];
  int count;
} recorder_t;

static void record(recorder_t *recorder, event_kind_t kind)
{
  if (recorder->count < kMaxEvents) {
    memset(&recorder->events[recorder->count], 0, sizeof(event_t));
    recorder->events[recorder->count].kind = kind;
    recorder->count++;
  }
}

static void on_key(void *context, int virtual_key, bool down, unsigned char modifiers)
{
  recorder_t *recorder = context;
  record(recorder, EVENT_KEY);
  event_t *event = &recorder->events[recorder->count - 1];
  event->virtual_key = virtual_key;
  event->down = down;
  event->modifiers = modifiers;
}

static void on_position(void *context, int x, int y, int width, int height)
{
  recorder_t *recorder = context;
  record(recorder, EVENT_POSITION);
  event_t *event = &recorder->events[recorder->count - 1];
  event->x = x;
  event->y = y;
  event->width = width;
  event->height = height;
}

static void on_relative(void *context, int delta_x, int delta_y)
{
  recorder_t *recorder = context;
  record(recorder, EVENT_RELATIVE);
  event_t *event = &recorder->events[recorder->count - 1];
  event->x = delta_x;
  event->y = delta_y;
}

static void on_capture(void *context, bool captured)
{
  recorder_t *recorder = context;
  record(recorder, EVENT_CAPTURE);
  recorder->events[recorder->count - 1].down = captured;
}

static void on_button(void *context, int button, bool down)
{
  recorder_t *recorder = context;
  record(recorder, EVENT_BUTTON);
  event_t *event = &recorder->events[recorder->count - 1];
  event->button = button;
  event->down = down;
}

static void on_scroll(void *context, int amount)
{
  recorder_t *recorder = context;
  record(recorder, EVENT_SCROLL);
  recorder->events[recorder->count - 1].amount = amount;
}

static void on_text(void *context, const char *utf8)
{
  recorder_t *recorder = context;
  record(recorder, EVENT_TEXT);
  event_t *event = &recorder->events[recorder->count - 1];
  snprintf(event->text, sizeof(event->text), "%s", utf8);
}

static int g_failures;

static void check(bool condition, const char *description)
{
  if (!condition) {
    printf("FAIL: %s\n", description);
    g_failures++;
  }
}

static void feed(input_t *input, recorder_t *recorder, const char *bytes,
                 const input_viewport_t *viewport)
{
  (void)recorder;
  input_parse_for_test(input, bytes, strlen(bytes), viewport);
}

int main(void)
{
  input_sink_t sink = {on_key,    on_position, on_relative, on_capture,
                       on_button, on_scroll,   on_text,     NULL};
  input_viewport_t viewport = {0};
  viewport.columns = 4;
  viewport.rows = 4;
  viewport.pane_width = 400;
  viewport.pane_height = 400;
  viewport.image_x = 0;
  viewport.image_y = 0;
  viewport.image_width = 400;
  viewport.image_height = 400;

  {
    recorder_t recorder;
    memset(&recorder, 0, sizeof recorder);
    sink.context = &recorder;
    input_t *input = input_create(sink, NULL, 0);

    feed(input, &recorder, "\033[<0;3;3M", &viewport);
    check(recorder.count == 2 && recorder.events[0].kind == EVENT_CAPTURE,
          "a click inside the frame captures the mouse");
    check(recorder.events[0].down, "the capture event says the mouse is captured");
    check(recorder.events[1].kind == EVENT_POSITION,
          "capturing realigns the host cursor to the click");
    check(input_mouse_captured(input), "the input reports a captured mouse");

    feed(input, &recorder, "\033[<0;3;3m", &viewport);
    check(recorder.count == 2, "the release that ends the capturing click is swallowed");

    recorder.count = 0;
    feed(input, &recorder, "\033[<35;4;3M", &viewport);
    check(recorder.count == 1 && recorder.events[0].kind == EVENT_RELATIVE,
          "motion while captured sends a relative move");
    check(recorder.events[0].x > 0 && recorder.events[0].y == 0,
          "the relative move follows the motion direction");

    feed(input, &recorder, "\033[122;8u", &viewport);
    check(!input_mouse_captured(input), "ctrl+alt+shift+z releases the mouse");
    check(recorder.count == 2 && recorder.events[1].kind == EVENT_CAPTURE &&
              !recorder.events[1].down,
          "the release is announced");

    recorder.count = 0;
    feed(input, &recorder, "\033[<35;2;3M", &viewport);
    check(recorder.count == 1 && recorder.events[0].kind == EVENT_POSITION,
          "motion after the release sends an absolute position again");
    input_destroy(input);
    sink.context = NULL;
  }

  {
    recorder_t recorder;
    memset(&recorder, 0, sizeof recorder);
    sink.context = &recorder;
    input_t *input = input_create(sink, NULL, 0);
    input_viewport_t fine = viewport;
    fine.columns = 20;
    fine.rows = 20;

    feed(input, &recorder, "\033[<0;10;10M", &fine);
    recorder.count = 0;
    feed(input, &recorder, "\033[<35;11;10M", &fine);
    check(recorder.count == 1 && recorder.events[0].kind == EVENT_RELATIVE,
          "a one cell move inside the frame is a relative move");

    recorder.count = 0;
    feed(input, &recorder, "\033[<35;2;2M", &fine);
    check(recorder.count == 1 && recorder.events[0].kind == EVENT_POSITION,
          "a jump of many cells realigns the host cursor");
    input_destroy(input);
    sink.context = NULL;
  }

  {
    recorder_t recorder;
    memset(&recorder, 0, sizeof(recorder));
    sink.context = &recorder;
    char error[128];
    input_t *input = input_create(sink, error, sizeof(error));
    check(input != NULL, "parser allocation");
    feed(input, &recorder, "a", &viewport);
    check(recorder.count == 2, "a is a press and a release");
    check(recorder.events[0].virtual_key == 'A', "a maps to VK_A");
    check(recorder.events[0].down && !recorder.events[1].down, "press then release");
    check(recorder.events[0].modifiers == 0, "a carries no modifier");
    input_destroy(input);
  }

  {
    recorder_t recorder;
    memset(&recorder, 0, sizeof(recorder));
    sink.context = &recorder;
    char error[128];
    input_t *input = input_create(sink, error, sizeof(error));
    feed(input, &recorder, "A", &viewport);
    check(recorder.count == 2 && recorder.events[0].modifiers == kModifierShift,
          "A carries Shift");
    input_destroy(input);
  }

  {
    recorder_t recorder;
    memset(&recorder, 0, sizeof(recorder));
    sink.context = &recorder;
    char error[128];
    input_t *input = input_create(sink, error, sizeof(error));
    feed(input, &recorder, "\x01", &viewport);
    check(recorder.count == 2 && recorder.events[0].virtual_key == 'A' &&
              recorder.events[0].modifiers == kModifierControl,
          "Ctrl+A is VK_A with Control");
    input_destroy(input);
  }

  {
    recorder_t recorder;
    memset(&recorder, 0, sizeof(recorder));
    sink.context = &recorder;
    char error[128];
    input_t *input = input_create(sink, error, sizeof(error));
    feed(input, &recorder, "\r\t\x7f", &viewport);
    check(recorder.count == 6, "return, tab and backspace each produce two events");
    check(recorder.events[0].virtual_key == kVkReturn, "CR is Return");
    check(recorder.events[2].virtual_key == kVkTab, "TAB is Tab");
    check(recorder.events[4].virtual_key == kVkBack, "DEL is Backspace");
    input_destroy(input);
  }

  {
    recorder_t recorder;
    memset(&recorder, 0, sizeof(recorder));
    sink.context = &recorder;
    char error[128];
    input_t *input = input_create(sink, error, sizeof(error));
    feed(input, &recorder, "\033[A", &viewport);
    check(recorder.count == 2 && recorder.events[0].virtual_key == kVkUp, "CSI A is Up");
    input_destroy(input);
  }

  {
    recorder_t recorder;
    memset(&recorder, 0, sizeof(recorder));
    sink.context = &recorder;
    char error[128];
    input_t *input = input_create(sink, error, sizeof(error));
    feed(input, &recorder, "\033OA", &viewport);
    check(recorder.count == 2 && recorder.events[0].virtual_key == kVkUp, "SS3 A is Up");
    input_destroy(input);
  }

  {
    recorder_t recorder;
    memset(&recorder, 0, sizeof(recorder));
    sink.context = &recorder;
    char error[128];
    input_t *input = input_create(sink, error, sizeof(error));
    feed(input, &recorder, "\033[15~", &viewport);
    check(recorder.count == 2 && recorder.events[0].virtual_key == kVkF5, "CSI 15~ is F5");
    input_destroy(input);
  }

  {
    recorder_t recorder;
    memset(&recorder, 0, sizeof(recorder));
    sink.context = &recorder;
    char error[128];
    input_t *input = input_create(sink, error, sizeof(error));
    feed(input, &recorder, "\033[Z", &viewport);
    check(recorder.count == 2 && recorder.events[0].virtual_key == kVkTab &&
              recorder.events[0].modifiers == kModifierShift,
          "CSI Z is Shift+Tab");
    input_destroy(input);
  }

  {
    recorder_t recorder;
    memset(&recorder, 0, sizeof(recorder));
    sink.context = &recorder;
    char error[128];
    input_t *input = input_create(sink, error, sizeof(error));
    feed(input, &recorder, "\033[97;5u", &viewport);
    check(recorder.count == 2 && recorder.events[0].virtual_key == 'A' &&
              recorder.events[0].modifiers == kModifierControl,
          "kitty CSI 97;5u is Ctrl+A");
    input_destroy(input);
  }

  {
    recorder_t recorder;
    memset(&recorder, 0, sizeof(recorder));
    sink.context = &recorder;
    char error[128];
    input_t *input = input_create(sink, error, sizeof(error));

    feed(input, &recorder, "\033[<35;2;2M", &viewport);
    check(recorder.count == 1, "mouse motion yields one position");
    check(recorder.events[0].kind == EVENT_POSITION, "mouse motion reports a position");
    check(recorder.events[0].width == kReferenceSize, "position uses the reference plane");
    check(recorder.events[0].x > 12000 && recorder.events[0].x < 12600,
          "cell centre maps into the middle of the frame");

    feed(input, &recorder, "\033[<0;2;2M", &viewport);
    check(recorder.count == 3 && recorder.events[1].kind == EVENT_CAPTURE,
          "the first click captures the mouse instead of clicking the host");

    feed(input, &recorder, "\033[<0;2;2m", &viewport);
    feed(input, &recorder, "\033[<0;2;2M", &viewport);
    check(recorder.count == 4 && recorder.events[3].kind == EVENT_BUTTON &&
              recorder.events[3].button == 1 && recorder.events[3].down,
          "a click while captured reaches the host");
    input_destroy(input);
  }

  {
    recorder_t recorder;
    memset(&recorder, 0, sizeof(recorder));
    sink.context = &recorder;
    char error[128];
    input_t *input = input_create(sink, error, sizeof(error));
    feed(input, &recorder, "\033[<0;2;2M\033[<0;2;2m", &viewport);
    check(recorder.count == 2 && recorder.events[0].kind == EVENT_CAPTURE,
          "the capturing click reaches nobody but the capture");
    feed(input, &recorder, "\033[<0;2;2M\033[<0;2;2m", &viewport);
    check(recorder.count == 4, "press and release yield one event each");
    check(recorder.events[2].kind == EVENT_BUTTON && recorder.events[2].down,
          "SGR M presses the button");
    check(recorder.events[3].kind == EVENT_BUTTON && !recorder.events[3].down,
          "SGR m releases the button");
    input_destroy(input);
  }

  {
    recorder_t recorder;
    memset(&recorder, 0, sizeof(recorder));
    sink.context = &recorder;
    char error[128];
    input_t *input = input_create(sink, error, sizeof(error));
    feed(input, &recorder, "\033[<64;1;1M", &viewport);
    check(recorder.count == 2 && recorder.events[0].kind == EVENT_SCROLL &&
              recorder.events[0].amount == 120,
          "wheel up sends a positive scroll");
    input_destroy(input);
  }

  {
    recorder_t recorder;
    memset(&recorder, 0, sizeof(recorder));
    sink.context = &recorder;
    char error[128];
    input_t *input = input_create(sink, error, sizeof(error));
    feed(input, &recorder, "\033[<65;1;1M", &viewport);
    check(recorder.count == 2 && recorder.events[0].amount == -120,
          "wheel down sends a negative scroll");
    input_destroy(input);
  }

  {
    recorder_t recorder;
    memset(&recorder, 0, sizeof(recorder));
    sink.context = &recorder;
    char error[128];
    input_t *input = input_create(sink, error, sizeof(error));

    input_viewport_t letterboxed = viewport;
    letterboxed.image_y = 100;
    letterboxed.image_height = 100;
    feed(input, &recorder, "\033[<0;1;1M", &letterboxed);
    check(recorder.count == 1 && recorder.events[0].kind == EVENT_BUTTON,
          "a click outside the frame reports no position");
    input_destroy(input);
  }

  {
    recorder_t recorder;
    memset(&recorder, 0, sizeof(recorder));
    sink.context = &recorder;
    char error[128];
    input_t *input = input_create(sink, error, sizeof(error));
    feed(input, &recorder, "\x1d", &viewport);
    check(input_exit_requested(input), "Ctrl+] requests exit");
    check(recorder.count == 0, "Ctrl+] is not forwarded to the host");
    input_destroy(input);
  }

  {
    recorder_t recorder;
    memset(&recorder, 0, sizeof(recorder));
    sink.context = &recorder;
    char error[128];
    input_t *input = input_create(sink, error, sizeof(error));
    feed(input, &recorder, "\xc3\xa9", &viewport);
    check(recorder.count == 1 && recorder.events[0].kind == EVENT_TEXT,
          "a multi-byte character is sent as text");
    check(strcmp(recorder.events[0].text, "\xc3\xa9") == 0, "the text is the whole character");
    input_destroy(input);
  }

  {
    recorder_t recorder;
    memset(&recorder, 0, sizeof(recorder));
    sink.context = &recorder;
    char error[128];
    input_t *input = input_create(sink, error, sizeof(error));

    feed(input, &recorder, "\033[", &viewport);
    check(recorder.count == 0, "a partial sequence produces nothing yet");
    feed(input, &recorder, "A", &viewport);
    check(recorder.count == 2 && recorder.events[0].virtual_key == kVkUp,
          "the rest of the sequence completes the key");
    input_destroy(input);
  }

  {
    recorder_t recorder;
    memset(&recorder, 0, sizeof(recorder));
    sink.context = &recorder;
    char error[128];
    input_t *input = input_create(sink, error, sizeof(error));
    feed(input, &recorder, "\033", &viewport);
    check(recorder.count == 0, "a lone escape waits for more bytes");
    feed(input, &recorder, "x", &viewport);
    check(recorder.count == 4, "Escape then x reports both keys");
    check(recorder.events[0].virtual_key == kVkEscape, "the first is Escape");
    check(recorder.events[2].virtual_key == 'X', "the second is the letter");
    input_destroy(input);
  }

  {
    recorder_t recorder;
    memset(&recorder, 0, sizeof(recorder));
    sink.context = &recorder;
    char error[128];
    input_t *input = input_create(sink, error, sizeof(error));

    feed(input, &recorder, "\033[4;384;640t\033[6;16;8t", &viewport);
    check(recorder.count == 0, "query replies are ignored");
    input_destroy(input);
  }

  if (g_failures == 0) {
    printf("terminal_input_keys: ALL OK\n");
    return 0;
  }
  printf("terminal_input_keys: %d failure(s)\n", g_failures);
  return 1;
}
