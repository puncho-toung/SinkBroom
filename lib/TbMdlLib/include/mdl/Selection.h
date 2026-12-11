/*
 Copyright (C) 2010 Kristian Duske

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

#include "base/Color.h"
#include "mdl/BrushFaceHandle.h"

#include "kd/reflection_decl.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace tb::mdl
{
class BrushFace;
class BrushNode;
class EntityNode;
class EntityNodeBase;
class GroupNode;
class LayerNode;
class Map;
class Node;
class PatchNode;
class WorldNode;

struct SelectionChange;

/**
 * Incremental summary of face attributes for large brush selections (ES P / R B16).
 * Lazily populated when queried without requiring per-edit O(S * F) scans in
 * FaceAttribsEditor.
 */
struct FaceAttribsSummary
{
  struct ColorKey
  {
    bool hasValue = false;
    uint32_t r = 0u;
    uint32_t g = 0u;
    uint32_t b = 0u;
    uint32_t a = 0u;

    bool operator==(const ColorKey& other) const = default;
  };

  struct ColorKeyHash
  {
    size_t operator()(const ColorKey& key) const noexcept;
  };

  size_t totalFaces = 0u;
  std::unordered_map<std::string, size_t> materialNameCounts;
  std::unordered_map<uint32_t, size_t> xOffsetCounts;
  std::unordered_map<uint32_t, size_t> yOffsetCounts;
  std::unordered_map<uint32_t, size_t> rotationCounts;
  std::unordered_map<uint32_t, size_t> xScaleCounts;
  std::unordered_map<uint32_t, size_t> yScaleCounts;
  std::unordered_map<uint32_t, size_t> surfaceValueCounts;
  std::unordered_map<ColorKey, std::pair<size_t, std::optional<Color>>, ColorKeyHash>
    optionalColorCounts;

  size_t hasSurfaceValueCount = 0u;
  size_t hasSurfaceFlagsAttrCount = 0u;
  size_t hasSurfaceContentsAttrCount = 0u;
  size_t hasColorValueCount = 0u;

  std::array<size_t, 32> surfaceFlagsBitCounts{};
  std::array<size_t, 32> surfaceContentsBitCounts{};

  static uint32_t floatToBits(float v);
  static float bitsToFloat(uint32_t bits);

  void clear();
  void addFace(const BrushFace& face);
  void removeFace(const BrushFace& face);

  bool empty() const { return totalFaces == 0u; }
  std::pair<int, int> surfaceFlagsState() const;
  std::pair<int, int> surfaceContentsState() const;
};

class Selection
{
private:
  // pointer to enable move semantics
  Map* m_map;
  mutable std::optional<std::vector<EntityNodeBase*>> m_cachedAllEntities;
  mutable std::optional<std::vector<BrushNode*>> m_cachedAllBrushes;
  mutable std::optional<std::vector<PatchNode*>> m_cachedAllPatches;
  mutable std::optional<std::vector<BrushFaceHandle>> m_cachedAllBrushFaces;

  mutable std::unordered_map<EntityNodeBase*, size_t> m_brushEntityCounts;
  mutable std::unordered_map<EntityNodeBase*, size_t> m_patchEntityCounts;
  mutable std::unordered_map<LayerNode*, size_t> m_containingLayerCounts;
  mutable std::unordered_map<GroupNode*, size_t> m_containingGroupCounts;
  mutable bool m_aggregatesDirty = false;

  mutable FaceAttribsSummary m_faceSummary;
  mutable bool m_faceSummaryValid = false;
  mutable std::unordered_set<BrushNode*> m_willChangeSelectedBrushes;

public:
  std::vector<Node*> nodes;
  std::vector<GroupNode*> groups;
  std::vector<EntityNode*> entities;
  std::vector<BrushNode*> brushes;
  std::vector<PatchNode*> patches;
  std::vector<BrushFaceHandle> brushFaces;
  std::vector<PatchNode*> patchFaces;

  kdl_reflect_decl(
    Selection, nodes, groups, entities, brushes, patches, brushFaces, patchFaces);

  explicit Selection(Map& map);

  void update(const SelectionChange& selectionChange);
  void clear();
  void invalidate();

  void willChangeNodes(const std::vector<Node*>& changedNodes);
  void didChangeGeometryNodes(
    const std::vector<Node*>& changedNodes, bool faceCountsChanged);
  void invalidateFaceSummary();

  bool hasAny() const;
  bool hasNodes() const;
  bool hasGroups() const;
  bool hasOnlyGroups() const;
  bool hasEntities() const;
  bool hasOnlyEntities() const;
  bool hasBrushes() const;
  bool hasOnlyBrushes() const;
  bool hasPatches() const;
  bool hasOnlyPatches() const;
  bool hasOnlyGeometryNodes() const;
  bool hasBrushFaces() const;
  bool hasAnyBrushFaces() const;
  bool hasPatchFaces() const;
  bool hasAnyFaces() const;

  EntityNodeBase* commonBrushEntity() const;
  EntityNodeBase* commonPatchEntity() const;
  std::vector<LayerNode*> containingLayersUserSorted() const;
  GroupNode* singleContainingGroup() const;

  const FaceAttribsSummary& faceAttribsSummary() const;
  bool hasValidFaceAttribsSummary() const;

  /**
   * For commands that modify entities, this returns all entities that should be acted on,
   * based on the current selection.
   *
   * - selected brushes/patches act on their parent entities
   * - selected groups implicitly act on any contained entities
   *
   * If multiple linked groups are selected, returns entities from all of them, so
   * attempting to perform commands on all of them will be blocked as a conflict.
   */
  const std::vector<EntityNodeBase*>& allEntities() const;

  /**
   * For commands that modify brushes, this returns all brushes that should be acted on,
   * based on the current selection.
   *
   * - selected groups implicitly act on any contained brushes
   *
   * If multiple linked groups are selected, returns brushes from all of them, so
   * attempting to perform commands on all of them will be blocked as a conflict.
   */
  const std::vector<BrushNode*>& allBrushes() const;

  /**
   * For commands that modify patches, this returns all patches that should be acted on,
   * based on the current selection.
   *
   * - selected groups and entities implicitly act on any contained patches
   */
  const std::vector<PatchNode*>& allPatches() const;

  const std::vector<BrushFaceHandle>& allBrushFaces() const;

private:
  void ensureAggregates() const;
  void ensureFaceSummary() const;
};

} // namespace tb::mdl
