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
#include "base/Macros.h"
#include "gl/MiniGl.h"
#include "mdl/BrushGeometry.h"
#include "render/AllocationTracker.h"
#include "render/BrushCellUtils.h"
#include "render/EdgeRenderer.h"
#include "render/FaceRenderer.h"

#include "vm/bbox.h"
#include "vm/vec.h"

#include <memory>
#include <optional>
#include <tuple>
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
class BrushNode;
class BrushFace;
class EditorContext;
} // namespace mdl

namespace render
{

/**
 * The number of GLuint indices needed to render a fan-triangulated polygon with the
 * given number of vertices.
 */
size_t triIndicesCountForPolygon(size_t vertexCount);

/**
 * Writes fan-triangulated indices for a polygon of the given vertex count into `dest`
 * (which must have room for triIndicesCountForPolygon(vertexCount) elements), with
 * vertex indices starting at `baseIndex`.
 */
void addTriIndicesForPolygon(GLuint* dest, GLuint baseIndex, size_t vertexCount);

class BrushRenderer
{
public:
  class Filter
  {
  public:
    enum class FaceRenderPolicy
    {
      RenderMarked,
      RenderNone
    };

    enum class EdgeRenderPolicy
    {
      RenderAll,
      RenderIfEitherFaceMarked,
      RenderIfBothFacesMarked,
      RenderNone
    };

    using RenderSettings = std::tuple<FaceRenderPolicy, EdgeRenderPolicy>;

    Filter();
    virtual ~Filter();

    /**
     * Classifies whether the brush will be rendered, and which faces/edges.
     *
     * If both FaceRenderPolicy::RenderNone and EdgeRenderPolicy::RenderNone are returned,
     * the brush is skipped (not added to the vertex array or index arrays at all).
     *
     * Otherwise, markFaces() should call BrushFace::setMarked() on *all* faces, passing
     * true or false as needed to select the faces to be rendered.
     */
    virtual RenderSettings markFaces(const mdl::BrushNode& brush) const = 0;

  protected:
    /**
     * Return this from your markFaces() implementation to skip rendering of the brush.
     */
    static RenderSettings renderNothing();
  };

  class DefaultFilter : public Filter
  {
  private:
    const mdl::EditorContext& m_context;

  public:
    ~DefaultFilter() override;

  protected:
    explicit DefaultFilter(const mdl::EditorContext& context);

    bool visible(const mdl::BrushNode& brush) const;
    bool visible(const mdl::BrushNode& brush, const mdl::BrushFace& face) const;
    bool visible(const mdl::BrushNode& brush, const mdl::BrushEdge& edge) const;

    bool editable(const mdl::BrushNode& brush) const;
    bool editable(const mdl::BrushNode& brush, const mdl::BrushFace& face) const;

    bool selected(const mdl::BrushNode& brush) const;
    bool selected(const mdl::BrushNode& brush, const mdl::BrushFace& face) const;
    bool selected(const mdl::BrushNode& brush, const mdl::BrushEdge& edge) const;
    bool hasSelectedFaces(const mdl::BrushNode& brush) const;
  };

  class NoFilter : public Filter
  {
  public:
    using Filter::Filter;
    RenderSettings markFaces(const mdl::BrushNode& brushNode) const override;
  };

  struct TransparentFaceIndicesKey
  {
    const gl::Material* material;
    AllocationTracker::Block* block;
    vm::vec3f sortPosition;
  };

  struct BrushInfo
  {
    AllocationTracker::Block* vertexHolderKey;
    AllocationTracker::Block* edgeIndicesKey;
    std::vector<std::pair<const gl::Material*, AllocationTracker::Block*>>
      opaqueFaceIndicesKeys;
    // See-through-by-setting faces (caulk and the like): batched per material, no sort.
    std::vector<std::pair<const gl::Material*, AllocationTracker::Block*>>
      fadeFaceIndicesKeys;
    // Only materials with real per-pixel blending (water, glass): drawn sorted.
    std::vector<TransparentFaceIndicesKey> transparentFaceIndicesKeys;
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

    std::shared_ptr<BrushVertexArray> vertexArray;
    std::shared_ptr<BrushIndexArray> edgeIndices;
    std::shared_ptr<MaterialToBrushIndicesMap> transparentFaces;
    std::shared_ptr<MaterialToBrushIndicesMap> fadeFaces;
    std::shared_ptr<MaterialToBrushIndicesMap> opaqueFaces;

    std::vector<TransparentDrawItem> transparentItems;
    std::unordered_set<const gl::Material*> usedMaterials;

    FaceRenderer opaqueFaceRenderer;
    FaceRenderer fadeFaceRenderer;
    IndexedEdgeRenderer edgeRenderer;

    explicit Cell(BrushCellCoord c);
  };

private:
  std::unique_ptr<Filter> m_filter;
  kdl::task_manager* m_taskManager = nullptr;

