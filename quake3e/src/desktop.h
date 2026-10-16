#pragma once

// The C interface between the engine's platform hooks in platform.c and the C++ in window.cpp and
// sound.cpp, which use the system's libraries. The engine's headers are C, and its hooks stay in C
// with them.

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// The window, its input and its clipboard, which a thread of window.cpp's own serves. Every
// function here is called on the engine's thread.

// Opens the window with `title` on first use, asking for it to be fullscreen when `fullscreen` is
// nonzero, then waits for its first configuration. 0 on success; -1 if it could not be opened.
int desktop_window_open(const char *title, int fullscreen);

// The window's size in pixels, from its latest configuration.
void desktop_window_size(int *width, int *height);

// The channel VK_DESKTOP_window_surface takes, from Window.connect. Valid while the window is open.
uint64_t desktop_window_surface(void);

// Ends the window's thread and closes the window. The engine's exit calls it.
void desktop_window_close(void);

enum desktop_input_kind {
  // `key`, a Quake key number, went down (`down`) or up. `repeat` marks a held key's repetition.
  DESKTOP_INPUT_KEY,
  // `character` was typed, ASCII by the US layout, with Control's letters as control characters.
  DESKTOP_INPUT_CHARACTER,
  // The captured pointer moved by `dx`, `dy` device counts, positive right and down.
  DESKTOP_INPUT_MOTION,
  // The window gained (`down`) or lost keyboard focus; keys and buttons held are released.
  DESKTOP_INPUT_FOCUS,
  // The window's size changed; desktop_window_size has the new one.
  DESKTOP_INPUT_RESIZE,
  // The close button was pressed.
  DESKTOP_INPUT_CLOSE,
  // A paste was asked for with Super+V.
  DESKTOP_INPUT_PASTE,
};

typedef struct desktop_input {
  enum desktop_input_kind kind;
  int key;
  int down;
  int repeat;
  int character;
  int dx, dy;
} desktop_input;

// Takes up to `capacity` events that arrived since the last call, oldest first; how many.
int desktop_window_input(desktop_input *events, int capacity);

// Asks for the pointer to be captured, for relative motion, or released. Capture is asked for
// again only after a click in the window once the user has released it with Super+Escape.
void desktop_window_capture(int enabled);

// Whether Caps Lock is on, as the presses this window received toggled it.
int desktop_window_caps_lock(void);

// The clipboard's text, from malloc, or null if it is empty or could not be read.
char *desktop_window_clipboard(void);

// Sound: one stereo stream of signed 16-bit samples through the Audio service, which a thread of
// sound.cpp's own feeds from `buffer`, a ring of `samples` samples (half as many frames), at
// `rate` frames a second. 0 on success.
int desktop_sound_open(uint32_t rate, int16_t *buffer, uint32_t samples);

// The sample the stream will read next, an even index in the ring.
uint32_t desktop_sound_position(void);

// Held while the engine writes the ring, so the stream reads none of it meanwhile.
void desktop_sound_lock(void);
void desktop_sound_unlock(void);

void desktop_sound_close(void);

#ifdef __cplusplus
}
#endif
