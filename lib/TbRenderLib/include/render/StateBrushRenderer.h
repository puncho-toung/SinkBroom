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

#include "base/Color.h"
#include "base/Macros.h"
#include "gl/MiniGl.h"
#include "render/AllocationTracker.h"
#include "render/BrushCellUtils.h"
#include "render/BrushStateTexture.h"

#include "vm/bbox.h"
#include "vm/mat.h"
#include "vm/vec.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace kdl
{
class task_manager;
}

namespace tb
{
namespace gl
{
class Material;
}

namespace mdl
{
class BrushFace;
class BrushNode;
class EditorContext;
} // namespace mdl

namespace render
{
class BrushIndexArray;
class RenderBatch;
class RenderContext;
class StateBrushVertexArray;

/**
 * State-driven, spatially sharded brush renderer (ES2 B8 + B9).
 *
 * All whole-brush geometry lives once per 2048-unit spatial cell regardless of selection,
 * lock, visibility, or highlight state. Changing any of those states updates only a
 * 4-byte texel per brush in `BrushStateTexture` and maintains per-cell live counts, with
 * zero VBO rebuilds and zero geometry movement.
 *
 * Partial face selection on otherwise unselected brushes is excluded from the brush's
 * state geometry via `setBrushExcludeSelectedFaces` and rendered separately.
 */
class StateBrushRenderer
{
public:
  struct StateTransparentDrawItem
  {
    const gl::Material* material = nullptr;
    size_t indexPos = 0;
    size_t indexCount = 0;
    vm::vec3f sortPosition;
    const mdl::BrushNode* brushNode = nullptr;
  };

  struct BrushInfo
  {
    AllocationTracker::Block* vertexHolderKey = nullptr;
    AllocationTracker::Block* edgeIndicesKey = nullptr;
    std::vector<std::pair<const gl::Material*, AllocationTracker::Block*>>
      opaqueFaceIndicesKeys;
    std::vector<std::pair<const gl::Material*, AllocationTracker::Block*>>
      fadeFaceIndicesKeys;
    std::vector<std::tuple<const gl::Material*, AllocationTracker::Block*, vm::vec3f>>
      transparentFaceIndicesKeys;
  };

  using MaterialToBrushIndicesMap =
    std::unordered_map<const gl::Material*, std::shared_ptr<BrushIndexArray>>;

  struct Cell
  {
    BrushCellCoord coord;
    std::optional<vm::bbox3f> bounds;
    bool boundsDirty = true;

    std::unordered_map<const mdl::BrushNode*, BrushInfo> brushInfo;
    std::unordered_set<const mdl::BrushNode*> allBrushes;
    std::unordered_set<const mdl::BrushNode*> invalidBrushes;

    std::shared_ptr<StateBrushVertexArray> vertexArray;
    std::shared_ptr<BrushIndexArray> edgeIndices;
    std::shared_ptr<MaterialToBrushIndicesMap> transparentFaces;
    std::shared_ptr<MaterialToBrushIndicesMap> fadeFaces;
    std::shared_ptr<MaterialToBrushIndicesMap> opaqueFaces;

    std::vector<StateTransparentDrawItem> transparentItems;
    std::unordered_set<const gl::Material*> usedMaterials;

    size_t visibleBrushCount = 0;
    size_t defaultBrushCount = 0;
    size_t lockedBrushCount = 0;
    size_t selectedBrushCount = 0;
    size_t highlightedBrushCount = 0;

    float maxBrushEdgeScale = 1.0f;
    bool edgeScaleDirty = true;

    explicit Cell(BrushCellCoord c);
  };

  struct BrushRecord
  {
    BrushCellCoord coord;
    uint32_t slot = 0;
    BrushStateTexture::Texel texel;
    float edgeScaleWorld = 1.0f;
    bool excludeSelectedFaces = false;
    bool overlayHidden = false;
    bool highlighted = false;
  };

private:
  const mdl::EditorContext& m_editorContext;
  kdl::task_manager* m_taskManager = nullptr;

  BrushStateTexture m_stateTexture;

  std::unordered_map<BrushCellCoord, std::unique_ptr<Cell>, BrushCellCoordHash> m_cells;
  std::unordered_map<const mdl::BrushNode*, BrushRecord> m_brushRecords;
  std::unordered_set<BrushCellCoord, BrushCellCoordHash> m_dirtyCells;
  std::unordered_map<
    const gl::Material*,
    std::unordered_set<BrushCellCoord, BrushCellCoordHash>>
    m_materialToCells;

  std::unordered_set<const mdl::BrushNode*> m_overlayHiddenBrushes;
  std::unordered_set<const mdl::BrushNode*> m_highlightedBrushes;

  size_t m_totalSelectedBrushes = 0;
  size_t m_totalHighlightedBrushes = 0;
  size_t m_vboValidationCount = 0;

  // Render styling config
  Color m_faceColor{RgbaF{0.2f, 0.2f, 0.2f, 1.0f}};
  Color m_defaultEdgeColor{RgbaF{0.9f, 0.9f, 0.9f, 1.0f}};
  Color m_lockedEdgeColor{RgbaF{0.13f, 0.3f, 1.0f, 1.0f}};
  Color m_selectedEdgeColor{RgbaF{1.0f, 0.0f, 0.0f, 1.0f}};
  Color m_occludedSelectedEdgeColor{RgbaF{1.0f, 0.0f, 0.0f, 0.4f}};
  Color m_highlightEdgeColor{RgbaF{1.0f, 0.85f, 0.2f, 1.0f}};

