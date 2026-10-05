#include "audio.h"
#include "buffering.h"
#include <algorithm>
#include <atomic>
#include <base/log.h>
#include <base/registry.h>
#include <cstdio>
#include <deque>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>

extern "C" {
#include "desktop.h"
#include "w_wad.h"
#include "z_zone.h"
}

namespace desktop::doom {
static Sound *sound = nullptr;
Sound::Sound() { sound = this; }
Sound::~Sound() { shutdown(); }

bool Sound::open(bool prefix) {
  shutdown();
  prefix_ = prefix;
  started_ = opened_ = false;
  auto rate = static_cast<uint32_t>(std::clamp(snd_samplerate, 8000, 192000));
  try {
    auto events = base::Event::create();
    stopSender_ = std::move(events.first);
    stopReceiver_ = std::move(events.second);
    executor_ = std::make_unique<base::Executor>();
    if (!executor_->valid()) {
      base::logWarning("Doom: cannot allocate sound executor.");
      return false;
    }
    thread_ = std::thread([this, rate] {
      executor_->spawn(run(rate));
      executor_->run();
      // Cancel all producer continuations while their RPC and mapped-pool
      // dependencies exist.
      cancel();
      executor_->drain();
      audio_.reset();
      transport_.reset();
      pool_ = nullptr;
      mapping_ = {};
      pages_ = {};
      executor_.reset();
    });
  } catch (const std::exception &error) {
    base::logWarning("Doom: cannot start sound thread: %s", error.what());
    return false;
  }
  std::unique_lock lock(startupMutex_);
  startupChanged_.wait(lock, [this] { return started_; });
  return opened_;
}

void Sound::shutdown() {
  if (thread_.joinable()) {
    // Wake the owning executor rather than accessing its unsynchronized state
    // from this thread.
    stopSender_.signalPeer(0, 1);
    thread_.join();
  }
  stopSender_ = {};
  stopReceiver_ = {};
  mixer_.clear();
  cache_.clear();
  cacheBytes_ = 0;
}

base::Task Sound::run(uint32_t rate) {
  bool okay = false;
  try {
    if (executor_->valid())
      okay = co_await connect(rate);
  } catch (const std::exception &error) {
    failed(error.what());
  }
  {
    std::lock_guard lock(startupMutex_);
    opened_ = okay;
    started_ = true;
  }
  startupChanged_.notify_one();
  if (okay)
    (void)co_await base::Awaitable(*executor_, stopReceiver_.handle(), 1);
  (void)co_await disconnect();
  executor_->stop();
}

void Sound::failed(const char *message) {
  base::logWarning("Doom: sound effects disabled: %s", message);
  active_ = false;
  mixer_.clear();
  cancel();
}

base::Async<bool> Sound::connect(uint32_t rate) {
  auto registry = base::connectRegistry();
  if (!registry.valid()) {
    failed("no service registry.");
    co_return false;
  }
  base::rpc::Client registryTransport(*executor_, registry.handle(),
                                      rpc::ServiceRegistry::kInterfaceId);
  rpc::ServiceRegistry::Client services(registryTransport);
  registryTransport.start();
  auto request = services.openRequest();
  request.setName("audio");
  auto opened = co_await request.send();
  if (!opened.ok()) {
    failed("cannot open Audio service.");
    co_return false;
  }
  channel_ = base::Channel{base::ChannelRef(opened.handles.service)};
  transport_ =
      std::make_unique<base::rpc::Client>(*executor_, channel_.handle(), rpc::Audio::kInterfaceId);
  audio_ = std::make_unique<rpc::Audio::Client>(*transport_);
  transport_->start();
  auto configure = audio_->configureRequest();
  configure.setSampleRate(rate);
  configure.setChannels(2);
  auto configured = co_await configure.send();
  if (!configured.ok()) {
    failed("cannot configure playback; attach a sound device with --audio "
           "coreaudio.");
    co_return false;
  }
  configured_ = true;
  poolSize_ = configured.results().getSize();
  pages_ =
      base::Pageset{base::PagesetRef(configured.handles.pages, static_cast<size_t>(poolSize_))};
  auto plan = buffering(
      rate, configured.results().getOutputRate(), configured.results().getOutputPeriodFrames(),
      configured.results().getMaxFrames(), configured.results().getQueueBuffers());
  frames_ = plan.frames;
  depth_ = plan.depth;
  if (!poolSize_ || poolSize_ > SIZE_MAX || !frames_ || !depth_) {
    failed("invalid PCM pool.");
    co_return false;
  }
  try {
    mapping_ = base::Vmar::reserve(kCurrentAddressSpace, static_cast<size_t>(poolSize_));
    pool_ = reinterpret_cast<uint8_t *>(mapping_.map(pages_, static_cast<size_t>(poolSize_),
                                                     MemoryPermissions::kReadWrite,
                                                     MemoryCache::kWriteBack, 0, mapping_.start()));
  } catch (const std::exception &) {
    failed("cannot map PCM pool.");
    co_return false;
  }
  mixer_.setRate(rate);
  active_ = true;
  base::logInfo("Doom: PCM sound effects at %u Hz.", rate);
  executor_->spawn(produce());
  co_return true;
}

base::Task Sound::produce() {
  std::deque<rpc::Audio::SubmitSend> pending;
  auto enqueue = [&]() -> base::Async<bool> {
    auto acquired = co_await audio_->acquireRequest().send();
    if (!active_)
      co_return false;
    if (!acquired.ok()) {
      failed("cannot acquire PCM buffer.");
      co_return false;
    }
    auto lease = acquired.results();
    auto offset = lease.getOffset();
    if (lease.getCapacityFrames() < frames_ || offset > poolSize_ ||
        frames_ * 4 > poolSize_ - offset) {
      failed("invalid PCM lease.");
      co_return false;
    }
    mixer_.render(pool_ + offset, frames_);
    std::atomic_thread_fence(std::memory_order_release);
    auto submit = audio_->submitRequest();
    submit.setBuffer(lease.getBuffer());
    submit.setLease(lease.getLease());
    submit.setFrames(frames_);
    pending.push_back(submit.send());
    // The submitted range is never accessed again without a fresh acquire.
    co_return true;
  };
  while (active_ && pending.size() < depth_) {
    if (!co_await enqueue())
      break;
  }
  while (!pending.empty()) {
    auto consumed = co_await pending.front();
    pending.pop_front();
    if (active_ && !consumed.ok())
      failed("PCM submission failed.");
    if (active_)
      (void)co_await enqueue();
  }
}

base::Async<bool> Sound::disconnect() {
  active_ = false;
  mixer_.clear();
  if (configured_ && transport_ && !transport_->finished()) {
    (void)co_await audio_->stopRequest().send();
  }
  configured_ = false;
  cancel();
  // No producer can touch the pool after active_ is cleared, including a
  // pending acquire.
  pool_ = nullptr;
  mapping_ = {};
  pages_ = {};
  co_return true;
}

void Sound::cancel() {
  active_ = false;
  if (transport_)
    transport_->stop();
  channel_.close();
}

int Sound::lump(sfxinfo_t *sfx) const {
  if (sfx->link)
    sfx = sfx->link;
  char name[9];
  std::snprintf(name, sizeof(name), "%s%.8s", prefix_ ? "ds" : "", sfx->name);
  return W_CheckNumForName(name);
}

int Sound::start(sfxinfo_t *sfx, int channel, int volume, int separation) {
  if (!active_ || channel < 0 || channel >= int(Mixer::kChannels))
    return -1;
  mixer_.stop(channel);
  int number = sfx->lumpnum;
  if (number < 0)
    return -1;
  auto found = cache_.find(number);
  std::shared_ptr<const Sample> sample;
  if (found != cache_.end()) {
    sample = found->second;
  } else {
    auto length = W_LumpLength(number);
    if (length < 8)
      return -1;
    auto *data = static_cast<const uint8_t *>(W_CacheLumpNum(number, PU_STATIC));
    sample = Sample::decode({data, static_cast<size_t>(length)});
    W_ReleaseLumpNum(number);
    if (!sample)
      return -1;
    size_t budget = static_cast<size_t>(std::max(0, snd_cachesize));
    for (auto it = cache_.begin();
         it != cache_.end() && cacheBytes_ + sample->pcm.size() > budget;) {
      if (it->second.use_count() == 1) {
        cacheBytes_ -= it->second->pcm.size();
        it = cache_.erase(it);
      } else {
        ++it;
      }
    }
    if (cacheBytes_ + sample->pcm.size() <= budget) {
      cacheBytes_ += sample->pcm.size();
      cache_.emplace(number, sample);
    }
  }
  return mixer_.start(std::move(sample), channel, volume, separation);
}
} // namespace desktop::doom

