#pragma once
#include "connection.h"
#include "form.h"
#include "keys.h"
#include <array>
#include <base/executor.h>
#include <base/timer.h>
#include <coroutine>
#include <deque>
#include <memory>
#include <optional>
#include <string>
#include <ui/appearance.h>
#include <ui/fonts.h>
#include <ui/input.h>
#include <ui/paint.h>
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

// The window, on the executor's thread. It shows the form until a connection is made, then the
// remote screen, and turns input into messages for the server.
class Viewer {
public:
  // `options` are libvncclient's. With a host, connects at once, and a failure or the end of the
  // connection ends the program; without one, the form asks for a host, and comes back when a
  // connection fails or ends.
  Viewer(base::Executor &executor, std::vector<std::string> options, std::string host);

  // Opens the window and runs until it is closed, or until the connection to a host given on the
  // command line ends. The exit status: 0 when the window was closed, 1 on a failure or a lost
  // connection.
  int run();

  // Whether a connection still connecting was left to finish when the window closed.
  bool detached() const { return detached_; }

private:
  // Wakes the present task.
  struct Changed {
    Viewer &viewer;
    bool await_ready() const { return viewer.dirty_ || viewer.quitting_; }
    void await_suspend(std::coroutine_handle<> handle) { viewer.presenter_ = handle; }
    void await_resume() const {}
  };

  base::Task open();
  base::Task input();
  base::Task configure();
  base::Task present();
  base::Task watch(std::shared_ptr<Connection> connection);
  base::Task resizeDesktop();
  base::Task resizeWindow(uint32_t width, uint32_t height, std::string title);
  // When the remote screen appears, and when it goes back to the form.
  base::Task arrive();
  base::Task leaveRemote();
  // Puts the server's Latin-1 clipboard text, or UTF-8 text, on the window's clipboard.
  base::Task takeClipboard(std::string latin1);
  base::Task writeClipboard(std::string text);

  void connect(std::string host);
  void observe();
  void ended(bool failed, std::string error);
  void showForm(Form::Mode mode);
  void invalidate();

  void handle(const window::Event &event, std::vector<Message> &out);
  bool handleForm(const window::Event &event);
  void pointer(int32_t x, int32_t y, std::vector<Message> &out);
  void releaseAll(std::vector<Message> &out);
  bool drawForm(window::Frame &frame, std::vector<window::Rectangle> &committed);
  bool drawScreen(window::Frame &frame, std::vector<window::Rectangle> &committed);
  base::Async<bool> sendCursor();
  base::Async<bool> shareClipboard();
  void wantDesktop();
  void quit(int status);
  void fail(const char *message);

  base::Executor &executor_;
  window::Window window_{executor_};
  std::vector<std::string> options_;
  // Given on the command line, so the program ends with the connection.
  bool fixed_ = false;
  // The person cancelled a prompt, which ends the connection with the server's refusal.
  bool cancelled_ = false;
  bool quitting_ = false;
  bool detached_ = false;
  int status_ = 0;

  std::shared_ptr<Connection> connection_;
  // Showing the remote screen rather than the form.
  bool remote_ = false;

  // The form, and what draws it.
  Form form_;
  ui::Tree tree_;
  ui::Input formInput_;
  ui::AppearanceSettings appearance_;
  ui::Fonts fonts_;
  ui::Pictures pictures_ = ui::Pictures::installed();
  std::string_view formCursor_;
  // Where the form is in the window, in logical units, so pointer events can be moved onto it.
  float formX_ = 0, formY_ = 0;

  // The present task's: whether anything is to draw, screen damage not yet drawn, whether
  // everything must be, and what each recent commit damaged, newest last, for frames whose
  // contents are older.
  bool dirty_ = true;
  std::coroutine_handle<> presenter_;
  std::vector<window::Rectangle> pending_;
  bool redrawAll_ = true;
  std::deque<std::vector<window::Rectangle>> history_;
  Placement placement_;

  // The server's cursor, and the placement it was last sent to the window for.
  std::optional<Cursor> cursor_;
  bool cursorSent_ = false;
  Placement cursorPlacement_;

  // The clipboard text last exchanged with the server, either way, so it is not sent back.
  std::string shared_;
  bool clipboardStale_ = false;

  // The desktop size asked of the server, and a timer that waits for the window to settle.
  base::Timer resizeTimer_;
  bool resizing_ = false;
  uint32_t askedWidth_ = 0, askedHeight_ = 0;
  bool resizable_ = false;
  // The floating size last asked for, while it follows a resizable server's.
  uint32_t floatWidth_ = 0, floatHeight_ = 0;

  // The input task's.
  bool focused_ = false;
  bool captured_ = false;
  bool askCapture_ = false;
  int32_t pointerX_ = 0, pointerY_ = 0;
  uint8_t buttons_ = 0;
  int32_t scrollVertical_ = 0, scrollHorizontal_ = 0;
  Locks locks_;
  // The keysym sent for each held key, so its release names the same one whatever changed since.
  std::array<uint32_t, 256> held_{};
};

} // namespace desktop::vnc
