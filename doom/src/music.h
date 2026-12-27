#pragma once
#include "playback.h"
#include "synth.h"

namespace desktop::doom {
class Music {
public:
  Music();
  ~Music();
  bool open();
  void shutdown();
  void *registerSong(void *data, int length);
  Synth &synth() { return synth_; }
  bool playing() const { return playback_.active() && synth_.playing(); }

private:
  Synth synth_;
  Playback playback_{"music",
                     [this](uint8_t *pcm, uint32_t frames) { synth_.render(pcm, frames); }, false};
};
} // namespace desktop::doom
