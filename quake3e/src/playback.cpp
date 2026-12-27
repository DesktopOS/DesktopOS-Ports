#include "playback.h"
#include "buffering.h"
#include <base/log.h>
#include <base/registry.h>
#include <base/system/thread.h>
#include <deque>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>

namespace desktop::quake {
namespace {
// Set on the playback thread's end of the event to stop the stream.
constexpr uint32_t kStop = userSignal(0);
} // namespace

Playback::~Playback() { shutdown(); }

bool Playback::open(uint32_t rate) {
  shutdown();
  started_ = opened_ = false;
  try {
    auto events = base::Event::create();
    stopSender_ = std::move(events.first);
    stopReceiver_ = std::move(events.second);
    executor_ = std::make_unique<base::Executor>();
    if (!executor_->valid()) {
      base::logWarning("Quake3: cannot allocate sound executor.");
      return false;
    }
    thread_ = std::thread([this, rate] {
      // The service mixes an interactive stream every few milliseconds, and
      // what it takes has to be made again by the next time.
      if (interactive_)
        (void)base::threadSetLatency(ThreadLatency::kInteractive);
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
    base::logWarning("Quake3: cannot start sound thread: %s", error.what());
    return false;
  }
  std::unique_lock lock(startupMutex_);
  startupChanged_.wait(lock, [this] { return started_; });
  return opened_;
}

void Playback::shutdown() {
  if (thread_.joinable()) {
    // Wake the owning executor rather than accessing its unsynchronized state
    // from this thread.
    stopSender_.signalPeer(0, kStop);
    thread_.join();
  }
  stopSender_ = {};
  stopReceiver_ = {};
}

base::Task Playback::run(uint32_t rate) {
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
  if (okay &&
      co_await base::Awaitable(*executor_, stopReceiver_.handle(), kStop) !=
          SystemCallError::kSuccess)
    failed("cannot wait for shutdown.");
  (void)co_await disconnect();
  executor_->stop();
}

void Playback::failed(const char *message) {
  base::logWarning("Quake3: %s disabled: %s", name_, message);
  active_ = false;
  cancel();
}

base::Async<bool> Playback::connect(uint32_t rate) {
  auto registry = base::connectRegistry();
  if (!registry.valid()) {
    failed("no service registry.");
    co_return false;
  }
  base::rpc::Client registryTransport(*executor_, std::move(registry),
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
  transport_ = std::make_unique<base::rpc::Client>(*executor_, opened.handles.service.take(),
                                                   rpc::Audio::kInterfaceId);
  audio_ = std::make_unique<rpc::Audio::Client>(*transport_);
  transport_->start();
  auto configure = audio_->configureRequest();
  configure.setSampleRate(rate);
  configure.setChannels(2);
  configure.setLatency(interactive_ ? ::Audio::Latency::INTERACTIVE : ::Audio::Latency::PLAYBACK);
  auto configured = co_await configure.send();
  if (!configured.ok()) {
    failed("cannot configure playback; attach a sound device with --audio "
           "coreaudio.");
    co_return false;
  }
  configured_ = true;
  pages_ = base::Pageset{configured.handles.pages.release()};
  poolSize_ = pages_.size();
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
  active_ = true;
  base::logInfo("Quake3: PCM %s at %u Hz.", name_, rate);
  executor_->spawn(produce());
  co_return true;
}

base::Task Playback::produce() {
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
    render_(pool_ + offset, frames_);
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

base::Async<bool> Playback::disconnect() {
  active_ = false;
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

void Playback::cancel() {
  active_ = false;
  if (transport_)
    transport_->close();
}

} // namespace desktop::quake
