#include "viewer.h"
#include "text.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <drawing/raster.h>
#include <drawing/skia.h>
#include <include/core/SkCanvas.h>
#include <include/core/SkSamplingOptions.h>
#include <keyboard.capnp.h>
#include <pointer.capnp.h>
#include <string>

namespace desktop::vnc {

// Commits remembered for frames whose contents are older than the latest; a window rarely has more
// buffers than this, and an older frame is redrawn whole.
static constexpr size_t kHistory = 4;
// Rectangles to clip drawing to before drawing their bounding box instead.
static constexpr size_t kMaximumPaint = 32;
// Wheel clicks sent for one scroll event at most, so a touchpad flick cannot flood the server.
static constexpr int kMaximumClicks = 10;
// How long the window's size must hold before the server is asked to match it, so dragging a
// divider asks once rather than for every step.
static constexpr std::chrono::milliseconds kResizeDelay{400};
// The largest desktop a SetDesktopSize can ask for.
static constexpr uint32_t kMaximumDesktop = 16384;

// RFB's pointer button mask: buttons 1 to 3, then the wheel as buttons 4 to 7.
static constexpr uint8_t kLeft = 1 << 0, kMiddle = 1 << 1, kRight = 1 << 2;
static constexpr uint8_t kWheelUp = 1 << 3, kWheelDown = 1 << 4, kWheelLeft = 1 << 5,
                         kWheelRight = 1 << 6;

static Placement place(uint32_t surfaceWidth, uint32_t surfaceHeight, uint32_t screenWidth,
                       uint32_t screenHeight) {
  Placement placement{surfaceWidth, surfaceHeight, 0, 0, 0, 0, screenWidth, screenHeight};
  if (!surfaceWidth || !surfaceHeight || !screenWidth || !screenHeight) {
    return placement;
  }
  const double scale =
      std::min(double(surfaceWidth) / screenWidth, double(surfaceHeight) / screenHeight);
  placement.width =
      std::clamp<uint32_t>(uint32_t(std::lround(screenWidth * scale)), 1, surfaceWidth);
  placement.height =
      std::clamp<uint32_t>(uint32_t(std::lround(screenHeight * scale)), 1, surfaceHeight);
  placement.x = (surfaceWidth - placement.width) / 2;
  placement.y = (surfaceHeight - placement.height) / 2;
  return placement;
}

// Whether the screen is drawn a whole number of window pixels to a remote pixel, which the nearest
// pixel draws exactly.
static bool whole(const Placement &p) {
  return p.screenWidth && p.screenHeight && p.width % p.screenWidth == 0 &&
         p.height % p.screenHeight == 0 && p.width / p.screenWidth == p.height / p.screenHeight;
}

// A screen rectangle in surface pixels, a pixel larger on every side for what filtering reaches.
static window::Rectangle toSurface(const window::Rectangle &r, const Placement &p) {
  const double sx = double(p.width) / p.screenWidth, sy = double(p.height) / p.screenHeight;
  const auto x0 = std::clamp<int64_t>(int64_t(std::floor(r.x * sx)) - 1, 0, p.width);
  const auto y0 = std::clamp<int64_t>(int64_t(std::floor(r.y * sy)) - 1, 0, p.height);
  const auto x1 = std::clamp<int64_t>(int64_t(std::ceil((r.x + r.width) * sx)) + 1, x0, p.width);
  const auto y1 = std::clamp<int64_t>(int64_t(std::ceil((r.y + r.height) * sy)) + 1, y0, p.height);
  return {int32_t(x0 + p.x), int32_t(y0 + p.y), uint32_t(x1 - x0), uint32_t(y1 - y0)};
}

static window::Rectangle bounds(const std::vector<window::Rectangle> &rectangles) {
  window::Rectangle all;
  for (const auto &r : rectangles) {
    all = all.join(r);
  }
  return all;
}

Viewer::Viewer(base::Executor &executor, std::vector<std::string> options, std::string host)
    : executor_(executor), options_(std::move(options)), fixed_(!host.empty()) {
  // Started without a host, as the panel's launcher starts it, there may be no terminal to read a
  // log, and writing one would open the shared fallback terminal; the form shows what went wrong.
  Connection::log(fixed_);
  form_.server.set(std::move(host));
  form_.connect = [this] {
    if (!form_.server.get().empty()) {
      connect(form_.server.get());
    }
  };
  form_.answer = [this] {
    if (connection_) {
      connection_->answer(true, form_.user.get(), form_.password.get());
    }
    form_.clearSecrets();
    showForm(Form::Mode::kConnecting);
  };
  form_.cancel = [this] {
    cancelled_ = true;
    if (connection_) {
      connection_->answer(false, {}, {});
    }
    form_.clearSecrets();
    showForm(Form::Mode::kConnecting);
  };
}

int Viewer::run() {
  executor_.spawn(open());
  executor_.run();
  // What stopping the window cancelled runs now, while everything it refers to exists.
  window_.stop();
  executor_.drain();
  window_.close();
  if (connection_) {
    connection_->stop();
    detached_ = connection_->detached();
  }
  return status_;
}

void Viewer::quit(int status) {
  if (quitting_) {
    return;
  }
  quitting_ = true;
  status_ = status;
  form_.lifetime.cancel();
  window_.stop();
  if (resizeTimer_.valid()) {
    resizeTimer_.close();
  }
  if (presenter_) {
    executor_.ready(std::exchange(presenter_, {}));
  }
  executor_.stop();
}

void Viewer::fail(const char *message) {
  std::fprintf(stderr, "VNC: %s\n", message);
  quit(1);
}

void Viewer::invalidate() {
  dirty_ = true;
  if (presenter_) {
    executor_.ready(std::exchange(presenter_, {}));
  }
}

base::Task Viewer::open() {
  if (!co_await window_.open("VNC")) {
    fail("could not open a window.");
    co_return;
  }
  if (!fonts_.open(appearance_.current())) {
    fail("could not open the interface font.");
    co_return;
  }
  appearance_.follow(executor_, [this] {
    fonts_.restyle(appearance_.current());
    invalidate();
  });
  try {
    resizeTimer_ = base::Timer::create();
  } catch (const std::exception &) {
    fail("could not make a timer.");
    co_return;
  }
  // Buttons are as wide as their labels, measured with the faces the form draws with.
  tree_.measure([this](std::string_view text) {
    auto *faces = fonts_.current();
    return faces ? faces->measure(text) : float(text.size()) * 8;
  });
  executor_.spawn(input());
  executor_.spawn(configure());
  executor_.spawn(present());
  if (fixed_) {
    connect(form_.server.get());
  } else {
    showForm(Form::Mode::kServer);
    executor_.spawn(resizeWindow(uint32_t(Form::kWidth), uint32_t(form_.height()), "VNC"));
  }
}

void Viewer::connect(std::string host) {
  form_.host = host;
  form_.status.clear();
  cancelled_ = false;
  auto arguments = options_;
  arguments.push_back(std::move(host));
  auto connection = std::make_shared<Connection>(std::move(arguments));
  if (!connection->start()) {
    ended(true, "Could not start the connection.");
    return;
  }
  connection_ = connection;
  showForm(Form::Mode::kConnecting);
  executor_.spawn(watch(std::move(connection)));
}

void Viewer::showForm(Form::Mode mode) {
  const bool changed = remote_ || form_.mode != mode;
  remote_ = false;
  form_.mode = mode;
  if (!tree_.update(form_.view())) {
    fail("the form's declaration is invalid.");
    return;
  }
  // The first field takes the keys at once, so typing needs no click first.
  if (changed && mode != Form::Mode::kConnecting) {
    tree_.key(ui::Key::Tab);
  }
  redrawAll_ = true;
  invalidate();
}

base::Task Viewer::resizeWindow(uint32_t width, uint32_t height, std::string title) {
  title.resize(std::min<size_t>(title.size(), 256));
  (void)co_await window_.setTitle(title);
  if (quitting_) {
    co_return;
  }
  (void)co_await window_.setSize(width, height);
}

base::Task Viewer::watch(std::shared_ptr<Connection> connection) {
  base::Watch watch(executor_, connection->changes().handle(), kChanged);
  while (!quitting_ && connection_ == connection) {
    // Cleared before looking, so a change after this is reported again.
    connection->changes().signal(kChanged, 0);
    observe();
    if (quitting_ || connection_ != connection) {
      break;
    }
    const auto status = co_await watch;
    if (quitting_) {
      break;
    }
    if (status != SystemCallError::kSuccess) {
      fail("waiting for the connection failed.");
      break;
    }
  }
}

// Takes what the connection's thread changed and acts on it.
void Viewer::observe() {
  auto &shared = connection_->shared();
  Phase phase;
  bool failed, resizable;
  std::string error, name, clipboard;
  bool clipboardChanged = false;
  Prompt::Kind prompt;
  uint32_t width, height;
  {
    std::lock_guard lock(shared.mutex);
    phase = shared.phase;
    failed = shared.failed;
    error = shared.error;
    name = shared.name;
    resizable = shared.resizable;
    prompt = shared.prompt.answered ? Prompt::Kind::kNone : shared.prompt.kind;
    width = shared.screen.width;
    height = shared.screen.height;
    pending_.insert(pending_.end(), shared.screen.damage.begin(), shared.screen.damage.end());
    shared.screen.damage.clear();
    if (std::exchange(shared.screen.resized, false)) {
      redrawAll_ = true;
    }
    if (shared.clipboard) {
      clipboard = std::move(*shared.clipboard);
      clipboardChanged = true;
      shared.clipboard.reset();
    }
    if (shared.cursor) {
      cursor_ = std::move(*shared.cursor);
      cursorSent_ = false;
      shared.cursor.reset();
    }
  }

  if (phase == Phase::kEnded) {
    connection_->stop();
    connection_.reset();
    ended(failed, error);
    return;
  }
  if (phase == Phase::kConnecting) {
    if (prompt == Prompt::Kind::kPassword && form_.mode != Form::Mode::kPassword) {
      showForm(Form::Mode::kPassword);
    } else if (prompt == Prompt::Kind::kCredential && form_.mode != Form::Mode::kCredential) {
      showForm(Form::Mode::kCredential);
    }
    return;
  }

  if (!remote_) {
    remote_ = true;
    redrawAll_ = true;
    history_.clear();
    formCursor_ = {};
    // The remote screen's size, one window pixel to one remote pixel, for when the window floats.
    const auto scale =
        window_.configuration().scale ? window_.configuration().scale : window::kUnitScale;
    executor_.spawn(resizeWindow(window::logicalFor(width, scale),
                                 window::logicalFor(height, scale), name.empty() ? "VNC" : name));
    // The window may have had focus since before the screen appeared, with no event to say so.
    executor_.spawn(arrive());
  }
  if (clipboardChanged) {
    executor_.spawn(takeClipboard(std::move(clipboard)));
  }
  if (resizable && !resizable_) {
    resizable_ = true;
    wantDesktop();
  }
  // A server that takes the window's size in logical units floats at its size in them, so floating
  // the window does not ask it to change.
  if (resizable_ && (width != floatWidth_ || height != floatHeight_)) {
    floatWidth_ = width;
    floatHeight_ = height;
    executor_.spawn(resizeWindow(width, height, name.empty() ? "VNC" : name));
  }
  invalidate();
}

void Viewer::ended(bool failed, std::string error) {
  if (fixed_) {
    if (failed) {
      std::fprintf(stderr, "VNC: %s\n", cancelled_ ? "cancelled." : error.c_str());
    }
    quit(failed ? 1 : 0);
    return;
  }
  const bool wasRemote = remote_;
  cursor_.reset();
  resizable_ = false;
  askedWidth_ = askedHeight_ = 0;
  floatWidth_ = floatHeight_ = 0;
  form_.status = cancelled_ ? "Cancelled." : error;
  showForm(Form::Mode::kServer);
  if (wasRemote) {
    executor_.spawn(leaveRemote());
  }
}

base::Task Viewer::leaveRemote() {
  (void)co_await window_.setKeyboardCapture(false);
  if (quitting_) {
    co_return;
  }
  (void)co_await window_.setCursor("");
  if (quitting_) {
    co_return;
  }
  (void)co_await window_.setTitle("VNC");
  if (quitting_) {
    co_return;
  }
  (void)co_await window_.setSize(uint32_t(Form::kWidth), uint32_t(form_.height()));
}

base::Task Viewer::arrive() {
  if (focused_ && !captured_) {
    (void)co_await window_.setKeyboardCapture(true);
  }
  if (focused_ && !quitting_) {
    (void)co_await shareClipboard();
  }
}

base::Task Viewer::takeClipboard(std::string latin1) {
  auto text = utf8FromLatin1(latin1);
  text.resize(truncateUtf8(text, window::kMaximumClipboardBytes).size());
  shared_ = text;
  (void)co_await window_.writeClipboard(text);
}

base::Task Viewer::writeClipboard(std::string text) {
  (void)co_await window_.writeClipboard(text);
}

base::Async<bool> Viewer::shareClipboard() {
  std::string text;
  if (!co_await window_.readClipboard(text)) {
    co_return false;
  }
  if (text.empty() || text == shared_ || !connection_ || !remote_) {
    co_return true;
  }
  shared_ = text;
  std::vector<Message> messages(1);
  messages[0].kind = Message::Kind::kText;
  messages[0].text = std::move(text);
  connection_->send(std::move(messages));
  co_return true;
}

void Viewer::wantDesktop() {
  if (!remote_ || !resizable_ || quitting_) {
    return;
  }
  resizeTimer_.setAfter(kResizeDelay);
  if (!resizing_) {
    executor_.spawn(resizeDesktop());
  }
}

// Asks the server for a desktop the window's size in logical units once the size has held for
// kResizeDelay, so each remote pixel is a logical unit, as large as the interface around it.
base::Task Viewer::resizeDesktop() {
  resizing_ = true;
  const auto status = co_await base::Awaitable(executor_, resizeTimer_.handle());
  resizing_ = false;
  if (quitting_ || status != SystemCallError::kSuccess || !remote_ || !resizable_ ||
      !connection_) {
    co_return;
  }
  const auto width = std::min(window_.configuration().width, kMaximumDesktop);
  const auto height = std::min(window_.configuration().height, kMaximumDesktop);
  if (!width || !height || (width == askedWidth_ && height == askedHeight_) ||
      (width == placement_.screenWidth && height == placement_.screenHeight)) {
    co_return;
  }
  askedWidth_ = width;
  askedHeight_ = height;
  std::vector<Message> messages(1);
  messages[0].kind = Message::Kind::kResize;
  messages[0].x = uint16_t(width);
  messages[0].y = uint16_t(height);
  connection_->send(std::move(messages));
}

base::Task Viewer::configure() {
  while (!quitting_) {
    if (!co_await window_.reconfigured()) {
      if (!quitting_) {
        fail("the window's configuration was lost.");
      }
      co_return;
    }
    tree_.cancel();
    redrawAll_ = true;
    invalidate();
    wantDesktop();
  }
}

base::Task Viewer::present() {
  while (!quitting_) {
    co_await Changed{*this};
    if (quitting_) {
      break;
    }
    dirty_ = false;
    if (remote_ && pending_.empty() && !redrawAll_) {
      if (cursor_ && (!cursorSent_ || cursorPlacement_ != placement_)) {
        co_await sendCursor();
      }
      continue;
    }

    auto frame = co_await window_.acquire();
    if (quitting_) {
      break;
    }
    if (!frame.valid()) {
      fail("could not acquire a frame.");
      break;
    }
    std::vector<window::Rectangle> committed;
    const bool drawn = remote_ ? drawScreen(frame, committed) : drawForm(frame, committed);
    if (!drawn) {
      fail("could not draw.");
      break;
    }
    const auto outcome =
        co_await window_.commit(std::move(frame), committed.data(), committed.size());
    if (quitting_) {
      break;
    }
    if (outcome == window::CommitResult::kReconfigured) {
      redrawAll_ = true;
      dirty_ = true;
      continue;
    }
    if (outcome != window::CommitResult::kPresented) {
      fail("could not present a frame.");
      break;
    }
    if (remote_) {
      pending_.clear();
    }
    redrawAll_ = false;
    history_.push_back(std::move(committed));
    if (history_.size() > kHistory) {
      history_.pop_front();
    }
    if (remote_ && cursor_ && (!cursorSent_ || cursorPlacement_ != placement_)) {
      co_await sendCursor();
    }
  }
}

bool Viewer::drawForm(window::Frame &frame, std::vector<window::Rectangle> &committed) {
  const auto configuration = frame.configuration();
  const auto surface = frame.surface();
  auto *faces = fonts_.at(configuration.scale);
  if (!faces) {
    return false;
  }
  // Whole logical units, so pointer positions move onto the form exactly.
  const float height = form_.height();
  formX_ = std::floor(std::max(0.0f, (float(configuration.width) - Form::kWidth) / 2));
  formY_ = std::floor(std::max(0.0f, (float(configuration.height) - height) / 2));
  tree_.layout(Form::kWidth, height, Form::kPadding);

  const drawing::Raster target{surface.pixels, surface.width, surface.height, surface.stride};
  auto raster = drawing::wrapRaster(target);
  if (!raster) {
    return false;
  }
  auto *canvas = raster->getCanvas();
  const auto &colors = appearance_.current().colors;
  canvas->clear(drawing::opaque(colors.face));
  const float unit = float(configuration.scale) / window::kUnitScale;
  canvas->translate(std::round(formX_ * unit), std::round(formY_ * unit));
  committed.assign(1, {0, 0, surface.width, surface.height});
  return ui::paint(*canvas, tree_, *faces, pictures_, colors);
}

bool Viewer::drawScreen(window::Frame &frame, std::vector<window::Rectangle> &committed) {
  const auto surface = frame.surface();
  auto &screen = connection_->shared().screen;
  // Held while drawing, so the network thread's next copy waits rather than tearing this one.
  std::lock_guard lock(connection_->shared().mutex);
  const auto placement = place(surface.width, surface.height, screen.width, screen.height);
  const auto age = frame.age();
  const bool full = redrawAll_ || placement != placement_ || age == 0 || age - 1 > history_.size();
  placement_ = placement;

  std::vector<window::Rectangle> paint;
  if (full) {
    committed.assign(1, {0, 0, surface.width, surface.height});
  } else {
    for (const auto &r : pending_) {
      const auto mapped = toSurface(r, placement);
      if (mapped.width && mapped.height) {
        committed.push_back(mapped);
      }
    }
    if (committed.size() > kMaximumPaint) {
      committed.assign(1, bounds(committed));
    }
    // This frame also lacks what the commits since its contents damaged.
    paint = committed;
    for (size_t i = history_.size() - (age - 1); i < history_.size(); i++) {
      paint.insert(paint.end(), history_[i].begin(), history_[i].end());
    }
    if (paint.size() > kMaximumPaint) {
      paint.assign(1, bounds(paint));
    }
  }

  const drawing::Raster target{surface.pixels, surface.width, surface.height, surface.stride};
  auto raster = drawing::wrapRaster(target);
  if (!raster) {
    return false;
  }
  auto *canvas = raster->getCanvas();
  if (full) {
    canvas->clear(SK_ColorBLACK);
  }
  if (!placement.width || screen.pixels.empty()) {
    return true;
  }
  const drawing::Raster source{screen.pixels.data(), screen.width, screen.height, screen.width * 4};
  auto image = drawing::borrowRaster(source);
  if (!image) {
    return false;
  }
  const SkSamplingOptions sampling(whole(placement) ? SkFilterMode::kNearest
                                                    : SkFilterMode::kLinear);
  const auto destination =
      SkRect::MakeXYWH(placement.x, placement.y, placement.width, placement.height);
  if (full) {
    canvas->drawImageRect(image, destination, sampling);
  } else {
    for (const auto &r : paint) {
      canvas->save();
      canvas->clipRect(SkRect::MakeXYWH(r.x, r.y, r.width, r.height));
      canvas->drawImageRect(image, destination, sampling);
      canvas->restore();
    }
  }
  // The image and surface borrow memory that this frame's lease and the lock cover; both end here.
  return true;
}

// Shows the server's cursor over the window, scaled as the screen is: its pixels are remote
// pixels, of which the window shows screenWidth over placement.width to a window pixel.
base::Async<bool> Viewer::sendCursor() {
  cursorSent_ = true;
  cursorPlacement_ = placement_;
  const auto &cursor = *cursor_;
  const auto &p = placement_;
  if (!p.width || !p.screenWidth) {
    co_return false;
  }
  if (!cursor.width || !cursor.height) {
    co_return co_await window_.setCursorImage({}, 0, 0, 0, 0, window::kUnitScale);
  }
  if (cursor.width > window::kMaximumCursorSide || cursor.height > window::kMaximumCursorSide ||
      cursor.pixels.size() * 4 > window::kMaximumCursorBytes) {
    // Too large to send; the arrow is better than nothing.
    co_return co_await window_.setCursor("");
  }
  const auto scale = window_.configuration().scale ? window_.configuration().scale
                                                   : window::kUnitScale;
  const auto pictureScale = std::max<uint64_t>(
      1, (uint64_t(scale) * p.screenWidth + p.width / 2) / p.width);
  co_return co_await window_.setCursorImage(cursor.pixels, cursor.width, cursor.height,
                                            cursor.hotspotX, cursor.hotspotY,
                                            uint32_t(std::min<uint64_t>(pictureScale, UINT32_MAX)));
}

base::Task Viewer::input() {
  std::vector<window::Event> events;
  std::vector<Message> messages;
  while (!quitting_) {
    if (!co_await window_.input(events)) {
      if (!quitting_) {
        fail("the window's input was lost.");
      }
      co_return;
    }
    messages.clear();
    bool formChanged = false;
    for (const auto &event : events) {
      switch (event.kind) {
      case window::Input::kFocused:
        focused_ = true;
        break;
      case window::Input::kUnfocused:
        focused_ = false;
        break;
      case window::Input::kKeyboardCaptureChanged:
        captured_ = event.captured;
        break;
      case window::Input::kClose:
        quit(0);
        co_return;
      default:
        break;
      }
      if (remote_) {
        handle(event, messages);
      } else {
        formChanged = handleForm(event) || formChanged;
        // The tree takes keys only once the window has focus, which may come after the form.
        if (event.kind == window::Input::kFocused && tree_.focus().empty() &&
            form_.mode != Form::Mode::kConnecting) {
          formChanged = tree_.key(ui::Key::Tab) || formChanged;
        }
        if (formInput_.clipboardPending()) {
          formChanged = co_await formInput_.clipboard(tree_, window_) || formChanged;
        }
      }
      if (quitting_) {
        co_return;
      }
    }
    if (remote_ && connection_) {
      connection_->send(std::move(messages));
    }
    if (!remote_) {
      if (formChanged) {
        if (!tree_.update(form_.view())) {
          fail("the form's declaration is invalid.");
          co_return;
        }
        invalidate();
      }
      if (const auto wanted = tree_.cursor(); wanted != formCursor_) {
        formCursor_ = wanted;
        (void)co_await window_.setCursor(wanted);
      }
    }
    if (remote_ && askCapture_ && focused_ && !captured_ && !quitting_) {
      askCapture_ = false;
      (void)co_await window_.setKeyboardCapture(true);
    }
    if (remote_ && clipboardStale_ && focused_ && !quitting_) {
      clipboardStale_ = false;
      (void)co_await shareClipboard();
    }
  }
}

bool Viewer::handleForm(const window::Event &event) {
  auto moved = event;
  switch (event.kind) {
  case window::Input::kMotion:
  case window::Input::kButton:
  case window::Input::kScroll:
  case window::Input::kEnter:
    moved.x -= int32_t(formX_);
    moved.y -= int32_t(formY_);
    break;
  default:
    break;
  }
  return formInput_.accept(tree_, moved);
}

void Viewer::pointer(int32_t x, int32_t y, std::vector<Message> &out) {
  pointerX_ = x;
  pointerY_ = y;
  const auto &p = placement_;
  if (!p.width || !p.height) {
    return;
  }
  // Logical units to surface pixels, then to the remote screen, clamped to its edge from the bars.
  const auto scale =
      window_.configuration().scale ? window_.configuration().scale : window::kUnitScale;
  const auto px = int64_t(x) * scale / window::kUnitScale - p.x;
  const auto py = int64_t(y) * scale / window::kUnitScale - p.y;
  const auto rx = std::clamp<int64_t>(px * p.screenWidth / p.width, 0, p.screenWidth - 1);
  const auto ry = std::clamp<int64_t>(py * p.screenHeight / p.height, 0, p.screenHeight - 1);
  Message message;
  message.x = uint16_t(rx);
  message.y = uint16_t(ry);
  message.buttons = buttons_;
  out.push_back(std::move(message));
}

static Message key(uint32_t keysym, bool down) {
  Message message;
  message.kind = Message::Kind::kKey;
  message.keysym = keysym;
  message.down = down;
  return message;
}

void Viewer::releaseAll(std::vector<Message> &out) {
  for (auto &keysym : held_) {
    if (keysym) {
      out.push_back(key(keysym, false));
      keysym = 0;
    }
  }
  scrollVertical_ = scrollHorizontal_ = 0;
  if (buttons_) {
    buttons_ = 0;
    pointer(pointerX_, pointerY_, out);
  }
}

void Viewer::handle(const window::Event &event, std::vector<Message> &out) {
  switch (event.kind) {
  case window::Input::kMotion:
  case window::Input::kEnter:
    pointer(event.x, event.y, out);
    break;
  case window::Input::kButton: {
    uint8_t bit = 0;
    switch (static_cast<Button>(event.button)) {
    case Button::LEFT:
      bit = kLeft;
      break;
    case Button::MIDDLE:
      bit = kMiddle;
      break;
    case Button::RIGHT:
      bit = kRight;
      break;
    default:
      return;
    }
    const bool press = event.buttonAction == static_cast<uint8_t>(ButtonAction::PRESS);
    buttons_ = press ? buttons_ | bit : buttons_ & ~bit;
    // A click in the screen takes the keyboard back after Super+Escape gave it up.
    if (press && bit == kLeft && !captured_) {
      askCapture_ = true;
    }
    pointer(event.x, event.y, out);
    break;
  }
  case window::Input::kScroll: {
    pointer(event.x, event.y, out);
    // Whole notches become wheel clicks: a press and release of the wheel's button.
    auto clicks = [&](int32_t &accumulated, int32_t amount, uint8_t positive, uint8_t negative) {
      accumulated += amount;
      int sent = 0;
      while ((accumulated >= 120 || accumulated <= -120) && sent++ < kMaximumClicks) {
        const auto bit = accumulated > 0 ? positive : negative;
        accumulated += accumulated > 0 ? -120 : 120;
        const auto before = buttons_;
        buttons_ |= bit;
        pointer(pointerX_, pointerY_, out);
        buttons_ = before;
        pointer(pointerX_, pointerY_, out);
      }
      accumulated %= 120;
    };
    // Positive is away from the user, scrolling up, and to the right.
    clicks(scrollVertical_, event.scrollVertical, kWheelUp, kWheelDown);
    clicks(scrollHorizontal_, event.scrollHorizontal, kWheelRight, kWheelLeft);
    break;
  }
  case window::Input::kKey: {
    if (event.key >= held_.size()) {
      break;
    }
    auto &held = held_[event.key];
    if (event.keyAction == static_cast<uint8_t>(KeyAction::RELEASE)) {
      if (held) {
        out.push_back(key(held, false));
        held = 0;
      }
      break;
    }
    // A repeat sends the held keysym down again, which is how X repeats.
    if (!held) {
      if (event.keyAction == static_cast<uint8_t>(KeyAction::PRESS)) {
        toggle(event.key, locks_);
      }
      bool shifted = false;
      for (size_t code = 0; code < held_.size(); code++) {
        shifted = shifted || (held_[code] && isShift(uint16_t(code)));
      }
      held = keysym(event.key, shifted, locks_);
    }
    if (held) {
      out.push_back(key(held, true));
    }
    break;
  }
  case window::Input::kFocused:
    releaseAll(out);
    askCapture_ = true;
    break;
  case window::Input::kClipboardChanged:
    // The desktop's clipboard changed while this window had focus, or before it took it: it goes
    // to the server.
    clipboardStale_ = true;
    break;
  case window::Input::kUnfocused:
  case window::Input::kReset:
  case window::Input::kKeyboardCaptureChanged:
    releaseAll(out);
    break;
  case window::Input::kPaste:
    // Super+V, while the keyboard is not captured: the window's clipboard goes to the server, to
    // be pasted there with its own keys.
    clipboardStale_ = true;
    break;
  case window::Input::kCopy:
  case window::Input::kCut:
    // The server's clipboard reached this one when it changed; put it back in case another
    // program has replaced it since.
    if (!shared_.empty()) {
      executor_.spawn(writeClipboard(shared_));
    }
    break;
  default:
    break;
  }
}

} // namespace desktop::vnc
