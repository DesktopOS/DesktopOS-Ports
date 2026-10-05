#include "synth.h"
#include <algorithm>
#include <cstring>

namespace desktop::doom {
namespace {
uint16_t le16(const uint8_t *p) { return p[0] | (uint16_t(p[1]) << 8); }
ADL_Operator op(const uint8_t *p) { return {p[0], uint8_t(p[4] | p[5]), p[1], p[2], p[3]}; }

bool validMus(std::span<const uint8_t> data) {
  if (data.size() < 16)
    return false;
  size_t at = le16(data.data() + 6), length = le16(data.data() + 4);
  if (at < 16 + size_t(le16(data.data() + 12)) * 2 || at > data.size() ||
      length > data.size() - at || le16(data.data() + 8) > 15)
    return false;
  size_t end = at + length;
  while (at < end) {
    auto descriptor = data[at++];
    unsigned type = (descriptor >> 4) & 7;
    size_t bytes = type == 4 ? 2 : (type <= 3 ? 1 : 0);
    if (type == 7 || bytes > end - at)
      return false;
    if (type == 1 && (data[at] & 128))
      ++bytes;
    if (bytes > end - at)
      return false;
    at += bytes;
    if (descriptor & 128) {
      // The upstream MUS sequencer accumulates delays in a signed int. Keep
      // them within a four-byte VLQ and within the declared score range.
      unsigned count = 0;
      uint8_t byte;
      do {
        if (at == end || ++count > 4)
          return false;
        byte = data[at++];
      } while (byte & 128);
    }
    if (type == 6)
      return at == end;
  }
  return false;
}
} // namespace

bool Synth::configure(uint32_t rate, std::span<const uint8_t> bank) {
  clear();
  // GENMIDI has eight signature bytes and 175 packed 36-byte instruments.
  if (bank.size() < 8 + 175 * 36 || std::memcmp(bank.data(), "#OPL_II#", 8))
    return false;
  rate_ = rate;
  for (size_t i = 0; i < instruments_.size(); ++i) {
    const auto *p = bank.data() + 8 + i * 36;
    auto &ins = instruments_[i];
    ins = {};
    ins.version = ADLMIDI_InstrumentVersion;
    auto flags = le16(p);
    // libADLMIDI 1.6.2.1 uses the WOPL flag layout for ADL_Instrument:
    // pseudo-four-op requires both bits, and 0x40 preserves fixed-pitch notes.
    ins.inst_flags = ((flags & 4) ? 3 : 0) | ((flags & 1) ? 0x40 : 0);
    ins.second_voice_detune = int(p[2]) - 128;
    ins.percussion_key_number = i >= 128 && !(flags & 1) ? 60 : p[3];
    for (size_t voice = 0; voice < 2; ++voice) {
      const auto *v = p + 4 + voice * 16;
      // ADL_Instrument orders carrier before modulator.
      ins.operators[voice * 2] = op(v + 7);
      ins.operators[voice * 2 + 1] = op(v);
      int offset = i >= 128 ? 12 : int(int16_t(le16(v + 14))) + 12;
      // Keep low fixed notes in the emulator's useful pitch range.
      auto tone = ins.percussion_key_number;
      while (tone && tone < 20) {
        tone += 12;
        offset -= 12;
      }
      if (voice == 0) {
        ins.note_offset1 = offset;
        ins.fb_conn1_C0 = v[6];
      } else {
        ins.note_offset2 = offset;
        ins.fb_conn2_C0 = v[6];
      }
    }
    while (ins.percussion_key_number && ins.percussion_key_number < 20)
      ins.percussion_key_number += 12;
    // Conservative voice-allocation lifetimes; no instrument measurement tool
    // is required at build or launch time.
    ins.delay_on_ms = 40000;
    ins.delay_off_ms = 1000;
  }
  configured_ = true;
  return true;
}

void Synth::clear() {
  std::lock_guard lock(mutex_);
  current_ = nullptr;
  songs_.clear();
  paused_ = configured_ = false;
}

void *Synth::registerSong(std::span<const uint8_t> data, std::string &error) {
  if (!configured_ || data.size() < 4 || data.size() > 16 * 1024 * 1024 ||
      (std::memcmp(data.data(), "MUS\x1a", 4) && std::memcmp(data.data(), "MThd", 4))) {
    error = "expected a MUS or MIDI song of at most 16 MiB";
    return nullptr;
  }
  if (!std::memcmp(data.data(), "MUS\x1a", 4) && !validMus(data)) {
    error = "invalid MUS score range, event, or delay";
    return nullptr;
  }
  Player player(adl_init(rate_));
  if (!player) {
    error = adl_errorString();
    return nullptr;
  }
  if (adl_setNumChips(player.get(), 2) < 0 || adl_setNumFourOpsChn(player.get(), 0) < 0) {
    error = adl_errorInfo(player.get());
    return nullptr;
  }
  adl_setVolumeRangeModel(player.get(), ADLMIDI_VolumeModel_DMX);
  adl_setHTremolo(player.get(), 0);
  adl_setHVibrato(player.get(), 0);
  adl_setScaleModulators(player.get(), 0);
  for (unsigned percussion = 0; percussion < 2; ++percussion) {
    ADL_BankId id{uint8_t(percussion), 0, 0};
    ADL_Bank bank{};
    if (adl_getBank(player.get(), &id, ADLMIDI_Bank_Create, &bank) < 0) {
      error = adl_errorInfo(player.get());
      return nullptr;
    }
    for (unsigned note = 0; note < 128; ++note) {
      ADL_Instrument ins{};
      ins.inst_flags = ADLMIDI_Ins_IsBlank;
      if (!percussion)
        ins = instruments_[note];
      else if (note >= 35 && note <= 81)
        ins = instruments_[128 + note - 35];
      if (adl_setInstrument(player.get(), &bank, note, &ins) < 0) {
        error = "cannot install GENMIDI instruments";
        return nullptr;
      }
    }
  }
  if (adl_openData(player.get(), data.data(), data.size()) < 0) {
    error = adl_errorInfo(player.get());
    return nullptr;
  }
  // The sequencer owns parsed events, so it never borrows the engine's WAD lump.
  auto *handle = player.get();
  std::lock_guard lock(mutex_);
  songs_.emplace(handle, std::move(player));
  return handle;
}

void Synth::unregisterSong(void *handle) {
  std::lock_guard lock(mutex_);
  if (current_ == handle)
    current_ = nullptr;
  songs_.erase(handle);
}
void Synth::play(void *handle, bool loop) {
  std::lock_guard lock(mutex_);
  auto found = songs_.find(handle);
  if (found == songs_.end())
    return;
  current_ = found->second.get();
  adl_setLoopEnabled(current_, loop);
  adl_reset(current_);
  adl_positionSeek(current_, 0);
  paused_ = false;
}
void Synth::stop() {
  std::lock_guard lock(mutex_);
  current_ = nullptr;
  paused_ = false;
}
void Synth::pause(bool paused) {
  std::lock_guard lock(mutex_);
  paused_ = paused;
}
void Synth::volume(int volume) {
  std::lock_guard lock(mutex_);
  volume_ = std::clamp(volume, 0, 127);
}
bool Synth::playing() const {
  std::lock_guard lock(mutex_);
  return current_ && !adl_atEnd(current_);
}
void Synth::render(uint8_t *pcm, uint32_t frames) {
  std::lock_guard lock(mutex_);
  std::memset(pcm, 0, size_t(frames) * 4);
  if (!current_ || paused_)
    return;
  // Bounded chunks keep adl_play's int sample count safe and avoid allocating
  // in the producer. Volume zero still advances the song's sample clock.
  std::array<int16_t, 1024> samples{};
  while (frames) {
    auto count = std::min<uint32_t>(frames, samples.size() / 2);
    int got = adl_play(current_, int(count * 2), samples.data());
    if (got <= 0)
      break;
    got = std::min(got, int(count * 2));
    for (int i = 0; i < got; ++i) {
      int16_t value = int(samples[i]) * volume_ / 127;
      pcm[i * 2] = uint16_t(value) & 255;
      pcm[i * 2 + 1] = uint16_t(value) >> 8;
    }
    pcm += count * 4;
    frames -= count;
  }
}
} // namespace desktop::doom
