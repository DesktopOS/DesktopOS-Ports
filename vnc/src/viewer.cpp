#include "viewer.h"
#include "keys.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <drawing/raster.h>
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

// A screen rectangle in surface pixels, a pixel larger on every side for what filtering reaches.
static window::Rectangle toSurface(const window::Rectangle &r, const Placement &p) {
  const double sx = double(p.width) / p.screenWidth, sy = double(p.height) / p.screenHeight;
  const auto x0 = std::clamp<int64_t>(int64_t(std::floor(r.x * sx)) - 1, 0, p.width);
  const auto y0 = std::clamp<int64_t>(int64_t(std::floor(r.y * sy)) - 1, 0, p.height);
  const auto x1 = std::clamp<int64_t>(int64_t(std::ceil((r.x + r.width) * sx)) + 1, x0, p.width);
  const auto y1 = std::clamp<int64_t>(int64_t(std::ceil((r.y + r.height) * sy)) + 1, y0, p.height);
  return {uint32_t(x0 + p.x), uint32_t(y0 + p.y), uint32_t(x1 - x0), uint32_t(y1 - y0)};
}

static window::Rectangle bounds(const std::vector<window::Rectangle> &rectangles) {
  uint32_t x0 = UINT32_MAX, y0 = UINT32_MAX, x1 = 0, y1 = 0;
  for (const auto &r : rectangles) {
    x0 = std::min(x0, r.x);
    y0 = std::min(y0, r.y);
    x1 = std::max(x1, r.x + r.width);
    y1 = std::max(y1, r.y + r.height);
  }
  return {x0, y0, x1 - x0, y1 - y0};
}

Viewer::Viewer(base::Executor &executor, Connection &connection)
    : executor_(executor), connection_(connection) {}

int Viewer::run() {
  executor_.spawn(open());
  executor_.run();
  // What stopping the window cancelled runs now, while everything it refers to exists.
  window_.stop();
  executor_.drain();
  window_.close();
  return status_;
}

void Viewer::quit(int status) {
  if (quitting_) {
    return;
  }
  quitting_ = true;
  status_ = status;
  window_.stop();
  executor_.stop();
}

void Viewer::fail(const char *message) {
  std::fprintf(stderr, "VNC: %s\n", message);
  quit(1);
}

base::Task Viewer::open() {
  std::string title = connection_.name();
  if (title.empty()) {
    title = "VNC";
  }
  title.resize(std::min<size_t>(title.size(), 256));
  if (!co_await window_.open(title.c_str())) {
    fail("could not open a window.");
    co_return;
  }
  // The remote screen's size, one window pixel to one remote pixel, for when the window floats.
  uint32_t width, height;
  {
    auto &screen = connection_.screen();
    std::lock_guard lock(screen.mutex);
    width = screen.width;
    height = screen.height;
  }
  const auto scale =
      window_.configuration().scale ? window_.configuration().scale : window::kUnitScale;
  (void)co_await window_.setSize(window::logicalFor(width, scale),
                                 window::logicalFor(height, scale));
  if (!quitting_) {
    executor_.spawn(input());
    executor_.spawn(configure());
    executor_.spawn(present());
  }
}

base::Task Viewer::configure() {
  while (!quitting_) {
    if (!co_await window_.reconfigured()) {
      if (!quitting_) {
        fail("the window's configuration was lost.");
      }
      co_return;
    }
    // Wakes the present task to draw at the new size. A flag of its own, which the present task
    // takes when it wakes, so a change during a commit is not lost when that commit completes.
    reconfigured_ = true;
    connection_.changes().signal(0, kScreenChanged);
  }
}

base::Task Viewer::present() {
  base::Watch watch(executor_, connection_.changes().handle(), kScreenChanged);
  bool again = true;
  while (!quitting_) {
    if (!again) {
      const auto status = co_await watch;
      if (quitting_) {
        break;
      }
      if (status != SystemCallError::kSuccess) {
        fail("waiting for the connection failed.");
        break;
      }
    }
    again = false;
    // Cleared before taking the screen, so a change after this is reported again.
    connection_.changes().signal(kScreenChanged, 0);
    bool ended = false, failed = false;
    {
      auto &screen = connection_.screen();
      std::lock_guard lock(screen.mutex);
      pending_.insert(pending_.end(), screen.damage.begin(), screen.damage.end());
      screen.damage.clear();
      if (screen.resized) {
        screen.resized = false;
        redrawAll_ = true;
      }
      ended = screen.ended;
      failed = screen.failed;
    }
    if (reconfigured_) {
      reconfigured_ = false;
      redrawAll_ = true;
    }
    if (ended) {
      if (failed) {
        std::fprintf(stderr, "VNC: the connection to the server ended.\n");
      }
      quit(failed ? 1 : 0);
      break;
    }
    if (pending_.empty() && !redrawAll_) {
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
    if (!draw(frame, committed)) {
      fail("could not create drawing resources.");
      break;
    }
    const auto outcome =
        co_await window_.commit(std::move(frame), committed.data(), committed.size());
    if (quitting_) {
      break;
    }
    if (outcome == window::CommitResult::kReconfigured) {
      redrawAll_ = true;
      again = true;
      continue;
    }
    if (outcome != window::CommitResult::kPresented) {
      fail("could not present a frame.");
      break;
    }
    pending_.clear();
    redrawAll_ = false;
    history_.push_back(std::move(committed));
    if (history_.size() > kHistory) {
      history_.pop_front();
    }
  }
}

bool Viewer::draw(window::Frame &frame, std::vector<window::Rectangle> &committed) {
  const auto surface = frame.surface();
  auto &screen = connection_.screen();
  // Held while drawing, so the network thread's next copy waits rather than tearing this one.
  std::lock_guard lock(screen.mutex);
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
  const bool exact = placement.width == screen.width && placement.height == screen.height;
  const SkSamplingOptions sampling(exact ? SkFilterMode::kNearest : SkFilterMode::kLinear);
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
    for (const auto &event : events) {
      handle(event, messages);
      if (quitting_) {
        co_return;
      }
    }
    connection_.send(messages.data(), messages.size());
  }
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
  out.push_back({.x = uint16_t(rx), .y = uint16_t(ry), .buttons = buttons_});
}

void Viewer::releaseAll(std::vector<Message> &out) {
  for (auto &keysym : held_) {
    if (keysym) {
      out.push_back({.key = true, .down = false, .keysym = keysym});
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
  case window::Input::kClose:
    quit(0);
    break;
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
    buttons_ = event.buttonAction == static_cast<uint8_t>(ButtonAction::PRESS) ? buttons_ | bit
                                                                               : buttons_ & ~bit;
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
        out.push_back({.key = true, .down = false, .keysym = held});
        held = 0;
      }
      break;
    }
    // A repeat sends the held keysym down again, which is how X repeats.
    if (!held) {
      if (isCapsLock(event.key) && event.keyAction == static_cast<uint8_t>(KeyAction::PRESS)) {
        capsLock_ = !capsLock_;
      }
      bool shifted = false;
      for (size_t key = 0; key < held_.size(); key++) {
        shifted = shifted || (held_[key] && isShift(uint16_t(key)));
      }
      held = keysym(event.key, shifted, capsLock_);
    }
    if (held) {
      out.push_back({.key = true, .down = true, .keysym = held});
    }
    break;
  }
  case window::Input::kFocused:
  case window::Input::kUnfocused:
  case window::Input::kReset:
    releaseAll(out);
    break;
  default:
    break;
  }
}

} // namespace desktop::vnc
