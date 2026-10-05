#pragma once
#include "mixer.h"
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

extern "C" {
#include "i_sound.h"
}

namespace desktop::doom {
class Sound {
public:
  Sound();
  ~Sound();
  bool open(bool prefix);
  void shutdown();
  int lump(sfxinfo_t *sfx) const;
  int start(sfxinfo_t *sfx, int channel, int volume, int separation);
  Mixer &mixer() { return mixer_; }

private:
  base::Task run(uint32_t rate);
  base::Async<bool> connect(uint32_t rate);
  base::Async<bool> disconnect();
  base::Task produce();
  void cancel();
  void failed(const char *message);
  // RPC and pool state belong exclusively to the playback thread. Engine hooks
  // share only the synchronized mixer and active flag; WAD/cache operations
  // stay on the engine thread.
  std::unique_ptr<base::Executor> executor_;
  std::thread thread_;
  base::Event stopSender_, stopReceiver_;
  std::mutex startupMutex_;
  std::condition_variable startupChanged_;
  bool started_ = false, opened_ = false;
  Mixer mixer_;
  base::Channel channel_;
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
  bool prefix_ = true;
  std::map<int, std::shared_ptr<const Sample>> cache_;
  size_t cacheBytes_ = 0;
};
} // namespace desktop::doom
