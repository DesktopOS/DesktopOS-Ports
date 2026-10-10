#pragma once
#include <atomic>
#include <base/event.h>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <rfb/rfbclient.h>
#include <string>
#include <thread>
#include <vector>
#include <window/geometry.h>

namespace desktop::vnc {

// Set on the window's end of the event whenever anything in Shared changed.
inline constexpr uint32_t kChanged = userSignal(0);

// The remote screen as the window draws it: a copy the network thread brings up to date at the end
// of each framebuffer update, so the window never reads pixels being decoded.
struct Screen {
  // BGRA, as window surfaces are, width × height with no padding.
  std::vector<uint32_t> pixels;
  uint32_t width = 0;
  uint32_t height = 0;
  // In screen pixels, since the window last took them.
  std::vector<window::Rectangle> damage;
  // The size changed since the window last looked.
  bool resized = false;
};

// The server's cursor: premultiplied BGRA, width × height, its hotspot in its own pixels. Empty
// when the server hides its cursor.
struct Cursor {
  std::vector<uint32_t> pixels;
  uint32_t width = 0, height = 0;
  uint32_t hotspotX = 0, hotspotY = 0;
};

// What libvncclient asked for while authenticating, and the answer from the window.
struct Prompt {
  enum class Kind { kNone, kPassword, kCredential };
  Kind kind = Kind::kNone;
  // Set by the window's answer; `given` false means it was cancelled.
  bool answered = false;
  bool given = false;
  std::string user, password;
};

// Input and requests for the server, queued by the window and sent by the network thread.
struct Message {
  enum class Kind { kKey, kPointer, kText, kResize };
  Kind kind = Kind::kPointer;
  bool down = false;
  uint32_t keysym = 0;
  // A pointer position, or the desktop size asked for.
  uint16_t x = 0;
  uint16_t y = 0;
  uint8_t buttons = 0;
  // For kText: UTF-8, as the window's clipboard holds it.
  std::string text;
};

// How far the connection has got.
enum class Phase { kConnecting, kConnected, kEnded };

// Everything the network thread and the window share, guarded by `mutex`. The thread holds a
// reference of its own, so a thread still connecting when the window goes can be left to finish.
struct Shared {
  std::mutex mutex;
  Phase phase = Phase::kConnecting;
  // Once ended: whether the window asked for it, and why not otherwise.
  bool failed = false;
  std::string error;

  // Known once connected.
  std::string name;
  Screen screen;
  // The server takes SetDesktopSize: it has described its screen with ExtendedDesktopSize.
  bool resizable = false;

  Prompt prompt;
  std::condition_variable prompted;

  // Text the server put on its clipboard, Latin-1, since the window last took it.
  std::optional<std::string> clipboard;
  // A shape the server sent since the window last took it.
  std::optional<Cursor> cursor;

  std::vector<Message> queue;

  // The thread's: libvncclient's arguments, then the host.
  std::vector<std::string> arguments;
  rfbClient *client = nullptr;
  std::vector<window::Rectangle> updated;
  base::Event threadEnd, windowEnd;
  int wake[2] = {-1, -1};
  std::atomic<bool> wakePending{false};
  std::atomic<bool> stopping{false};
  // The connected socket, once rfbInitClient has made it, for stop() to shut down.
  std::atomic<int> socket{-1};

  ~Shared();
  void signal() { threadEnd.signalPeer(0, kChanged); }
};

// Connects to a server on a thread of its own, the only one that reads from or writes to it, and
// keeps it until stopped. The window shares `shared()` and watches `changes()`.
class Connection {
public:
  // libvncclient's options, then the host, as on the command line.
  explicit Connection(std::vector<std::string> arguments);

  // Whether libvncclient's log, and the reason a connection failed, go to standard output and
  // error. On by default.
  static void log(bool enabled);
  ~Connection();

  Connection(const Connection &) = delete;
  Connection &operator=(const Connection &) = delete;

  // Starts the thread. False if it, its wake pipe or its event could not be made.
  bool start();

  // Ends the connection. A thread past connecting is joined; one still connecting or
  // authenticating, which can block for as long as the network does, is left to finish on its
  // own, and `detached()` says so.
  void stop();
  bool detached() const { return detached_; }

  // Queues input for the server. Pointer motion replaces queued motion with the same buttons.
  void send(std::vector<Message> messages);

  // Answers the prompt the thread is waiting on.
  void answer(bool given, std::string user, std::string password);

  Shared &shared() { return *shared_; }

  // The window's end: watch it for kChanged, and clear the bit before looking at what changed.
  base::EventRef changes() const { return base::EventRef(shared_->windowEnd.handle()); }

private:
  std::shared_ptr<Shared> shared_;
  std::thread thread_;
  bool detached_ = false;
};

} // namespace desktop::vnc
