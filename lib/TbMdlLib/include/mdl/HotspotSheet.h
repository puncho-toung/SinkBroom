/*
 Copyright (C) 2026 TrenchBroom contributors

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

#include "base/Result.h"

#include "vm/vec.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace tb
{
class Logger;

namespace gl
{
class MaterialManager;
} // namespace gl

namespace mdl
{

inline constexpr int HotspotFormatVersion = 1;
inline constexpr size_t HotspotDescriptionMaxLength = 300u;
inline constexpr int HotspotDefaultSnap = 64;
inline constexpr int HotspotDefaultInset = 1;
inline constexpr double HotspotDefaultDensity = 12.0;
inline constexpr double HotspotMaxStretchRatio = 1.10;
inline constexpr double HotspotMinCompressRatio = 0.25;
inline constexpr double HotspotMaxAspectRatio = 1.10;
inline constexpr double HotspotDefaultTolerance = HotspotMaxStretchRatio;

enum class HotspotLayoutPreset
{
  L2048x2048,
  L2048x1024,
  L1024x2048,
  L4096x4096,
  L4096x2048,
  L2048x4096,
};

vm::vec2i hotspotLayoutDimensions(HotspotLayoutPreset preset);
std::string hotspotLayoutLabel(HotspotLayoutPreset preset);
bool is4096FamilyLayout(int width, int height);
std::optional<HotspotLayoutPreset> hotspotLayoutPresetForSize(int width, int height);

enum class HotspotIslandKind
{
  Island,
  TrimU,
  TrimV,
};

std::string hotspotIslandKindToString(HotspotIslandKind kind);
std::optional<HotspotIslandKind> parseHotspotIslandKind(std::string_view token);

struct HotspotIsland
{
  uint32_t id = 0;
  int x = 0;
  int y = 0;
  int width = HotspotDefaultSnap;
  int height = HotspotDefaultSnap;
  HotspotIslandKind kind = HotspotIslandKind::Island;
  // 0 means derive from texel size / sheet.density
  double worldWidth = 0.0;
  double worldHeight = 0.0;
  bool allowTurns = true;
  bool allowMirror = true;
  double weight = 1.0;
  // Per-region randomized seed driving modest sliding application weights (0 => derive
  // deterministically from region id & bounds for legacy sheets).
  uint32_t seed = 0;
  std::string tag;
  std::string name;
  // For loose-texture hotspot sheets (D28): per-region source material name (empty in
  // single-material / baked atlas sheets).
  std::string sourceMaterial;
  // Optional polygonal boundary in sheet texel coordinates (empty => axis-aligned rect).
  // Canonicalized to positive 2D signed area (+X right, +Y down) with >= 3 vertices.
  std::vector<vm::vec2i> vertices;

  bool isPolygon() const { return vertices.size() >= 3u; }
  std::vector<vm::vec2i> effectivePolygon() const;
  void syncBoundsFromVertices();

  bool operator==(const HotspotIsland&) const = default;
};

struct HotspotLayoutSnapshot
{
  std::string saved;
  int imageWidth = 2048;
  int imageHeight = 2048;
  int inset = HotspotDefaultInset;
  std::vector<HotspotIsland> islands;
  std::optional<bool> looseMode;
  std::optional<double> density;

  bool operator==(const HotspotLayoutSnapshot&) const = default;
};

struct HotspotSheet
{
  int version = HotspotFormatVersion;
  std::string name;
  std::vector<std::string> tags;
  std::string description;
  std::string saved;
  std::vector<std::string> materials;
  // D28: loose-texture sheets keep each region as its own source material; baked atlas
  // sheets point all faces at one combined atlas material.
  bool looseMode = true;
  int imageWidth = 2048;
  int imageHeight = 2048;
  double density = HotspotDefaultDensity;
  double tolerance = HotspotDefaultTolerance;
  int snap = HotspotDefaultSnap;
  int inset = HotspotDefaultInset;
  uint32_t nextIslandId = 1;
  std::vector<HotspotIsland> islands;
  std::vector<HotspotLayoutSnapshot> previousLayouts;
  std::vector<std::pair<std::string, std::string>> unknownKeys;

  bool operator==(const HotspotSheet&) const = default;
};

/**
 * Snaps a texel coordinate to the nearest multiple of `snap` (no-op if snap <= 1).
 */
