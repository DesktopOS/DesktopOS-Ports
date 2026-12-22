#include "desktopfiles.h"
#include <base/executor.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <cstring>
#include <errno.h>
#include <exception>
#include <new>
#include <open.rpc.h>
#include <string>
#include <window.rpc.h>

using namespace desktop;

namespace {

struct Choice {
  std::string path;
  int error = EIO;
};

// A floating window of the program's for the Open service to draw the dialog in, since the program
// has none for the dialog to be over. Closing its channel closes it.
base::Async<base::Channel> makeWindow(base::Executor &executor, const char *title, int &error) {
  auto opened = co_await base::openService(executor, "windows");
  if (!opened.ok()) {
    error = static_cast<int>(opened.status());
    co_return base::Channel();
  }
  base::rpc::Client transport(executor, opened.handles.service.take(),
                              rpc::Compositor::kInterfaceId);
  rpc::Compositor::Client compositor(transport);
  transport.start();
  auto request = compositor.createWindowRequest();
  request.setTitle(title);
  request.setPresentation(::Presentation::FLOATING);
  auto made = co_await request.send();
  transport.stop();
  error = static_cast<int>(made.status());
  co_return made.ok() ? made.handles.window.take() : base::Channel();
}

base::Task choose(base::Executor &executor, const char *title, Choice &choice) {
  auto window = co_await makeWindow(executor, title, choice.error);
  if (window.valid()) {
    auto opened = co_await base::openService(executor, "open");
    choice.error = static_cast<int>(opened.status());
    if (opened.ok()) {
      base::rpc::Client transport(executor, opened.handles.service.take(),
                                  rpc::Open::kInterfaceId);
      rpc::Open::Client broker(transport);
      transport.start();
      auto request = broker.chooseRequest();
      request.handles.dialog = std::move(window);
      request.setMode(::DialogMode::OPEN);
      request.setTitle(title);
      auto answered = co_await request.send();
      transport.stop();
      choice.error = static_cast<int>(answered.status());
      if (answered.ok()) {
        choice.path = answered.results().getPath().cStr();
      }
    }
  }
  executor.stop();
}

} // namespace

int desktopFilesChoose(const char *title, char *path, size_t size) {
  try {
    base::Executor executor;
    if (!executor.valid()) {
      return ENOMEM;
    }
    Choice choice;
    executor.spawn(choose(executor, title, choice));
    executor.run();
    if (choice.error) {
      return choice.error;
    }
    if (choice.path.size() >= size) {
      return ENAMETOOLONG;
    }
    std::memcpy(path, choice.path.c_str(), choice.path.size() + 1);
    return 0;
  } catch (const std::bad_alloc &) {
    return ENOMEM;
  } catch (const std::exception &) {
    return EIO;
  }
}
