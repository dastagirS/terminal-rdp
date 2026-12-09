#include "input_inject.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/input-event-codes.h>
#include <linux/uinput.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include "log.h"

enum {
  kButtonLeft = 0x01,
  kButtonMiddle = 0x02,
  kButtonRight = 0x03,
  kAbsoluteMaximum = 32767,
};

struct input_inject {
  int fd;
  int virtual_x;
  int virtual_y;
};

static bool write_event(int fd, int type, int code, int value)
{
  struct input_event event;
  memset(&event, 0, sizeof event);
  event.type = (uint16_t)type;
  event.code = (uint16_t)code;
  event.value = value;
  return write(fd, &event, sizeof event) == (ssize_t)sizeof event;
}

static bool write_sync(int fd)
{
  return write_event(fd, EV_SYN, SYN_REPORT, 0);
}

static bool enable_key(int fd, int code)
{
  return ioctl(fd, UI_SET_KEYBIT, code) == 0;
}

static const int kKeyboardCodes[] = {
    KEY_ESC,      KEY_1,        KEY_2,        KEY_3,        KEY_4,       KEY_5,
    KEY_6,        KEY_7,        KEY_8,        KEY_9,        KEY_0,       KEY_MINUS,
    KEY_EQUAL,    KEY_BACKSPACE, KEY_TAB,     KEY_Q,        KEY_W,       KEY_E,
    KEY_R,        KEY_T,        KEY_Y,        KEY_U,        KEY_I,       KEY_O,
    KEY_P,        KEY_LEFTBRACE, KEY_RIGHTBRACE, KEY_ENTER, KEY_LEFTCTRL, KEY_A,
    KEY_S,        KEY_D,        KEY_F,        KEY_G,        KEY_H,       KEY_J,
    KEY_K,        KEY_L,        KEY_SEMICOLON, KEY_APOSTROPHE, KEY_GRAVE, KEY_LEFTSHIFT,
    KEY_BACKSLASH, KEY_Z,       KEY_X,        KEY_C,        KEY_V,       KEY_B,
    KEY_N,        KEY_M,        KEY_COMMA,    KEY_DOT,      KEY_SLASH,   KEY_RIGHTSHIFT,
    KEY_KPENTER,  KEY_LEFTALT,  KEY_SPACE,    KEY_CAPSLOCK, KEY_F1,      KEY_F2,
    KEY_F3,       KEY_F4,       KEY_F5,       KEY_F6,       KEY_F7,      KEY_F8,
    KEY_F9,       KEY_F10,      KEY_F11,      KEY_F12,      KEY_INSERT,  KEY_HOME,
    KEY_PAGEUP,   KEY_DELETE,   KEY_END,      KEY_PAGEDOWN, KEY_RIGHT,   KEY_LEFT,
    KEY_DOWN,     KEY_UP,       KEY_RIGHTCTRL, KEY_RIGHTALT, KEY_LEFTMETA, KEY_COMPOSE,
};

static bool setup_keyboard_bits(int fd)
{
  if (ioctl(fd, UI_SET_EVBIT, EV_KEY) != 0 || ioctl(fd, UI_SET_EVBIT, EV_SYN) != 0) {
    return false;
  }
  for (size_t index = 0; index < sizeof kKeyboardCodes / sizeof kKeyboardCodes[0]; index++) {
    if (!enable_key(fd, kKeyboardCodes[index])) {
      return false;
    }
  }
  return enable_key(fd, BTN_LEFT) && enable_key(fd, BTN_RIGHT) && enable_key(fd, BTN_MIDDLE);
}

