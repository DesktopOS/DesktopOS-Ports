#pragma once
#include "mixer.h"
#include "playback.h"
#include <map>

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
  bool playing(int channel) const { return playback_.active() && mixer_.playing(channel); }

private:
  Mixer mixer_;
  Playback playback_{"sound effects",
                     [this](uint8_t *pcm, uint32_t frames) { mixer_.render(pcm, frames); }, true};
  bool prefix_ = true;
  std::map<int, std::shared_ptr<const Sample>> cache_;
  size_t cacheBytes_ = 0;
};
} // namespace desktop::doom
