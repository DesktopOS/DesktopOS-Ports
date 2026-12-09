#include "desktopbar.h"
#include <bar/publisher.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <errno.h>
#include <exception>
#include <future>
#include <mutex>
#include <new>
#include <string>
#include <thread>
#include <window.rpc.h>

using namespace desktop;

namespace {

// The entries chosen that desktopBarNext has not taken.
struct Chosen {
  std::mutex lock;
  std::condition_variable arrived;
  std::deque<std::string> entries;
};

class Actions : public bar::Actions {
public:
  explicit Actions(Chosen &chosen) : chosen_(chosen) {}

  base::Async<bar::Form> activate(std::string entry) override {
    {
      std::lock_guard held(chosen_.lock);
      chosen_.entries.push_back(std::move(entry));
    }
    chosen_.arrived.notify_one();
    co_return bar::Form{};
  }

private:
  Chosen &chosen_;
};

// The item, made by its thread, which runs it for as long as the program does.
struct Bar {
  Bar() : actions(chosen), publisher(executor, actions) {}

  base::Executor executor;
  Chosen chosen;
  Actions actions;
  bar::Publisher publisher;
};

Bar *bar_ = nullptr;

// Hands the compositor a new channel for the desktop to follow the item on, telling `started` how
// that went the first time. Once the desktop lets go of it, it does this again.
base::Task add(Bar &bar, std::promise<int> *started) {
  auto status = SystemCallError::kSuccess;
  auto opened = co_await base::openService(bar.executor, "windows");
  status = opened.status();
  if (opened.ok()) {
    base::rpc::Client transport(bar.executor, opened.handles.service.take(),
                                rpc::Compositor::kInterfaceId);
    rpc::Compositor::Client compositor(transport);
    transport.start();
    auto pair = base::Channel::create();
    auto request = compositor.addBarItemRequest();
    request.handles.item = std::move(pair.second);
    auto answered = co_await request.send();
    status = answered.status();
    transport.stop();
    // Served only once the compositor has it, so that a refusal closing it is not taken for the
    // desktop letting go of it.
    if (answered.ok()) {
      bar.publisher.connect(std::move(pair.first),
                            [&bar] { bar.executor.spawn(add(bar, nullptr)); });
    }
  }
  if (started) {
    started->set_value(static_cast<int>(status));
  } else if (status != SystemCallError::kSuccess) {
    base::logError("Could not put the item on the bar again (%ld).", static_cast<long>(status));
  }
}

bar::Entry entryOf(const DesktopBarEntry &from) {
  bar::Entry entry;
  entry.identifier = from.identifier;
  entry.label = from.label;
  entry.detail = from.detail;
  entry.enabled = from.enabled;
  entry.mark = static_cast<bar::Mark>(from.mark);
  switch (from.kind) {
  case kDesktopBarSeparator:
    entry.kind = bar::Entry::Kind::Separator;
    break;
  case kDesktopBarMenu:
    entry.kind = bar::Entry::Kind::Menu;
    entry.menu = from.value;
    break;
  case kDesktopBarCopy:
    entry.kind = bar::Entry::Kind::Copy;
    entry.value = from.value;
    break;
  case kDesktopBarLink:
    entry.kind = bar::Entry::Kind::Link;
    entry.value = from.value;
    break;
  default:
    break;
  }
  return entry;
}

} // namespace

int desktopBarStart(void) {
  try {
    std::promise<int> started;
    auto answer = started.get_future();
    std::thread([&started] {
      bar_ = new Bar;
      bar_->executor.spawn(add(*bar_, &started));
      bar_->executor.run();
    }).detach();
    return answer.get();
  } catch (const std::bad_alloc &) {
    return ENOMEM;
  } catch (const std::exception &) {
    return EIO;
  }
}

void desktopBarPublish(const DesktopBarState *from) {
  bar::State state;
  state.shown = true;
  state.name = from->name;
  state.tooltip = from->tooltip;
  state.icon.name = from->icon;
  state.popup = bar::Popup::Menus;
  for (size_t index = 0; index < from->count; ++index) {
    const auto &menu = from->menus[index];
    bar::Menu into{menu.identifier, {}, menu.width, menu.rows};
    for (size_t entry = 0; entry < menu.count; ++entry) {
      into.entries.push_back(entryOf(menu.entries[entry]));
    }
    state.menus.push_back(std::move(into));
  }
  auto *bar = bar_;
  bar->executor.post(
      [bar, state = std::move(state)]() mutable { bar->publisher.publish(std::move(state)); });
}

long desktopBarNext(char *entry, size_t size) {
  auto &chosen = bar_->chosen;
  std::unique_lock held(chosen.lock);
  chosen.arrived.wait(held, [&] { return !chosen.entries.empty(); });
  auto next = std::move(chosen.entries.front());
  chosen.entries.pop_front();
  if (next.size() >= size) {
    return -1;
  }
  std::memcpy(entry, next.c_str(), next.size() + 1);
  return static_cast<long>(next.size());
}
