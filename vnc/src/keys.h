#pragma once
#include <cstdint>

namespace desktop::vnc {

// The X keysym a key sends to the server, or 0 for a key the server is not told about. Keys are
// the ordinals of drivers/keyboard.capnp's Key, which names physical keys; they are read as a US
// layout. `shifted` and `capsLock` choose a printable key's character, as the server expects the
// keysym of what was typed with Shift still reported separately.
uint32_t keysym(uint16_t key, bool shifted, bool capsLock);

// Whether a key is Shift, and whether it is Caps Lock, which the viewer tracks to choose
// characters.
bool isShift(uint16_t key);
bool isCapsLock(uint16_t key);

} // namespace desktop::vnc
