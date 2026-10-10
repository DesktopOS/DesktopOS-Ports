#pragma once
#include <cstdint>

namespace desktop::vnc {

// The lock states that choose what a key sends, tracked from the keys' own presses.
struct Locks {
  bool capsLock = false;
  // On at start, as on most keyboards after boot; nothing reports the real state.
  bool numLock = true;
};

// The X keysym a key sends to the server, or 0 for a key the server is not told about. Keys are
// the ordinals of drivers/keyboard.capnp's Key, which names physical keys; they are read as a US
// layout. `shifted` and Caps Lock choose a printable key's character, as the server expects the
// keysym of what was typed with Shift still reported separately; Num Lock chooses between the
// keypad's digits and its editing keys.
uint32_t keysym(uint16_t key, bool shifted, const Locks &locks);

// Whether a key is Shift, and toggles a lock when pressed.
bool isShift(uint16_t key);
void toggle(uint16_t key, Locks &locks);

} // namespace desktop::vnc
