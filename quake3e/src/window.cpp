#include "desktop.h"
#include <array>
#include <base/channel.h>
#include <base/event.h>
#include <base/executor.h>
#include <base/log.h>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <keyboard.capnp.h>
#include <mutex>
#include <pointer.capnp.h>
#include <string>
#include <thread>
#include <vector>
#include <window/window.h>

extern "C" {
#include "client/keycodes.h"
}

// The window runs on a thread of its own with its own executor, since the engine's loop never
// waits in one: it calls desktop_window_input once a frame and presents through Vulkan, whose
// window surface makes its own connections to the window (services/windows.md, Buffers drawn on a
// GPU). The thread translates input into Quake's key numbers and queues it; the engine's requests,
// for pointer capture, the clipboard and the end, are recorded under the mutex and announced by
// setting a signal on the thread's event.
namespace desktop::quake {
namespace {
constexpr uint32_t kRequest = userSignal(0);

// Events kept for the engine at most. Past this, input is dropped and held keys are released, as
// for a lost-input report.
constexpr size_t kMaximumEvents = 1024;

// The size asked for, which the window has when it floats. Tiled, the layout decides.
constexpr uint32_t kWidth = 1280;
constexpr uint32_t kHeight = 960;

// The ASCII character a key types on the US layout, or 0.
int character(Key key, bool shifted, bool capsLock) {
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

// Quake's key number for a key, or 0. Letters, digits and punctuation are their unshifted
// characters, as the engine's bindings name them.
int keyNumber(Key key) {
  if (const auto typed = character(key, false, false)) {
    return typed;
  }
  if (key >= Key::F1 && key <= Key::F15) {
    return K_F1 + static_cast<int>(key) - static_cast<int>(Key::F1);
  }
  switch (key) {
  case Key::ENTER:
    return K_ENTER;
  case Key::TAB:
    return K_TAB;
  case Key::BACKSPACE:
    return K_BACKSPACE;
  case Key::ESCAPE:
    return K_ESCAPE;
  case Key::LEFT_SHIFT:
  case Key::RIGHT_SHIFT:
    return K_SHIFT;
  case Key::LEFT_CONTROL:
  case Key::RIGHT_CONTROL:
    return K_CTRL;
  case Key::LEFT_ALT:
  case Key::RIGHT_ALT:
    return K_ALT;
  case Key::CAPS_LOCK:
    return K_CAPSLOCK;
  case Key::UP:
    return K_UPARROW;
  case Key::DOWN:
    return K_DOWNARROW;
  case Key::LEFT:
    return K_LEFTARROW;
  case Key::RIGHT:
    return K_RIGHTARROW;
  case Key::HOME:
    return K_HOME;
  case Key::END:
    return K_END;
  case Key::INSERT:
    return K_INS;
  case Key::DELETE:
    return K_DEL;
  case Key::PAGE_UP:
    return K_PGUP;
  case Key::PAGE_DOWN:
    return K_PGDN;
  case Key::NUM_LOCK:
    return K_KP_NUMLOCK;
  case Key::KP_DIVIDE:
    return K_KP_SLASH;
  case Key::KP_MULTIPLY:
    return K_KP_STAR;
  case Key::KP_SUBTRACT:
    return K_KP_MINUS;
  case Key::KP_ADD:
    return K_KP_PLUS;
  case Key::KP_ENTER:
    return K_KP_ENTER;
  case Key::KP0:
    return K_KP_INS;
  case Key::KP1:
    return K_KP_END;
  case Key::KP2:
    return K_KP_DOWNARROW;
  case Key::KP3:
    return K_KP_PGDN;
  case Key::KP4:
    return K_KP_LEFTARROW;
  case Key::KP5:
    return K_KP_5;
  case Key::KP6:
    return K_KP_RIGHTARROW;
  case Key::KP7:
    return K_KP_HOME;
  case Key::KP8:
    return K_KP_UPARROW;
  case Key::KP9:
    return K_KP_PGUP;
  case Key::KP_DECIMAL:
    return K_KP_DEL;
  case Key::KP_EQUAL:
    return K_KP_EQUALS;
  case Key::PRINT_SCREEN:
    return K_PRINT;
  case Key::SCROLL_LOCK:
    return K_SCROLLOCK;
  case Key::PAUSE:
    return K_PAUSE;
  case Key::MENU:
    return K_MENU;
  default:
    return 0;
  }
}

class Thread {
public:
  // Opens the window once. Later calls answer whether it is still open.
  bool open(const char *title, bool fullscreen) {
    if (thread_.joinable()) {
      std::lock_guard lock(mutex_);
      return opened_ && !ended_;
    }
    if (!executor_.valid()) {
      base::logError("Quake3: could not allocate the window's executor.");
      return false;
    }
    auto events = base::Event::create();
    requests_ = std::move(events.first);
    received_ = std::move(events.second);
    title_ = title;
    fullscreen_ = fullscreen;
    thread_ = std::thread([this] {
      executor_.spawn(run());
      executor_.run();
      window_.stop();
      executor_.drain();
      window_.close();
    });

    std::unique_lock lock(mutex_);
    changed_.wait(lock, [this] { return opened_ || ended_; });
    return opened_;
  }

  void size(int *width, int *height) {
    std::lock_guard lock(mutex_);
    *width = static_cast<int>(width_);
    *height = static_cast<int>(height_);
  }

  uint32_t surface() {
    std::lock_guard lock(mutex_);
    return static_cast<uint32_t>(static_cast<uint64_t>(surface_.handle()));
  }

  int take(desktop_input *into, int capacity) {
    std::lock_guard lock(mutex_);
    int count = 0;
    while (count < capacity && !events_.empty()) {
      into[count++] = events_.front();
      events_.pop_front();
    }
    return count;
  }

  void capture(bool enabled) {
    std::lock_guard lock(mutex_);
    if (wantCapture_ != enabled) {
      wantCapture_ = enabled;
      request();
    }
  }

  bool capsLock() {
    std::lock_guard lock(mutex_);
    return capsLock_;
  }

  char *clipboard() {
    std::unique_lock lock(mutex_);
    if (!opened_ || ended_) {
      return nullptr;
    }
    clipboardWanted_ = true;
    clipboardAnswered_ = false;
    request();
    changed_.wait(lock, [this] { return clipboardAnswered_ || ended_; });
    if (!clipboardAnswered_ || clipboard_.empty()) {
      return nullptr;
    }
    return strdup(clipboard_.c_str());
  }

  void close() {
    if (!thread_.joinable()) {
      return;
    }
    {
      std::lock_guard lock(mutex_);
      stopping_ = true;
      request();
    }
    thread_.join();
    surface_.reset();
  }

private:
  // Wakes the thread's requests task. Called with the mutex held.
  void request() { requests_.signalPeer(0, kRequest); }

  // Queues an event for the engine. Called with the mutex held.
  void push(const desktop_input &event) {
    if (events_.size() >= kMaximumEvents) {
      events_.clear();
      events_.push_back({.kind = DESKTOP_INPUT_FOCUS, .down = focused_ ? 1 : 0});
      return;
    }
    events_.push_back(event);
  }

  void ended() {
    {
      std::lock_guard lock(mutex_);
      ended_ = true;
      push({.kind = DESKTOP_INPUT_CLOSE});
    }
    changed_.notify_all();
    window_.stop();
    executor_.stop();
  }

  base::Task run() {
    auto presentation =
        fullscreen_ ? window::Presentation::kFullscreen : window::Presentation::kNormal;
    if (!co_await window_.open(title_.c_str(), window::Role::kTiled, presentation)) {
      base::logError("Quake3: could not open a window.");
      ended();
      co_return;
    }
    (void)co_await window_.setSize(kWidth, kHeight);
    auto surface = co_await window_.connect();
    if (!surface.valid()) {
      base::logError("Quake3: could not connect to the window for Vulkan.");
      ended();
      co_return;
    }
    // A window has no size until the compositor first configures it.
    while (!window_.configuration().pixelWidth() || !window_.configuration().pixelHeight()) {
      if (!co_await window_.reconfigured()) {
        base::logError("Quake3: the window was never configured.");
        ended();
        co_return;
      }
    }

    {
      std::lock_guard lock(mutex_);
      surface_ = std::move(surface);
      width_ = window_.configuration().pixelWidth();
      height_ = window_.configuration().pixelHeight();
      opened_ = true;
    }
    changed_.notify_all();
    executor_.spawn(input());
    executor_.spawn(configure());
    executor_.spawn(requests());
  }

  base::Task configure() {
    while (co_await window_.reconfigured()) {
      const auto width = window_.configuration().pixelWidth();
      const auto height = window_.configuration().pixelHeight();
      std::lock_guard lock(mutex_);
      if (width && height && (width != width_ || height != height_)) {
        width_ = width;
        height_ = height;
        push({.kind = DESKTOP_INPUT_RESIZE});
      }
    }
    if (!stopped()) {
      base::logError("Quake3: the window's configuration ended.");
      ended();
    }
  }

  base::Task input() {
    std::vector<window::Event> events;
    while (co_await window_.input(events)) {
      bool reconcile = false;
      {
        std::lock_guard lock(mutex_);
        for (const auto &event : events) {
          reconcile = handle(event) || reconcile;
        }
      }
      if (reconcile) {
        updateCapture();
      }
    }
    if (!stopped()) {
      base::logError("Quake3: the window's input ended.");
      ended();
    }
  }

  // Translates one event, with the mutex held. True when capture may need asking for again.
  bool handle(const window::Event &event) {
    switch (event.kind) {
    case window::Input::kClose:
      push({.kind = DESKTOP_INPUT_CLOSE});
      return false;
    case window::Input::kFocused:
    case window::Input::kUnfocused:
      focused_ = event.kind == window::Input::kFocused;
      releaseKeys();
      push({.kind = DESKTOP_INPUT_FOCUS, .down = focused_ ? 1 : 0});
      released_ = false;
      return true;
    case window::Input::kReset:
    case window::Input::kKeyboardCaptureChanged:
      releaseKeys();
      push({.kind = DESKTOP_INPUT_FOCUS, .down = focused_ ? 1 : 0});
      return false;
    case window::Input::kCaptureChanged:
      captured_ = event.captured;
      // Ended while asked for, as Super+Escape, focus loss (reported before `unfocused`), a modal
      // dialog or blanking end it: the compositor allows it again after a left click in the window
      // or a change of focus, so it is not asked for until then. See services/windows.md, Relative
      // pointer capture.
      if (!captured_ && requested_) {
        requested_ = false;
        released_ = true;
      }
      releaseButtons();
      return true;
    case window::Input::kRelativeMotion:
      if (captured_ && (event.dx || event.dy)) {
        if (!events_.empty() && events_.back().kind == DESKTOP_INPUT_MOTION) {
          events_.back().dx += event.dx;
          events_.back().dy += event.dy;
        } else {
          push({.kind = DESKTOP_INPUT_MOTION, .dx = event.dx, .dy = event.dy});
        }
      }
      return false;
    case window::Input::kButton: {
      const bool pressed = event.buttonAction == static_cast<uint8_t>(ButtonAction::PRESS);
      if (!captured_) {
        if (pressed && static_cast<Button>(event.button) == Button::LEFT && released_) {
          released_ = false;
          return true;
        }
        return false;
      }
      int key = 0;
      switch (static_cast<Button>(event.button)) {
      case Button::LEFT:
        key = K_MOUSE1;
        break;
      case Button::RIGHT:
        key = K_MOUSE2;
        break;
      case Button::MIDDLE:
        key = K_MOUSE3;
        break;
      default:
        return false;
      }
      const auto bit = 1u << (key - K_MOUSE1);
      if (pressed == ((buttons_ & bit) != 0)) {
        return false;
      }
      buttons_ = pressed ? (buttons_ | bit) : (buttons_ & ~bit);
      push({.kind = DESKTOP_INPUT_KEY, .key = key, .down = pressed ? 1 : 0});
      return false;
    }
    case window::Input::kScroll:
      // A wheel detent is 120; each whole one is a press and release of Quake's wheel keys.
      if (captured_) {
        scroll_ += event.scrollVertical;
        while (scroll_ <= -120 || scroll_ >= 120) {
          const int key = scroll_ < 0 ? K_MWHEELUP : K_MWHEELDOWN;
          scroll_ += scroll_ < 0 ? 120 : -120;
          push({.kind = DESKTOP_INPUT_KEY, .key = key, .down = 1});
          push({.kind = DESKTOP_INPUT_KEY, .key = key, .down = 0});
        }
      }
      return false;
    case window::Input::kPaste:
      push({.kind = DESKTOP_INPUT_PASTE});
      return false;
    case window::Input::kKey:
      key(event);
      return false;
    default:
      return false;
    }
  }

  void key(const window::Event &event) {
    if (event.key >= held_.size()) {
      return;
    }
    const auto key = static_cast<Key>(event.key);
    const auto action = static_cast<KeyAction>(event.keyAction);
    const bool pressed = action != KeyAction::RELEASE;
    const bool repeat = action == KeyAction::REPEAT;
    if (!repeat && held_[event.key] == pressed) {
      return;
    }
    held_[event.key] = pressed;
    if (key == Key::CAPS_LOCK && action == KeyAction::PRESS) {
      capsLock_ = !capsLock_;
    }

    const int number = keyNumber(key);
    if (!number) {
      return;
    }
    // Both physical Shift, Control and Alt keys are one Quake key, which is up only when both are.
    if (number == K_SHIFT || number == K_CTRL || number == K_ALT) {
      auto &count = number == K_SHIFT ? shift_ : number == K_CTRL ? control_ : alt_;
      if (repeat) {
        return;
      }
      count += pressed ? 1 : -1;
      if ((count == 1 && pressed) || (count == 0 && !pressed)) {
        push({.kind = DESKTOP_INPUT_KEY, .key = number, .down = pressed ? 1 : 0});
      }
      return;
    }

    push({.kind = DESKTOP_INPUT_KEY,
          .key = number,
          .down = pressed ? 1 : 0,
          .repeat = repeat ? 1 : 0});
    if (!pressed) {
      return;
    }
    // What the press types: Backspace and Escape as the console's editing expects, and Control's
    // letters as control characters.
    int typed = 0;
    if (key == Key::BACKSPACE) {
      typed = 'h' - 'a' + 1;
    } else if (key == Key::ESCAPE) {
      typed = K_ESCAPE;
    } else if (control_ && key >= Key::A && key <= Key::Z) {
      typed = static_cast<int>(key) - static_cast<int>(Key::A) + 1;
    } else {
      typed = character(key, shift_ > 0, capsLock_);
    }
    if (typed) {
      push({.kind = DESKTOP_INPUT_CHARACTER, .repeat = repeat ? 1 : 0, .character = typed});
    }
  }

  // Releases what the engine was told is held. Called with the mutex held.
  void releaseKeys() {
    held_.fill(false);
    shift_ = control_ = alt_ = 0;
    releaseButtons();
  }

  void releaseButtons() {
    for (int key = K_MOUSE1; key <= K_MOUSE3; ++key) {
      if (buttons_ & (1u << (key - K_MOUSE1))) {
        push({.kind = DESKTOP_INPUT_KEY, .key = key, .down = 0});
      }
    }
    buttons_ = 0;
    scroll_ = 0;
  }

  base::Task requests() {
    base::Watch watch(executor_, received_.handle(), kRequest);
    while (true) {
      // Cleared before looking, so a request made after this wakes the next await.
      received_.signal(kRequest, 0);
      bool stopping, readClipboard;
      {
        std::lock_guard lock(mutex_);
        stopping = stopping_;
        readClipboard = std::exchange(clipboardWanted_, false);
      }
      if (stopping) {
        break;
      }
      updateCapture();
      if (readClipboard) {
        std::string text;
        if (!co_await window_.readClipboard(text)) {
          text.clear();
        }
        {
          std::lock_guard lock(mutex_);
          clipboard_ = std::move(text);
          clipboardAnswered_ = true;
        }
        changed_.notify_all();
      }
      if (co_await watch != SystemCallError::kSuccess) {
        base::logError("Quake3: waiting for the engine's requests failed.");
        break;
      }
    }
    {
      std::lock_guard lock(mutex_);
      ended_ = true;
    }
    changed_.notify_all();
    window_.stop();
    executor_.stop();
  }

  bool stopped() {
    std::lock_guard lock(mutex_);
    return stopping_ || ended_;
  }

  // Asks for capture, or its end, when what the engine wants differs from what the window has. One
  // request at a time; each finished one looks again.
  void updateCapture() {
    bool wanted;
    {
      std::lock_guard lock(mutex_);
      if (changingCapture_ || stopping_ || ended_) {
        return;
      }
      wanted = wantCapture_ && focused_ && !released_;
      if (wanted == requested_) {
        return;
      }
      changingCapture_ = true;
      // Cleared before releasing, so the capture's end that follows is not taken for the user's.
      requested_ = requested_ && wanted;
    }
    executor_.spawn(setCapture(wanted));
  }

  base::Task setCapture(bool enabled) {
    const bool done = co_await window_.setRelativePointer(enabled);
    {
      std::lock_guard lock(mutex_);
      changingCapture_ = false;
      // Releasing always succeeds. A refused capture is not asked for again until a click or a
      // change of focus, since asking at once would be refused again.
      requested_ = enabled && done;
      if (enabled && !done) {
        released_ = true;
      }
    }
    updateCapture();
  }

  base::Executor executor_;
  window::Window window_{executor_};
  std::thread thread_;
  base::Event requests_, received_;
  std::string title_;
  bool fullscreen_ = false;

  std::mutex mutex_;
  std::condition_variable changed_;
  // Shared with the engine's thread, under the mutex.
  bool opened_ = false;
  bool ended_ = false;
  bool stopping_ = false;
  base::Channel surface_;
  uint32_t width_ = 0;
  uint32_t height_ = 0;
  std::deque<desktop_input> events_;
  bool wantCapture_ = false;
  bool capsLock_ = false;
  bool clipboardWanted_ = false;
  bool clipboardAnswered_ = false;
  std::string clipboard_;
  // The window thread's own, also under the mutex since handle() runs with it held.
  bool focused_ = false;
  bool captured_ = false;
  // Capture was asked for and granted, and has not ended since.
  bool requested_ = false;
  // Capture ended or was refused, and is not asked for until a left click or a change of focus.
  bool released_ = false;
  bool changingCapture_ = false;
  std::array<bool, 256> held_{};
  int shift_ = 0;
  int control_ = 0;
  int alt_ = 0;
  unsigned buttons_ = 0;
  int scroll_ = 0;
};

Thread *thread() {
  static Thread *instance = new Thread;
  return instance;
}
} // namespace
} // namespace desktop::quake

using desktop::quake::thread;

extern "C" int desktop_window_open(const char *title, int fullscreen) {
  return thread()->open(title, fullscreen != 0) ? 0 : -1;
}
extern "C" void desktop_window_size(int *width, int *height) { thread()->size(width, height); }
extern "C" uint32_t desktop_window_surface(void) { return thread()->surface(); }
extern "C" void desktop_window_close(void) { thread()->close(); }
extern "C" int desktop_window_input(desktop_input *events, int capacity) {
  return thread()->take(events, capacity);
}
extern "C" void desktop_window_capture(int enabled) { thread()->capture(enabled != 0); }
extern "C" int desktop_window_caps_lock(void) { return thread()->capsLock() ? 1 : 0; }
extern "C" char *desktop_window_clipboard(void) { return thread()->clipboard(); }