  Color m_selectedFaceTintColor{RgbaF{1.0f, 0.85f, 0.85f, 1.0f}};
  Color m_lockedFaceTintColor{RgbaF{0.85f, 0.85f, 1.0f, 1.0f}};
  Color m_highlightFaceTintColor{RgbaF{1.0f, 0.9f, 0.55f, 1.0f}};

  bool m_grayscale = false;
  float m_transparencyAlpha = 1.0f;
  bool m_showHiddenBrushes = false;

  // Drag preview transform (S3 + D5)
  bool m_dragActive = false;
  vm::mat4x4f m_dragMatrix = vm::mat4x4f::identity();
  vm::mat3x3f m_dragNormalMatrix = vm::mat3x3f::identity();
  bool m_shiftDragUv = false;
  vm::vec3f m_dragTranslation{0.0f, 0.0f, 0.0f};

public:
  explicit StateBrushRenderer(
    const mdl::EditorContext& editorContext, kdl::task_manager* taskManager = nullptr);
  ~StateBrushRenderer();

  deleteCopyAndMove(StateBrushRenderer);

  void setTaskManager(kdl::task_manager* taskManager);
  void reserve(size_t brushCount);

  void addBrush(const mdl::BrushNode& brushNode);
  void removeBrush(const mdl::BrushNode& brushNode);
  void invalidateBrush(const mdl::BrushNode& brushNode);
  void invalidate();
  void invalidateMaterials(const std::vector<const gl::Material*>& materials);
  void clear();

  bool valid() const;
  void validate();

  /**
   * O(1) state-as-data update for selection, lock, or visibility changes (no VBO
   * rebuild). Also refreshes edge scale for the brush's cell if needed.
   */
  void updateBrushState(const mdl::BrushNode& brushNode);

  /**
   * Excludes individually selected faces from this brush's state-driven VBO so that
   * `m_selectedFacesBrushRenderer` can render them cleanly without z-fighting.
   */
  void setBrushExcludeSelectedFaces(const mdl::BrushNode& brushNode, bool exclude);

  /**
   * R E4 hook: temporarily hides a brush from rendering (used by Sculpt preview) without
   * altering model visibility or rebuilding geometry.
   */
  void setBrushOverlayHidden(const mdl::BrushNode& brushNode, bool hidden);
  void clearBrushOverlayHidden();

  /**
   * ES-SEL hook: marks/unmarks a brush as marquee-highlighted in state memory without
   * touching VBOs.
   */
  void setBrushHighlighted(const mdl::BrushNode& brushNode, bool highlighted);
  void clearBrushHighlights();

  void setFaceColor(const Color& faceColor);
  void setDefaultEdgeColor(const Color& edgeColor);
  void setLockedEdgeColor(const Color& edgeColor);
  void setSelectedEdgeColor(const Color& edgeColor);
  void setOccludedSelectedEdgeColor(const Color& occludedEdgeColor);
  void setHighlightEdgeColor(const Color& highlightEdgeColor);

  void setSelectedFaceTintColor(const Color& tintColor);
  void setLockedFaceTintColor(const Color& tintColor);
  void setHighlightFaceTintColor(const Color& tintColor);

  void setGrayscale(bool grayscale);
  void setTransparencyAlpha(float transparencyAlpha);
  void setShowHiddenBrushes(bool showHiddenBrushes);

  void setDragPreview(
    const std::optional<vm::mat4x4d>& transform, bool alignmentLock);

  void renderOpaqueAndStaticEdges(RenderContext& renderContext, RenderBatch& renderBatch);
  void renderSelectedEdges(RenderContext& renderContext, RenderBatch& renderBatch);
  void renderTransparent(RenderContext& renderContext, RenderBatch& renderBatch);

  size_t cellCount() const;
  size_t brushCount() const;
  bool hasBrush(const mdl::BrushNode& brushNode) const;
  size_t selectedBrushCount() const;
  size_t highlightedBrushCount() const;
  size_t vboValidationCount() const;
  const BrushStateTexture& stateTexture() const;

private:
  BrushStateTexture::Texel computeBrushTexel(
    const mdl::BrushNode& brushNode, const BrushRecord& record) const;
  static void applyCellCountDelta(
    Cell& cell,
    const BrushStateTexture::Texel& oldTexel,
    const BrushStateTexture::Texel& newTexel,
    size_t& totalSelected,
    size_t& totalHighlighted);
  void refreshCellMaxEdgeScale(Cell& cell) const;

  bool shouldDrawFaceInTransparentPass(
    const mdl::BrushNode& brushNode,
    const mdl::BrushFace& face,
    const gl::Material* material) const;
  void validateCell(Cell& cell) const;
  void validateBrushInCell(
    Cell& cell, const mdl::BrushNode& brushNode, const BrushRecord& record) const;
  void removeCellMaterialLinks(const Cell& cell);
  void addCellMaterialLinks(const Cell& cell);
  Cell& getOrCreateCell(BrushCellCoord coord);
  void eraseCellIfEmpty(const BrushCellCoord& coord);
  void removeBrushFromCellVbo(Cell& cell, const mdl::BrushNode& brushNode);
};

} // namespace render
} // namespace tb