extern "C" {
static boolean initSound(boolean prefix) { return DG_OpenSound(prefix) != 0; }
static void shutdownSound() { DG_CloseSound(); }
static int soundLump(sfxinfo_t *sfx) { return desktop::doom::sound->lump(sfx); }
// The playback thread follows Audio consumption independently of engine ticks.
static void updateSound() {}
static void soundParams(int channel, int volume, int separation) {
  desktop::doom::sound->mixer().params(channel, volume, separation);
}
static int startSound(sfxinfo_t *sfx, int channel, int volume, int separation) {
  return desktop::doom::sound->start(sfx, channel, volume, separation);
}
static void stopSound(int channel) { desktop::doom::sound->mixer().stop(channel); }
static boolean soundPlaying(int channel) { return desktop::doom::sound->mixer().playing(channel); }
static snddevice_t devices[] = {SNDDEVICE_SB,          SNDDEVICE_PAS,         SNDDEVICE_GUS,
                                SNDDEVICE_WAVEBLASTER, SNDDEVICE_SOUNDCANVAS, SNDDEVICE_AWE32};
sound_module_t DG_sound_module = {devices,     sizeof(devices) / sizeof(devices[0]),
                                  initSound,   shutdownSound,
                                  soundLump,   updateSound,
                                  soundParams, startSound,
                                  stopSound,   soundPlaying,
                                  nullptr};
}
