#pragma once
#include "caption_spatial.h"
#include <array>
#include <chrono>
#include <unordered_map>
#include <cstdint>
#include <mutex>
#include <vector>

namespace ps2x::captions {
// Never touch UI objects on the IOP or EE threads. Bounded even in headless
// runs.
enum class Origin { Read, AdxStart, MovieStart, EventStop };
struct Event {
  uint32_t lba = 0, sectors = 0;
  float pan = 0;
  std::array<unsigned char, 64> sample{};
  bool stopMovie = false;
  uint32_t spatialHandle = 0;
  Origin origin = Origin::Read;
};
inline std::mutex guard;
inline std::vector<Event> pending;
using SpatialClock = std::chrono::steady_clock;
using ChannelHandles = std::array<uint32_t, 48>;
using Anchors = std::unordered_map<uint32_t, ScreenAnchor>;
inline ChannelHandles channelHandles{};
inline Anchors anchors;
inline SpatialClock::time_point spatialUpdated{};
inline void publishSpatial(const ChannelHandles &channels, Anchors positions) {
  std::lock_guard lock(guard);
  channelHandles = channels;
  anchors.swap(positions);
  spatialUpdated = SpatialClock::now();
}
inline void pushSample(Event event, uint32_t core, uint32_t voice) {
  std::lock_guard lock(guard);
  if (core < 2 && voice < 24 &&
      SpatialClock::now() - spatialUpdated < std::chrono::milliseconds(500))
    event.spatialHandle = channelHandles[core * 24 + voice];
  if (pending.size() < 256) pending.push_back(event);
}
inline void push(const Event &event) {
  std::lock_guard lock(guard);
  if (pending.size() >= 256 && (event.origin != Origin::Read || event.stopMovie))
    pending.erase(pending.begin());
  if (pending.size() < 256)
    pending.push_back(event);
}
} // namespace ps2x::captions
