#include "keys.h"
#include <keyboard.capnp.h>
#include <rfb/keysym.h>

namespace desktop::vnc {

static uint32_t character(Key key, bool shifted, bool capsLock) {
  const auto index = static_cast<unsigned>(key);
  if (key >= Key::A && key <= Key::Z) {
    return (shifted != capsLock ? 'A' : 'a') + index - static_cast<unsigned>(Key::A);
  }
  if (key >= Key::DIGIT0 && key <= Key::DIGIT9) {
    const auto digit = index - static_cast<unsigned>(Key::DIGIT0);
    return shifted ? ")!@#$%^&*("[digit] : '0' + digit;
  }
  switch (key) {
  case Key::GRAVE:
    return shifted ? '~' : '`';
  case Key::MINUS:
    return shifted ? '_' : '-';
  case Key::EQUAL:
    return shifted ? '+' : '=';
  case Key::LEFT_BRACKET:
    return shifted ? '{' : '[';
  case Key::RIGHT_BRACKET:
    return shifted ? '}' : ']';
  case Key::BACKSLASH:
    return shifted ? '|' : '\\';
  case Key::SEMICOLON:
    return shifted ? ':' : ';';
  case Key::APOSTROPHE:
    return shifted ? '"' : '\'';
  case Key::COMMA:
    return shifted ? '<' : ',';
  case Key::PERIOD:
    return shifted ? '>' : '.';
  case Key::SLASH:
    return shifted ? '?' : '/';
  case Key::SPACE:
    return ' ';
  default:
    return 0;
  }
}

uint32_t keysym(uint16_t value, bool shifted, bool capsLock) {
  const auto key = static_cast<Key>(value);
  // Printable ASCII keysyms are the characters themselves.
  if (const auto printable = character(key, shifted, capsLock)) {
    return printable;
  }
  switch (key) {
  case Key::ENTER:
    return XK_Return;
  case Key::TAB:
    return XK_Tab;
  case Key::BACKSPACE:
    return XK_BackSpace;
  case Key::ESCAPE:
    return XK_Escape;
  case Key::LEFT_SHIFT:
    return XK_Shift_L;
  case Key::RIGHT_SHIFT:
    return XK_Shift_R;
  case Key::CAPS_LOCK:
    return XK_Caps_Lock;
  case Key::LEFT_CONTROL:
    return XK_Control_L;
  case Key::RIGHT_CONTROL:
    return XK_Control_R;
  case Key::LEFT_ALT:
    return XK_Alt_L;
  case Key::RIGHT_ALT:
    return XK_Alt_R;
  case Key::UP:
    return XK_Up;
  case Key::DOWN:
    return XK_Down;
  case Key::LEFT:
    return XK_Left;
  case Key::RIGHT:
    return XK_Right;
  case Key::HOME:
    return XK_Home;
  case Key::END:
    return XK_End;
  case Key::INSERT:
    return XK_Insert;
  case Key::DELETE:
    return XK_Delete;
  case Key::PAGE_UP:
    return XK_Page_Up;
  case Key::PAGE_DOWN:
    return XK_Page_Down;
  default:
    // Brightness, volume and Super never reach windows; unknown keys have no meaning to send.
    return 0;
  }
}

bool isShift(uint16_t value) {
  const auto key = static_cast<Key>(value);
  return key == Key::LEFT_SHIFT || key == Key::RIGHT_SHIFT;
}

bool isCapsLock(uint16_t value) { return static_cast<Key>(value) == Key::CAPS_LOCK; }

} // namespace desktop::vnc
