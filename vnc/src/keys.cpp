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

// The keypad's keys with Num Lock off, from 0 to 9 and then the decimal point.
static constexpr uint32_t kKeypadEditing[] = {
    XK_KP_Insert, XK_KP_End,   XK_KP_Down, XK_KP_Next, XK_KP_Left, XK_KP_Begin,
    XK_KP_Right,  XK_KP_Home,  XK_KP_Up,   XK_KP_Prior,
};

uint32_t keysym(uint16_t value, bool shifted, const Locks &locks) {
  const auto key = static_cast<Key>(value);
  // Printable ASCII keysyms are the characters themselves.
  if (const auto printable = character(key, shifted, locks.capsLock)) {
    return printable;
  }
  if (key >= Key::F1 && key <= Key::F24) {
    return XK_F1 + (value - static_cast<unsigned>(Key::F1));
  }
  if (key >= Key::KP0 && key <= Key::KP9) {
    const auto digit = value - static_cast<unsigned>(Key::KP0);
    return locks.numLock ? XK_KP_0 + digit : kKeypadEditing[digit];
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
  case Key::LEFT_SUPER:
    return XK_Super_L;
  case Key::RIGHT_SUPER:
    return XK_Super_R;
  case Key::MENU:
    return XK_Menu;
  case Key::PRINT_SCREEN:
    return XK_Print;
  case Key::SCROLL_LOCK:
    return XK_Scroll_Lock;
  case Key::PAUSE:
    return XK_Pause;
  case Key::NUM_LOCK:
    return XK_Num_Lock;
  case Key::KP_DIVIDE:
    return XK_KP_Divide;
  case Key::KP_MULTIPLY:
    return XK_KP_Multiply;
  case Key::KP_SUBTRACT:
    return XK_KP_Subtract;
  case Key::KP_ADD:
    return XK_KP_Add;
  case Key::KP_ENTER:
    return XK_KP_Enter;
  case Key::KP_DECIMAL:
    return locks.numLock ? XK_KP_Decimal : XK_KP_Delete;
  case Key::KP_EQUAL:
    return XK_KP_Equal;
  default:
    // Brightness and volume never reach windows; unknown keys have no meaning to send.
    return 0;
  }
}

bool isShift(uint16_t value) {
  const auto key = static_cast<Key>(value);
  return key == Key::LEFT_SHIFT || key == Key::RIGHT_SHIFT;
}

void toggle(uint16_t value, Locks &locks) {
  const auto key = static_cast<Key>(value);
  if (key == Key::CAPS_LOCK) {
    locks.capsLock = !locks.capsLock;
  } else if (key == Key::NUM_LOCK) {
    locks.numLock = !locks.numLock;
  }
}

} // namespace desktop::vnc
