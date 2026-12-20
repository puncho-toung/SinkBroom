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

#include "base/Notifier.h"
#include "base/NotifierConnection.h"
#include "mdl/Hit.h"
#include "mdl/HitType.h"
#include "mdl/NodeTree.h"
#include "mdl/PatchGeometryOps.h"
#include "ui/Tool.h"

#include "vm/bbox.h"
#include "vm/ray.h"
#include "vm/segment.h"
#include "vm/vec.h"

#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace tb
{
namespace gl
{
class Camera;
}

namespace mdl
{
class BrushNode;
class Grid;
class Node;
class PatchNode;
class PickResult;
struct SelectionChange;
} // namespace mdl

namespace render
{
class BrushRenderer;
class PatchRenderer;
class RenderBatch;
class RenderContext;
} // namespace render

namespace ui
{
class MapDocument;

struct BevelBrushEdge
{
  mdl::BrushNode* brushNode = nullptr;
  vm::segment3d segment;
};

struct BevelPatchEdge
{
  mdl::PatchNode* patchNode = nullptr;
  mdl::PatchEdgeSide side = mdl::PatchEdgeSide::Top;
};

struct BevelAllSummary
{
  size_t brushCount = 0u;
  size_t beveledCount = 0u;
  size_t clampedCount = 0u;
  size_t skippedCount = 0u;
  std::string message;
};

/**
 * Bevel / Rounding tool for brushes and Bezier patches.
 *
 * Drag any brush edge or patch outer edge across an adjacent face to pull the bevel
 * interactively; steps scale automatically with arc length and can be nudged with the
 * mouse wheel during the drag. Changes stay in preview until LMB release (Esc cancels).
 * Segments and Radius hold the preloaded preset for Shift+Click quick-apply on a single
 * edge or "Bevel All Edges" across selected brushes.
 */
class BevelTool : public Tool
{
public:
  static constexpr int MinSegments = 1;
  static constexpr int MaxSegments = 16;
  static constexpr double DefaultRadius = 8.0;

  static const mdl::HitType::Type BrushEdgeHitType;
  static const mdl::HitType::Type PatchEdgeHitType;

private:
  MapDocument& m_document;
  int m_segments = 1;
  double m_radius = DefaultRadius;
  bool m_snapToGrid = true;
  bool m_dragging = false;
  int m_dragSegments = MinSegments;
  double m_dragRadius = 0.0;
  int m_previewSegments = MinSegments;
  double m_previewRadius = 0.0;
  bool m_previewFailed = false;
  bool m_hasPreviewCacheKey = false;
  int m_cachedPreviewSegments = MinSegments;
  double m_cachedPreviewRadius = 0.0;
  bool m_cachedPreviewSnap = true;
  double m_cachedPreviewGridStep = 0.0;
  size_t m_previewRevision = 0u;
  BevelAllSummary m_lastBevelAllSummary;

  std::vector<BevelBrushEdge> m_selectedBrushEdges;
  std::vector<BevelPatchEdge> m_selectedPatchEdges;
  mutable std::unordered_map<const mdl::PatchNode*, std::vector<mdl::PatchOuterEdgeInfo>>
    m_patchOuterEdgeCache;
  mutable std::optional<mdl::DynamicAabbTree<double, mdl::PatchNode*>> m_selectedPatchTree;

  std::unique_ptr<render::BrushRenderer> m_brushRenderer;
  std::unique_ptr<render::PatchRenderer> m_patchRenderer;
  std::unique_ptr<render::BrushRenderer> m_peerBrushRenderer;
  std::unique_ptr<render::PatchRenderer> m_peerPatchRenderer;
  bool m_hasPeerBrushes = false;
  bool m_hasPeerPatches = false;
  bool m_restorePreviewAfterMaterialChange = false;

  std::vector<std::pair<mdl::BrushNode*, std::unique_ptr<mdl::BrushNode>>>
    m_previewBrushes;
  std::vector<std::pair<mdl::PatchNode*, std::unique_ptr<mdl::PatchNode>>>
    m_previewPatches;

  NotifierConnection m_notifierConnection;

public:
  Notifier<> parametersDidChangeNotifier;
  Notifier<> selectionDidChangeNotifier;

public:
  explicit BevelTool(MapDocument& document);
  ~BevelTool() override;

  bool doActivate() override;
  bool doDeactivate() override;
  ToolInteractionPolicy interactionPolicy() const override
  {
    return ToolInteractionPolicy{
      EmptySpaceClickPolicy::NoOpKeepArmed,
      EmptySpaceDragPolicy::ComponentLassoWhenSelected,
      true,
      false};
  }

  const MapDocument& document() const { return m_document; }
  const mdl::Grid& grid() const;
  double gridStep() const;
  bool applies() const;

  int segments() const;
  void setSegments(int segments);

  double radius() const;
  void setRadius(double radius);

  bool snapToGrid() const;
  void setSnapToGrid(bool snapToGrid);

  bool dragging() const;
  int dragSegments() const;
  double dragRadius() const;
  int activeSegments() const;
  double activeRadius() const;
  int previewSegments() const;
  double previewRadius() const;
  bool previewFailed() const;
  size_t previewRevision() const;
  bool hasUnlockedSelectedBrushes() const;
  const BevelAllSummary& lastBevelAllSummary() const;
  bool hasSelectedEdges() const;
  size_t selectedEdgeCount() const;
  const std::vector<BevelBrushEdge>& selectedBrushEdges() const;
  const std::vector<BevelPatchEdge>& selectedPatchEdges() const;

  bool isEdgeSelected(mdl::BrushNode* brushNode, const vm::segment3d& segment) const;
  bool isPatchEdgeSelected(mdl::PatchNode* patchNode, mdl::PatchEdgeSide side) const;

  void selectEdge(mdl::BrushNode* brushNode, const vm::segment3d& segment, bool toggle);
  void selectPatchEdge(
    mdl::PatchNode* patchNode, mdl::PatchEdgeSide side, bool toggle);
  void selectEdges(
    const std::vector<BevelBrushEdge>& brushEdges,
    const std::vector<BevelPatchEdge>& patchEdges,
    bool add);
  void clearSelection();

  std::optional<mdl::Hit> pickEdge(
    const vm::ray3d& pickRay, const gl::Camera& camera, double handleRadius) const;

  void beginDrag(int initialSegments = MinSegments, double initialRadius = 0.0);
  void updateDrag(int segments, double radius);
  bool endDrag();
  void cancelDrag();

  bool applyPreloadedBevelToEdge(const BevelBrushEdge& edge);
  bool applyPreloadedBevelToPatchEdge(const BevelPatchEdge& edge);
  bool bevelAllEdges();

  bool applyBevel();
  bool cancel();

  bool hasPreview() const;
  bool hideOriginalSelectionForPreview() const;
  void updatePreview();
  void clearPreview();

  void render(
    render::RenderContext& renderContext,
    render::RenderBatch& renderBatch,
    const mdl::PickResult& pickResult) const;

private:
  bool commitPreview();
  const std::vector<mdl::PatchOuterEdgeInfo>& cachedPatchOuterEdges(
    const mdl::PatchNode& patchNode) const;
  void connectObservers();
  void documentWasLoaded();
  void selectionDidChange(const mdl::SelectionChange& selectionChange);
  void nodesWillBeRemoved(const std::vector<mdl::Node*>& nodes);
  void nodesDidChange(const std::vector<mdl::Node*>& nodes);
  void nodeStateDidChange(const std::vector<mdl::Node*>& nodes);
  void editorContextDidChange();
  void materialCollectionsWillChange();
  void materialCollectionsDidChange();
  void gridDidChange();
  void pruneInvalidSelections();
};

} // namespace ui
} // namespace tb
