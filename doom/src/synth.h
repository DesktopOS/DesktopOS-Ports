#pragma once
#include <adlmidi.h>
#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <span>
#include <string>

namespace desktop::doom {
// No platform dependencies. Song parsing and bank setup happen on the engine
// thread; the current player and handle lifetime are synchronized with rendering.
class Synth {
public:
  bool configure(uint32_t rate, std::span<const uint8_t> genmidi);
  void clear();
  void *registerSong(std::span<const uint8_t> data, std::string &error);
  void unregisterSong(void *handle);
  void play(void *handle, bool loop);
  void stop();
  void pause(bool paused);
  void volume(int volume);
  bool playing() const;
  void render(uint8_t *stereoS16LE, uint32_t frames);

private:
  struct Close {
    void operator()(ADL_MIDIPlayer *p) const { adl_close(p); }
  };
  using Player = std::unique_ptr<ADL_MIDIPlayer, Close>;
  mutable std::mutex mutex_;
  std::array<ADL_Instrument, 175> instruments_{};
  std::map<void *, Player> songs_;
  ADL_MIDIPlayer *current_ = nullptr;
  uint32_t rate_ = 48000;
  int volume_ = 127;
  bool paused_ = false, configured_ = false;
};
} // namespace desktop::doom