static bool setup_pointer_bits(int fd)
{
  if (ioctl(fd, UI_SET_EVBIT, EV_REL) != 0 || ioctl(fd, UI_SET_EVBIT, EV_ABS) != 0 ||
      ioctl(fd, UI_SET_RELBIT, REL_WHEEL) != 0 || ioctl(fd, UI_SET_RELBIT, REL_HWHEEL) != 0 ||
      ioctl(fd, UI_SET_ABSBIT, ABS_X) != 0 || ioctl(fd, UI_SET_ABSBIT, ABS_Y) != 0) {
    return false;
  }

  struct uinput_abs_setup axis;
  memset(&axis, 0, sizeof axis);
  axis.absinfo.minimum = 0;
  axis.absinfo.maximum = kAbsoluteMaximum;
  axis.absinfo.resolution = 1;
  axis.code = ABS_X;
  if (ioctl(fd, UI_ABS_SETUP, &axis) != 0) {
    return false;
  }
  axis.code = ABS_Y;
  return ioctl(fd, UI_ABS_SETUP, &axis) == 0;
}

input_inject_t *input_inject_open(int screen_width, int screen_height, char *error,
                                  size_t error_size)
{
  if (screen_width <= 0 || screen_height <= 0) {
    snprintf(error, error_size, "input: the screen size %dx%d is not usable", screen_width,
             screen_height);
    return NULL;
  }

  int fd = open("/dev/uinput", O_WRONLY | O_NONBLOCK | O_CLOEXEC);
  if (fd < 0) {
    snprintf(error, error_size,
             "input: cannot open /dev/uinput: %s (add this user to the input group, or install a "
             "udev rule that grants it)",
             strerror(errno));
    return NULL;
  }

  if (!setup_keyboard_bits(fd) || !setup_pointer_bits(fd)) {
    snprintf(error, error_size, "input: cannot declare the virtual device bits: %s",
             strerror(errno));
    close(fd);
    return NULL;
  }

  struct uinput_setup setup;
  memset(&setup, 0, sizeof setup);
  setup.id.bustype = BUS_USB;
  setup.id.vendor = 0x1d6b;
  setup.id.product = 0x0104;
  snprintf(setup.name, sizeof setup.name, "terminal-rdp virtual input");
  if (ioctl(fd, UI_DEV_SETUP, &setup) != 0 || ioctl(fd, UI_DEV_CREATE) != 0) {
    snprintf(error, error_size, "input: cannot create the virtual device: %s", strerror(errno));
    close(fd);
    return NULL;
  }

  input_inject_t *inject = calloc(1, sizeof(*inject));
  if (inject == NULL) {
    ioctl(fd, UI_DEV_DESTROY);
    close(fd);
    snprintf(error, error_size, "input: out of memory");
    return NULL;
  }
  inject->fd = fd;
  inject->virtual_x = kAbsoluteMaximum / 2;
  inject->virtual_y = kAbsoluteMaximum / 2;
  log_info("input: virtual keyboard and pointer ready at %dx%d", screen_width, screen_height);
  return inject;
}

static bool send_pointer_absolute(input_inject_t *inject, int x, int y, int width, int height,
                                  char *error, size_t error_size)
{
  if (width <= 0 || height <= 0) {
    snprintf(error, error_size, "input: the pointer reference %dx%d is not usable", width, height);
    return false;
  }
  int target_x = (int)((long)x * kAbsoluteMaximum / width);
  int target_y = (int)((long)y * kAbsoluteMaximum / height);
  if (target_x < 0) {
    target_x = 0;
  }
  if (target_y < 0) {
    target_y = 0;
  }
  if (target_x > kAbsoluteMaximum) {
    target_x = kAbsoluteMaximum;
  }
  if (target_y > kAbsoluteMaximum) {
    target_y = kAbsoluteMaximum;
  }
  inject->virtual_x = target_x;
  inject->virtual_y = target_y;
  return write_absolute(inject, error, error_size);
}

static bool write_absolute(input_inject_t *inject, char *error, size_t error_size)
{
  if (!write_event(inject->fd, EV_ABS, ABS_X, inject->virtual_x) ||
      !write_event(inject->fd, EV_ABS, ABS_Y, inject->virtual_y) || !write_sync(inject->fd)) {
    snprintf(error, error_size, "input: cannot move the pointer: %s", strerror(errno));
    return false;
  }
  return true;
}