  std::unordered_map<BrushCellCoord, std::unique_ptr<Cell>, BrushCellCoordHash> m_cells;
  std::unordered_map<const mdl::BrushNode*, BrushCellCoord> m_brushToCell;
  std::unordered_set<BrushCellCoord, BrushCellCoordHash> m_dirtyCells;
  std::unordered_map<
    const gl::Material*,
    std::unordered_set<BrushCellCoord, BrushCellCoordHash>>
    m_materialToCells;

  Color m_faceColor;
  bool m_showEdges = false;
  Color m_edgeColor;
  bool m_grayscale = false;
  bool m_tint = false;
  Color m_tintColor;
  bool m_showOccludedEdges = false;
  Color m_occludedEdgeColor;
  bool m_forceTransparent = false;
  float m_transparencyAlpha = 1.0f;

  bool m_showHiddenBrushes = false;

public:
  template <typename FilterT>
  explicit BrushRenderer(FilterT filter)
    : m_filter{std::make_unique<FilterT>(std::move(filter))}
  {
    clear();
  }

  BrushRenderer();

  void setTaskManager(kdl::task_manager* taskManager);

  /**
   * Remove all brushes.
   */
  void clear();

  /**
   * Marks all of the brushes as invalid, meaning that next time one of the render()
   * methods is called,
   * - the Filter will be re-evaluated for each brush, possibly changing whether the brush
   * is included/excluded
   * - all brushes vertices will be re-fetched from the Brush object.
   */
  void invalidate();
  void invalidateMaterials(const std::vector<const gl::Material*>& materials);
  void invalidateBrush(const mdl::BrushNode& brush);
  bool valid() const;

  size_t cellCount() const;
  size_t brushCount() const;

  /**
   * Sets the color to render faces with no material with.
   */
  void setFaceColor(const Color& faceColor);

  /**
   * Specifies whether or not brush edges should be rendered.
   */
  void setShowEdges(bool showEdges);

  /**
   * The color to render brush edges with.
   */
  void setEdgeColor(const Color& edgeColor);

  /**
   * Specifies whether or not to render faces in grayscale.
   */
  void setGrayscale(bool grayscale);

  /**
   * Specifies whether or not to render faces with a tint.
   *
   * @see setTintColor
   */
  void setTint(bool tint);

  /**
   * Sets the color to tint faces with.
   */
  void setTintColor(const Color& tintColor);

  /**
   * Specifies whether or not occluded edges should be visible.
   */
  void setShowOccludedEdges(bool showOccludedEdges);

  /**
   * The color to render occluded edges with.
   */
  void setOccludedEdgeColor(const Color& occludedEdgeColor);

  /**
   * Specifies whether or not faces should be rendered transparent. Overrides any
   * transparency settings from the face itself or its material.
   *
   * Note: setTransparencyAlpha must be set to something less than 1.0 for this to have
   * any effect.
   *
   * @see setTransparencyAlpha
   */
  void setForceTransparent(bool transparent);

  /**
   * The alpha value to render transparent faces with.
   *
   * Note: this defaults to 1.0, which means requests for transparency from the brush,
   * face, or setForceTransparent() are ignored by default.
   */
  void setTransparencyAlpha(float transparencyAlpha);

  /**
   * Specifies whether or not brushes which are currently hidden should be rendered
   * regardless.
   */
  void setShowHiddenBrushes(bool showHiddenBrushes);

public: // rendering
  void render(RenderContext& renderContext, RenderBatch& renderBatch);
  void renderOpaque(RenderContext& renderContext, RenderBatch& renderBatch);
  void renderTransparent(RenderContext& renderContext, RenderBatch& renderBatch);

private:
  void renderOpaqueFaces(Cell& cell, RenderBatch& renderBatch);
  void renderFadeFaces(Cell& cell, RenderBatch& renderBatch);
  void renderEdges(Cell& cell, RenderBatch& renderBatch);

public:
  /**
   * Only exposed for benchmarking.
   */
  void validate();

private:
  bool shouldDrawFaceInTransparentPass(
    const mdl::BrushNode& brushNode,
    const mdl::BrushFace& face,
    const gl::Material* material) const;
  void validateCell(Cell& cell) const;
  void validateBrushInCell(Cell& cell, const mdl::BrushNode& brushNode) const;
  void rebuildCellRenderers(Cell& cell);
  void removeCellMaterialLinks(const Cell& cell);
  void addCellMaterialLinks(const Cell& cell);
  Cell& getOrCreateCell(BrushCellCoord coord);
  void eraseCellIfEmpty(const BrushCellCoord& coord);

public:
  /**
   * Adds a brush. Calling with an already-added brush is allowed, but ignored (not
   * guaranteed to invalidate it).
   */
  void addBrush(const mdl::BrushNode& brushNode);
  /**
   * Removes a brush. Calling with an unknown brush is allowed, but ignored.
   */
  void removeBrush(const mdl::BrushNode& brushNode);

private:
  void removeBrushFromCellVbo(Cell& cell, const mdl::BrushNode& brush);

  deleteCopyAndMove(BrushRenderer);
};

} // namespace render
} // namespace tb