int snapTexelCoord(int value, int snap);

/**
 * Folds a description to one line, trimmed, at most HotspotDescriptionMaxLength code
 * points.
 */
std::string foldHotspotDescription(std::string_view description);

/**
 * Returns the deduplicated union of `sheet.materials` and every non-empty
 * `island.sourceMaterial` in stable order.
 */
std::vector<std::string> allSheetMaterials(const HotspotSheet& sheet);

/**
 * Generates a fresh non-zero randomized seed for a newly authored hotspot region.
 */
uint32_t generateRandomHotspotSeed();

/**
 * Returns a non-zero seed for `island`: `island.seed` when set, otherwise a deterministic
 * hash derived from the island's ID and bounds so legacy sheets still have per-region
 * variation.
 */
uint64_t effectiveHotspotIslandSeed(const HotspotIsland& island);

/**
 * Returns the effective world width and height of an island in map units.
 */
vm::vec2d islandWorldSize(const HotspotIsland& island, double sheetDensity);

/**
 * Twice the 2D signed area of a texel-space polygon (+X right, +Y down).
 */
int64_t hotspotPolygonSignedArea2(const std::vector<vm::vec2i>& verts);

/**
 * Removes duplicate/collinear vertices and enforces positive 2D signed area winding.
 */
std::vector<vm::vec2i> canonicalizeHotspotPolygon(std::vector<vm::vec2i> verts);

/**
 * Returns true if the polygon has >= 3 vertices, non-zero area, and no self-intersections.
 */
bool isSimpleHotspotPolygon(const std::vector<vm::vec2i>& verts);

/**
 * Returns true if the polygon is simple and convex.
 */
bool isConvexHotspotPolygon(const std::vector<vm::vec2i>& verts);

/**
 * Point-in-polygon test in sheet texel space (even-odd rule).
 */
bool pointInHotspotPolygon(const vm::vec2d& pt, const std::vector<vm::vec2i>& verts);

/**
 * Returns a guaranteed interior anchor point for UI handles/badges (area centroid when
 * inside the polygon, otherwise an interior chord midpoint).
 */
vm::vec2d hotspotPolygonVisualCenter(const std::vector<vm::vec2i>& verts);

/**
 * Returns true if two islands (rectangular or polygonal) have overlapping open interiors.
 * Shared edges or vertices do not count as overlap.
 */
bool hotspotIslandsOverlap(const HotspotIsland& a, const HotspotIsland& b);

/**
 * Parses a UTF-8 `.hotspot` file. Refuses format versions > HotspotFormatVersion and
 * sheets with no material referenced. Preserves unknown keys in `unknownKeys`.
 */
Result<HotspotSheet> parseHotspotSheet(std::string_view text);

/**
 * Serializes a HotspotSheet to UTF-8 text with `\n` line endings.
 */
std::string serializeHotspotSheet(const HotspotSheet& sheet);

/**
 * Validates a hotspot sheet against layout rules and (when non-null) material flags.
 * Returns exact refusal strings (HS review B19); empty vector means valid.
 */
std::vector<std::string> validateHotspotSheet(
  const HotspotSheet& sheet, const gl::MaterialManager* materialManager);

/**
 * Returns islands scaled proportionally if `loadedSize` differs from `sheet.imageWidth x
 * sheet.imageHeight`, logging one console message when logger is non-null.
 */
std::vector<HotspotIsland> scaledIslandsForTextureSize(
  const HotspotSheet& sheet, const vm::vec2f& loadedSize, Logger* logger = nullptr);

/**
 * C++20 heterogeneous case-insensitive hash & equality for zero-allocation
 * `std::string_view` lookups into `std::unordered_map<std::string, ...>` /
 * `std::unordered_set<std::string, ...>`.
 */
struct CiStringHash
{
  using is_transparent = void;

  static unsigned char foldChar(const char ch) noexcept
  {
    const auto u = static_cast<unsigned char>(ch);
    return (u >= 'A' && u <= 'Z') ? static_cast<unsigned char>(u + ('a' - 'A')) : u;
  }

