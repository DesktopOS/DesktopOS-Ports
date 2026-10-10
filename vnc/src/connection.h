#pragma once
#include <atomic>
#include <base/event.h>
#include <cstdint>
#include <mutex>
#include <rfb/rfbclient.h>
#include <string>
#include <thread>
#include <vector>
#include <window/geometry.h>

namespace desktop::vnc {

// Set on the window's end of the event when the screen changed or the connection ended.
inline constexpr uint32_t kScreenChanged = userSignal(0);

// The remote screen as the window draws it: a copy the network thread brings up to date at the end
// of each framebuffer update, so the window never reads pixels being decoded. Guarded by `mutex`.
struct Screen {
  std::mutex mutex;
  // BGRA, as window surfaces are, width × height with no padding.
  std::vector<uint32_t> pixels;
  uint32_t width = 0;
  uint32_t height = 0;
  // In screen pixels, since the window last took them.
  std::vector<window::Rectangle> damage;
  // The size changed since the window last looked.
  bool resized = false;
  // The connection ended; `failed` if not because the window asked.
  bool ended = false;
  bool failed = false;
};

// Input for the server, queued by the window and sent by the network thread.
struct Message {
  bool key = false;
  bool down = false;
  uint32_t keysym = 0;
  uint16_t x = 0;
  uint16_t y = 0;
  uint8_t buttons = 0;
};

// Owns a client that rfbInitClient has connected, and the thread that reads from and writes to it.
// Only that thread touches the client once started; the window shares `screen`, `send` and the
// event that reports changes.
class Connection {
public:
  explicit Connection(rfbClient *client);
  ~Connection();

  Connection(const Connection &) = delete;
  Connection &operator=(const Connection &) = delete;

  // Starts the thread. False if it, its wake pipe or its event could not be made.
  bool start();

  // Ends the connection and joins the thread. The window's end of the event stays usable.
  void stop();

  // Queues input for the server. Pointer motion replaces queued motion with the same buttons.
  void send(const Message *messages, size_t count);

  Screen &screen() { return screen_; }
  // The desktop's name as the server gave it when connecting.
  const std::string &name() const { return name_; }

  // The window's end: watch it for kScreenChanged, and clear the bit before taking the screen.
  base::EventRef changes() const { return base::EventRef(windowEnd_.handle()); }

private:
  static void received(rfbClient *client, int x, int y, int width, int height);
  static void finished(rfbClient *client);
  static Connection &of(rfbClient *client);

  void run();
  void publish();
  bool sendQueued();
  void end(bool failed);
  void wake();

  rfbClient *client_;
  std::string name_;
  Screen screen_;
  std::thread thread_;
  base::Event threadEnd_, windowEnd_;
  // Read by the thread's poll, written by send() and stop().
  int wake_[2] = {-1, -1};
  std::atomic<bool> wakePending_{false};
  std::atomic<bool> stopping_{false};

  std::mutex queueMutex_;
  std::vector<Message> queue_;

  // The thread's own: what this update has changed so far.
  std::vector<window::Rectangle> updated_;
};

} // namespace desktop::vnc
