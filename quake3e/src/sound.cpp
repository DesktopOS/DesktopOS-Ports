#include "desktop.h"
#include "playback.h"
#include <algorithm>
#include <cstring>
#include <memory>
#include <mutex>

// Quake mixes into a ring of samples ahead of where its device reads (client/snd_dma.c), and asks
// where that is with SNDDMA_GetDMAPos. Here the device is the playback thread of an Audio stream,
// which copies each packet out of the ring as the service asks for one, advancing the position.
// The engine's painting and the thread's copying take the same lock.
namespace desktop::quake {
namespace {
struct Ring {
  std::mutex mutex;
  int16_t *buffer = nullptr;
  uint32_t samples = 0;
  uint32_t position = 0;
};

Ring ring;
std::unique_ptr<Playback> playback;

void render(uint8_t *out, uint32_t frames) {
  auto *pcm = reinterpret_cast<int16_t *>(out);
  uint32_t wanted = frames * 2;
  std::lock_guard lock(ring.mutex);
  while (wanted) {
    const auto count = std::min(wanted, ring.samples - ring.position);
    memcpy(pcm, ring.buffer + ring.position, count * sizeof(int16_t));
    pcm += count;
    wanted -= count;
    ring.position = (ring.position + count) % ring.samples;
  }
}
} // namespace
} // namespace desktop::quake

using namespace desktop::quake;

extern "C" int desktop_sound_open(uint32_t rate, int16_t *buffer, uint32_t samples) {
  desktop_sound_close();
  if (!buffer || samples < 2 || (samples % 2)) {
    return -1;
  }
  {
    std::lock_guard lock(ring.mutex);
    ring.buffer = buffer;
    ring.samples = samples;
    ring.position = 0;
  }
  playback = std::make_unique<Playback>("sound", render, true);
  if (!playback->open(rate)) {
    desktop_sound_close();
    return -1;
  }
  return 0;
}

extern "C" uint32_t desktop_sound_position(void) {
  std::lock_guard lock(ring.mutex);
  return ring.position;
}

extern "C" void desktop_sound_lock(void) { ring.mutex.lock(); }
extern "C" void desktop_sound_unlock(void) { ring.mutex.unlock(); }

extern "C" void desktop_sound_close(void) {
  if (playback) {
    playback->shutdown();
    playback.reset();
  }
  std::lock_guard lock(ring.mutex);
  ring.buffer = nullptr;
  ring.samples = 0;
  ring.position = 0;
}
