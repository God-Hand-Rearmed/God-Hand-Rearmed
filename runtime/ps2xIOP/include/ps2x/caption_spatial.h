#pragma once
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>

namespace ps2x::captions {
struct ScreenAnchor { float x, y; }; // normalized game viewport
using Matrix = std::array<float, 16>;
using Point = std::array<float, 4>;
// Matches SLUS-21503 cCamera_getScreenPos (0x138470), including GS origin.
inline std::optional<ScreenAnchor> project(const Matrix &m, const Point &p,
                                            int width, int height) {
  if (width < 64 || width > 4096 || height < 64 || height > 4096)
    return {};
  auto component = [&](int row) {
    return m[row]*p[0] + m[4+row]*p[1] + m[8+row]*p[2] + m[12+row]*p[3];
  };
  const float w = component(3);
  if (!std::isfinite(w) || w <= 0.0001f) return {};
  const float x = (component(0)/w + float(width/2 - 2048))/float(width);
  const float y = (component(1)/w + float(height/2 - 2048))/float(height);
  if (!std::isfinite(x) || !std::isfinite(y) || x < 0.f || x > 1.f || y < 0.f || y > 1.f)
    return {};
  return ScreenAnchor{x,y};
}
} // namespace ps2x::captions
