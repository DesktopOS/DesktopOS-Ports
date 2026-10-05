#include "music.h"
#include <algorithm>
#include <base/log.h>
extern "C" {
#include "desktop.h"
#include "i_sound.h"
#include "w_wad.h"
#include "z_zone.h"
}

namespace desktop::doom {
static Music *music = nullptr;
Music::Music() { music = this; }
Music::~Music() { shutdown(); }
bool Music::open() {
  shutdown();
  char name[] = "GENMIDI";
  int lump = W_CheckNumForName(name);
  if (lump < 0) {
    base::logWarning("Doom: music disabled: missing GENMIDI instrument bank.");
    return false;
  }
  auto length = W_LumpLength(lump);
  auto *bank = static_cast<const uint8_t *>(W_CacheLumpNum(lump, PU_STATIC));
  auto rate = static_cast<uint32_t>(std::clamp(snd_samplerate, 8000, 192000));
  bool okay = length > 0 && synth_.configure(rate, {bank, static_cast<size_t>(length)});
  W_ReleaseLumpNum(lump);
  if (!okay) {
    base::logWarning("Doom: music disabled: invalid GENMIDI instrument bank.");
    return false;
  }
  return playback_.open(rate);
}
void Music::shutdown() {
  playback_.shutdown();
  synth_.clear();
}
void *Music::registerSong(void *data, int length) {
  if (!playback_.active() || !data || length <= 0)
    return nullptr;
  std::string error;
  auto *song = synth_.registerSong({static_cast<const uint8_t *>(data), size_t(length)}, error);
  if (!song)
    base::logWarning("Doom: cannot load music: %s", error.c_str());
  return song;
}
} // namespace desktop::doom

extern "C" {
static boolean initMusic() { return DG_OpenMusic() != 0; }
static void shutdownMusic() { DG_CloseMusic(); }
static void musicVolume(int volume) { desktop::doom::music->synth().volume(volume); }
static void pauseMusic() { desktop::doom::music->synth().pause(true); }
static void resumeMusic() { desktop::doom::music->synth().pause(false); }
static void *registerMusic(void *data, int len) {
  return desktop::doom::music->registerSong(data, len);
}
static void unregisterMusic(void *handle) { desktop::doom::music->synth().unregisterSong(handle); }
static void playMusic(void *handle, boolean loop) {
  desktop::doom::music->synth().play(handle, loop);
}
static void stopMusic() { desktop::doom::music->synth().stop(); }
static boolean musicPlaying() { return desktop::doom::music->playing(); }
static void pollMusic() {}
static snddevice_t devices[] = {SNDDEVICE_ADLIB,   SNDDEVICE_SB,          SNDDEVICE_PAS,
                                SNDDEVICE_GUS,     SNDDEVICE_WAVEBLASTER, SNDDEVICE_SOUNDCANVAS,
                                SNDDEVICE_GENMIDI, SNDDEVICE_AWE32};
music_module_t DG_music_module = {devices,         sizeof(devices) / sizeof(devices[0]),
                                  initMusic,       shutdownMusic,
                                  musicVolume,     pauseMusic,
                                  resumeMusic,     registerMusic,
                                  unregisterMusic, playMusic,
                                  stopMusic,       musicPlaying,
                                  pollMusic};
}