static bool send_pointer_move(input_inject_t *inject, int delta_x, int delta_y, char *error,
                              size_t error_size)
{
  if (delta_x == 0 && delta_y == 0) {
    return true;
  }
  inject->virtual_x += delta_x;
  inject->virtual_y += delta_y;
  if (inject->virtual_x < 0) {
    inject->virtual_x = 0;
  }
  if (inject->virtual_y < 0) {
    inject->virtual_y = 0;
  }
  if (inject->virtual_x > kAbsoluteMaximum) {
    inject->virtual_x = kAbsoluteMaximum;
  }
  if (inject->virtual_y > kAbsoluteMaximum) {
    inject->virtual_y = kAbsoluteMaximum;
  }
  log_debug("input: pointer at %d,%d of %d", inject->virtual_x, inject->virtual_y,
            kAbsoluteMaximum);
  return write_absolute(inject, error, error_size);
}

static int button_code(int button)
{
  switch (button) {
    case kButtonMiddle:
      return BTN_MIDDLE;
    case kButtonRight:
      return BTN_RIGHT;
    default:
      return BTN_LEFT;
  }
}

static bool send_modifiers(input_inject_t *inject, int modifiers, char *error, size_t error_size)
{
  static const struct {
    int bit;
    int code;
  } kModifiers[] = {
      {kInputModifierControl, KEY_LEFTCTRL},
      {kInputModifierAlt, KEY_LEFTALT},
      {kInputModifierShift, KEY_LEFTSHIFT},
      {kInputModifierMeta, KEY_LEFTMETA},
  };
  for (size_t index = 0; index < sizeof kModifiers / sizeof kModifiers[0]; index++) {
    int state = (modifiers & kModifiers[index].bit) != 0 ? 1 : 0;
    if (!write_event(inject->fd, EV_KEY, kModifiers[index].code, state)) {
      snprintf(error, error_size, "input: cannot set a modifier: %s", strerror(errno));
      return false;
    }
  }
  return true;
}

bool input_inject_send(input_inject_t *inject, const input_event_t *event, char *error,
                       size_t error_size)
{
  if (inject == NULL || event == NULL) {
    snprintf(error, error_size, "input: nothing to inject into");
    return false;
  }

  switch (event->kind) {
    case kInputEventKey: {
      if (!send_modifiers(inject, event->modifiers, error, error_size)) {
        return false;
      }
      if (!write_event(inject->fd, EV_KEY, event->code, event->down ? 1 : 0) ||
          !write_sync(inject->fd)) {
        snprintf(error, error_size, "input: cannot send a key: %s", strerror(errno));
        return false;
      }
      return true;
    }
    case kInputEventPointerAbsolute:
      return send_pointer_absolute(inject, event->x, event->y, event->width, event->height, error,
                                   error_size);
    case kInputEventPointerMove:
      return send_pointer_move(inject, event->x, event->y, error, error_size);
    case kInputEventPointerButton: {
      int code = button_code(event->code);
      if (!write_event(inject->fd, EV_KEY, code, event->down ? 1 : 0) || !write_sync(inject->fd)) {
        snprintf(error, error_size, "input: cannot send a button: %s", strerror(errno));
        return false;
      }
      return true;
    }
    case kInputEventScroll: {
      if (event->vertical != 0 && !write_event(inject->fd, EV_REL, REL_WHEEL, event->vertical)) {
        snprintf(error, error_size, "input: cannot scroll: %s", strerror(errno));
        return false;
      }
      if (event->horizontal != 0 &&
          !write_event(inject->fd, EV_REL, REL_HWHEEL, event->horizontal)) {
        snprintf(error, error_size, "input: cannot scroll sideways: %s", strerror(errno));
        return false;
      }
      if (!write_sync(inject->fd)) {
        snprintf(error, error_size, "input: cannot finish a scroll: %s", strerror(errno));
        return false;
      }
      return true;
    }
    case kInputEventNone:
      break;
  }
  snprintf(error, error_size, "input: nothing to inject");
  return false;
}

void input_inject_close(input_inject_t *inject)
{
  if (inject == NULL) {
    return;
  }
  if (inject->fd >= 0) {
    ioctl(inject->fd, UI_DEV_DESTROY);
    close(inject->fd);
  }
  free(inject);
}

const char *input_inject_name(void)
{
  return "uinput";
}
