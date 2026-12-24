#pragma once
#include "ps2x/caption_events.h"
#include <cstring>
#include <utility>

namespace kamite::caption_spatial {
// US executable's live SDE hardware voice table and cSndSeVoice linked list.
// Only read from the EE observer, never from the host drawing or IOP threads.
inline constexpr uint32_t voiceHead = 0x5fee1c, cameraPtr = 0x5caff0;
inline constexpr uint32_t driverTable = 0x76cf20, driverStride = 0x50;
inline constexpr uint32_t widthAddr = 0x3c1180, heightAddr = 0x3c118c;
inline constexpr uint32_t ramSize = 32u * 1024u * 1024u;
template<class T> bool read(const uint8_t *ram, uint32_t address, T &value) {
  const uint32_t segment = address >> 28;
  if (!ram || (segment != 0 && segment != 2 && segment != 3 &&
      segment != 8 && segment != 9 && segment != 10 && segment != 11)) return false;
  const uint32_t offset = address & 0x0fffffffu;
  if (offset < 0x1000 || offset > ramSize - sizeof(T)) return false;
  std::memcpy(&value, ram + offset, sizeof(T));
  return true;
}
struct Snapshot { ps2x::captions::ChannelHandles channels{}; ps2x::captions::Anchors anchors; };
inline Snapshot capture(const uint8_t *ram) {
  using namespace ps2x::captions;
  Snapshot out;
  for (uint32_t i=0; i<out.channels.size(); ++i) {
    uint16_t active=0; uint32_t handle=0;
    const auto slot=driverTable+i*driverStride;
    if (read(ram,slot,active) && active && read(ram,slot+0x10,handle)) out.channels[i]=handle;
  }
  Matrix m{}; uint32_t camera=0, voice=0; int width=0,height=0;
  if (!read(ram,cameraPtr,camera) || !camera || !read(ram,camera,m) ||
      !read(ram,widthAddr,width) || !read(ram,heightAddr,height) || !read(ram,voiceHead,voice)) return out;
  // The list is doubly linked (next at +4). Bound traversal against invalid guest data.
  for (unsigned n=0; voice && n<256; ++n) {
    std::array<uint32_t,20> entry{};
    if (!read(ram,voice,entry)) break;
    const uint32_t mode=entry[4], handle=entry[5], owner=entry[14];
    if (handle && mode>=1 && mode<=3) {
      Point p{}; std::memcpy(p.data(),entry.data()+16,sizeof(p));
      // The engine's object-bound emitter already includes its own +1.3 Y offset.
      // Add clearance for a caption above that point; arbitrary point emitters stay unchanged.
      if (owner) p[1]+=0.55f;
      p[3]=1.f;
      if (auto point=project(m,p,width,height)) out.anchors.emplace(handle,*point);
    }
    const auto next=entry[1];
    if (next==voice) break;
    voice=next;
  }
  return out;
}
inline void publish(const uint8_t *ram) {
  auto snapshot=capture(ram);
  ps2x::captions::publishSpatial(snapshot.channels,std::move(snapshot.anchors));
}
} // namespace kamite::caption_spatial
