#pragma once
#include "connection.h"
#include <array>
#include <base/executor.h>
#include <deque>
#include <vector>
#include <window/window.h>

namespace desktop::vnc {

// Where the remote screen is drawn in the window's pixels: scaled to fit, keeping its shape,
// centered, with black bars filling the rest.
struct Placement {
  uint32_t surfaceWidth = 0, surfaceHeight = 0;
  uint32_t x = 0, y = 0, width = 0, height = 0;
  // The remote screen's size it was made for.
  uint32_t screenWidth = 0, screenHeight = 0;

  bool operator==(const Placement &) const = default;
};

// The window on the executor's thread: presents the screen the connection keeps, and turns input
// into messages for the server.
class Viewer {
public:
  Viewer(base::Executor &executor, Connection &connection);

  // Opens the window and runs until it is closed or the connection ends. The exit status: 0 when
  // the window was closed, 1 on a failure or a lost connection.
  int run();

private:
  base::Task open();
  base::Task input();
  base::Task configure();
  base::Task present();

  void handle(const window::Event &event, std::vector<Message> &out);
  void pointer(int32_t x, int32_t y, std::vector<Message> &out);
  void releaseAll(std::vector<Message> &out);
  bool draw(window::Frame &frame, std::vector<window::Rectangle> &committed);
  void quit(int status);
  void fail(const char *message);

  base::Executor &executor_;
  Connection &connection_;
  window::Window window_{executor_};
  bool quitting_ = false;
  int status_ = 0;

  // The present task's: screen damage not yet drawn, whether everything must be, and what each
  // recent commit damaged, newest last, for frames whose contents are older.
  std::vector<window::Rectangle> pending_;
  bool redrawAll_ = true;
  // Set by the configure task.
  bool reconfigured_ = false;
  std::deque<std::vector<window::Rectangle>> history_;
  Placement placement_;

  // The input task's.
  int32_t pointerX_ = 0, pointerY_ = 0;
  uint8_t buttons_ = 0;
  int32_t scrollVertical_ = 0, scrollHorizontal_ = 0;
  bool capsLock_ = false;
  // The keysym sent for each held key, so its release names the same one whatever changed since.
  std::array<uint32_t, 256> held_{};
};

} // namespace desktop::vnc
