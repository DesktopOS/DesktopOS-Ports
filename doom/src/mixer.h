#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <span>
#include <vector>

namespace desktop::doom {

struct Sample {
  uint32_t rate = 0;
  std::vector<uint8_t> pcm;
  // Doom's DMX format: unsigned mono PCM, with 16 padding samples at either
  // end.
  static std::shared_ptr<const Sample> decode(std::span<const uint8_t> lump);
};

// Engine hooks and playback may run on separate threads. The mixer serializes
// channel state and rendering; channels own their samples independently of the
// engine-thread WAD cache.
class Mixer {
public:
  static constexpr size_t kChannels = 16;
  void setRate(uint32_t rate) {
    std::lock_guard lock(mutex_);
    rate_ = rate;
  }
  int start(std::shared_ptr<const Sample> sample, int channel, int volume, int separation);
  void stop(int channel);
  void clear();
  bool playing(int channel) const;
  void params(int channel, int volume, int separation);
  void render(uint8_t *stereoS16LE, uint32_t frames);

private:
  struct Channel {
    std::shared_ptr<const Sample> sample;
    uint64_t phase = 0;
    int left = 0;
    int right = 0;
  };
  static bool valid(int channel) { return channel >= 0 && channel < int(kChannels); }
  void paramsLocked(int channel, int volume, int separation);
  mutable std::mutex mutex_;
  std::array<Channel, kChannels> channels_{};
  uint32_t rate_ = 48000;
};
} // namespace desktop::doom
