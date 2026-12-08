/*
 Copyright (C) 2026 Kristian Duske

 This file is part of TrenchBroom.

 TrenchBroom is free software: you can redistribute it and/or modify
 it under the terms of the GNU General Public License as published by
 the Free Software Foundation, either version 3 of the License, or
 (at your option) any later version.

 TrenchBroom is distributed in the hope that it will be useful,
 but WITHOUT ANY WARRANTY; without even the implied warranty of
 MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 GNU General Public License for more details.

 You should have received a copy of the GNU General Public License
 along with TrenchBroom. If not, see <http://www.gnu.org/licenses/>.
 */

#pragma once

#include "vm/bbox.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace tb::gl
{
class Material;
}

namespace tb::render
{

inline constexpr float BrushCellSize = 2048.0f;

struct BrushCellCoord
{
  int x = 0;
  int y = 0;
  int z = 0;

  bool operator==(const BrushCellCoord&) const = default;
};

struct BrushCellCoordHash
{
  size_t operator()(const BrushCellCoord& coord) const noexcept
  {
    const auto h1 = std::hash<int>{}(coord.x);
    const auto h2 = std::hash<int>{}(coord.y);
    const auto h3 = std::hash<int>{}(coord.z);
    return h1 ^ (h2 * 0x9e3779b97f4a7c15ULL + (h1 << 6) + (h1 >> 2))
           ^ (h3 * 0xbf58476d1ce4e5b9ULL);
  }
};

inline BrushCellCoord cellCoordForBounds(const vm::bbox3d& bounds)
{
  const auto center = bounds.center();
  constexpr auto invCell = 1.0 / static_cast<double>(BrushCellSize);
  return BrushCellCoord{
    static_cast<int>(std::floor(center.x() * invCell)),
    static_cast<int>(std::floor(center.y() * invCell)),
    static_cast<int>(std::floor(center.z() * invCell)),
  };
}

/**
 * Shared face batch key (R E1): cell x primary material x optional second paint layer
 * material x face class.
 */
struct BrushMaterialPair
{
  const gl::Material* primary = nullptr;
  const gl::Material* secondary = nullptr;

  bool operator==(const BrushMaterialPair&) const = default;
};

struct BrushMaterialPairHash
{
  size_t operator()(const BrushMaterialPair& key) const noexcept
  {
    const auto h1 = std::hash<const gl::Material*>{}(key.primary);
    const auto h2 = std::hash<const gl::Material*>{}(key.secondary);
    return h1 ^ (h2 * 0x9e3779b97f4a7c15ULL + (h1 << 6) + (h1 >> 2));
  }
};

enum class BrushFaceClass : uint8_t
{
  Opaque,
  Fade,
  RealBlend
};

/**
 * Characteristic world-space edge size for per-brush distance fade (D2): sorts extents
 * e0 <= e1 <= e2 so thin walls still keep their primary visible dimension while pure
 * degenerate spikes do not skew it.
 */
inline float computeBrushEdgeScale(const vm::bbox3d& bounds)
{
  const auto ext = bounds.size();
  auto e = std::array<double, 3>{ext.x(), ext.y(), ext.z()};
  std::ranges::sort(e);
  return static_cast<float>(std::max(1.0, std::max(e[1], 0.5 * e[2])));
}

inline uint8_t encodeBrushEdgeScale(const float worldSize)
{
  const float clamped = std::clamp(worldSize, 1.0f, 65536.0f);
  const float normalized = std::log2(clamped) * (255.0f / 16.0f);
  const int rounded = static_cast<int>(std::lround(normalized));
  return static_cast<uint8_t>(std::clamp(rounded, 0, 255));
}

inline float decodeBrushEdgeScale(const uint8_t encoded)
{
  return std::exp2(static_cast<float>(encoded) * (16.0f / 255.0f));
}

} // namespace tb::render
