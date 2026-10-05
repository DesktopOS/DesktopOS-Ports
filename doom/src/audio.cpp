#include "audio.h"
#include <algorithm>
#include <cstdio>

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
  auto rate = static_cast<uint32_t>(std::clamp(snd_samplerate, 8000, 192000));
  mixer_.setRate(rate);
  return playback_.open(rate);
}

void Sound::shutdown() {
  playback_.shutdown();
  mixer_.clear();
  cache_.clear();
  cacheBytes_ = 0;
}

int Sound::lump(sfxinfo_t *sfx) const {
  if (sfx->link)
    sfx = sfx->link;
  char name[9];
  std::snprintf(name, sizeof(name), "%s%.8s", prefix_ ? "ds" : "", sfx->name);
  return W_CheckNumForName(name);
}

int Sound::start(sfxinfo_t *sfx, int channel, int volume, int separation) {
  if (!playback_.active() || channel < 0 || channel >= int(Mixer::kChannels))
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
static boolean soundPlaying(int channel) { return desktop::doom::sound->playing(channel); }
static snddevice_t devices[] = {SNDDEVICE_SB,          SNDDEVICE_PAS,         SNDDEVICE_GUS,
                                SNDDEVICE_WAVEBLASTER, SNDDEVICE_SOUNDCANVAS, SNDDEVICE_AWE32};
sound_module_t DG_sound_module = {devices,     sizeof(devices) / sizeof(devices[0]),
                                  initSound,   shutdownSound,
                                  soundLump,   updateSound,
                                  soundParams, startSound,
                                  stopSound,   soundPlaying,
                                  nullptr};
}
