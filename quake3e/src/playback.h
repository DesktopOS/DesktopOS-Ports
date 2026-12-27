#pragma once
#include <atomic>
#include <base/async.h>
#include <base/channel.h>
#include <base/event.h>
#include <base/executor.h>
#include <base/pageset.h>
#include <base/rpc/client.h>
#include <base/vmar.h>
#include <condition_variable>
#include <map>
#include <mutex>
#include <playback.capnp.h>
#include <playback.rpc.h>
#include <thread>

#include <functional>

namespace desktop::quake {
// One independent stereo S16LE Audio stream. The renderer runs on this stream's
// playback thread and must synchronize state shared with engine hooks.
class Playback {
public:
  using Render = std::function<void(uint8_t *, uint32_t)>;
  // An interactive stream answers what the player does; one that is not plays
  // with less work, further ahead.
  Playback(const char *name, Render render, bool interactive)
      : name_(name), render_(std::move(render)), interactive_(interactive) {}
  ~Playback();
  bool open(uint32_t rate);
  void shutdown();
  bool active() const { return active_; }

private:
  const char *name_;
  Render render_;
  bool interactive_;
  base::Task run(uint32_t rate);
  base::Async<bool> connect(uint32_t rate);
  base::Async<bool> disconnect();
  base::Task produce();
  void cancel();
  void failed(const char *message);
  // RPC and shared-pool state belong exclusively to the playback thread.
  std::unique_ptr<base::Executor> executor_;
  std::thread thread_;
  base::Event stopSender_, stopReceiver_;
  std::mutex startupMutex_;
  std::condition_variable startupChanged_;
  bool started_ = false, opened_ = false;
  std::unique_ptr<base::rpc::Client> transport_;
  std::unique_ptr<rpc::Audio::Client> audio_;
  base::Pageset pages_;
  base::Vmar mapping_;
  uint8_t *pool_ = nullptr;
  uint64_t poolSize_ = 0;
  uint32_t frames_ = 0;
  unsigned depth_ = 0;
  std::atomic<bool> active_ = false;
  bool configured_ = false;
};
} // namespace desktop::quake