  size_t operator()(std::string_view sv) const noexcept
  {
    // 64-bit FNV-1a (or 32-bit on 32-bit platforms)
    if constexpr (sizeof(size_t) >= 8)
    {
      size_t h = 14695981039346656037ull;
      for (const char ch : sv)
      {
        h ^= static_cast<size_t>(foldChar(ch));
        h *= 1099511628211ull;
      }
      return h;
    }
    else
    {
      size_t h = 2166136261u;
      for (const char ch : sv)
      {
        h ^= static_cast<size_t>(foldChar(ch));
        h *= 16777619u;
      }
      return h;
    }
  }
};

struct CiStringEqual
{
  using is_transparent = void;

  bool operator()(std::string_view lhs, std::string_view rhs) const noexcept
  {
    if (lhs.size() != rhs.size())
    {
      return false;
    }
    for (size_t i = 0u; i < lhs.size(); ++i)
    {
      if (CiStringHash::foldChar(lhs[i]) != CiStringHash::foldChar(rhs[i]))
      {
        return false;
      }
    }
    return true;
  }
};

struct TransparentStringHash
{
  using is_transparent = void;

  size_t operator()(std::string_view sv) const noexcept
  {
    return std::hash<std::string_view>{}(sv);
  }
};

struct TransparentStringEqual
{
  using is_transparent = void;

  bool operator()(std::string_view lhs, std::string_view rhs) const noexcept
  {
    return lhs == rhs;
  }
};

/**
 * Session-only runtime state for hotspot sheets owned by a `Map`.
 * Stores which UV regions are currently enabled/disabled for auto-UV application,
 * the active selected hotspot sheet in the Face Inspector, and per-material last-used
 * sheet selection. Never serialized to `.hotspot`, `.map`, or `QSettings` — flushed
 * automatically when the map closes or the editor restarts.
 */
class HotspotSessionState
{
private:
  std::unordered_map<std::string, std::unordered_set<uint32_t>>
    m_disabledIslandsBySheetKey;
  std::unordered_map<std::string, std::unordered_set<uint32_t>>
    m_randomRotationIslandsBySheetKey;
  std::unordered_map<std::string, uint32_t> m_lastCycledIslandBySheetKey;
  uint64_t m_applicationCounter = 0;
  std::string m_selectedSheetKey;
  std::unordered_map<std::string, std::string, CiStringHash, CiStringEqual>
    m_lastUsedSheetByMaterial;
  bool m_allowTurns = true;
  bool m_treatAdjoiningAsOne = true;

public:
  bool isIslandEnabled(const std::string& sheetKey, uint32_t islandId) const;
  void setIslandEnabled(const std::string& sheetKey, uint32_t islandId, bool enabled);
  bool toggleIslandEnabled(const std::string& sheetKey, uint32_t islandId);
  void resetSheetRegions(const std::string& sheetKey);
  size_t disabledIslandCount(const std::string& sheetKey) const;
  size_t disabledIslandCount(const std::string& sheetKey, const HotspotSheet& sheet) const;

  bool isIslandRandomRotation(const std::string& sheetKey, uint32_t islandId) const;
  void setIslandRandomRotation(
    const std::string& sheetKey, uint32_t islandId, bool enabled);
  bool toggleIslandRandomRotation(const std::string& sheetKey, uint32_t islandId);
  size_t randomRotationIslandCount(const std::string& sheetKey) const;

  uint64_t applicationCounter() const;
  uint64_t advanceApplicationCounter();

  std::optional<uint32_t> lastCycledIslandId(const std::string& sheetKey) const;
  void setLastCycledIslandId(const std::string& sheetKey, uint32_t islandId);

  const std::string& selectedSheetKey() const;
  void setSelectedSheetKey(std::string sheetKey);

  bool allowTurns() const;
  void setAllowTurns(bool allowTurns);

  bool treatAdjoiningAsOne() const;
  void setTreatAdjoiningAsOne(bool treatAdjoiningAsOne);

  std::string lastUsedSheetForMaterial(std::string_view materialName) const;
  void setLastUsedSheetForMaterial(
    std::string_view materialName, const std::string& sheetKey);

  void clear();
};

} // namespace mdl
} // namespace tb
