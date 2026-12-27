#pragma once
#include <algorithm>
#include <cstdint>

namespace desktop::quake {
struct Buffering {
  uint32_t frames = 0, depth = 0;
};
// Keep two output mixing periods of input ahead, in packets of a period each,
// or of 10 ms where a period is longer: a sound that starts now is heard once
// those already queued are. When the pool cannot hold two periods at that size,
// enlarge them within its reported capacity.
inline Buffering buffering(uint32_t rate, uint32_t outputRate, uint32_t outputFrames,
                           uint32_t maxFrames, uint32_t buffers) {
  if (!rate || !outputRate || !outputFrames || !maxFrames || !buffers)
    return {};
  uint64_t target = (uint64_t{2} * outputFrames * rate + outputRate - 1) / outputRate;
  auto quantum = (uint64_t{outputFrames} * rate + outputRate - 1) / outputRate;
  auto frames = std::max(std::min<uint64_t>(std::max(1u, rate / 100), quantum),
                         (target + buffers - 1) / buffers);
  frames = std::min<uint64_t>(frames, maxFrames);
  // Even a packet longer than two periods needs a successor: a period can
  // straddle its end.
  auto depth = std::max((target + frames - 1) / frames, 1 + (quantum + frames - 1) / frames);
  if (depth > buffers)
    return {};
  return {static_cast<uint32_t>(frames), static_cast<uint32_t>(depth)};
}
} // namespace desktop::quake
