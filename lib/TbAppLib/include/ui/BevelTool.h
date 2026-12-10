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
#include "mdl/PatchGeometryOps.h"
#include "ui/Tool.h"

#include "vm/ray.h"
#include "vm/segment.h"
#include "vm/vec.h"

#include <memory>
#include <optional>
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

/**
 * Bevel / Rounding tool for brushes and Bezier patches.
 *
 * Select one or more brush edges or patch outer edges, then hold LMB and drag:
 * - Right / Left adjusts bevel segment count (1..16)
 * - Up / Down adjusts bevel radius
 * Changes remain in preview until LMB release (deferred commit). Esc cancels cleanly.
 */
class BevelTool : public Tool
{
public:
  static constexpr int MinSegments = 1;
  static constexpr int MaxSegments = 16;

  static const mdl::HitType::Type BrushEdgeHitType;
  static const mdl::HitType::Type PatchEdgeHitType;

private:
  MapDocument& m_document;
  int m_segments = 1;
  double m_radius = 0.0;
  bool m_snapToGrid = true;
  bool m_dragging = false;

  std::vector<BevelBrushEdge> m_selectedBrushEdges;
  std::vector<BevelPatchEdge> m_selectedPatchEdges;

  std::unique_ptr<render::BrushRenderer> m_brushRenderer;
  std::unique_ptr<render::PatchRenderer> m_patchRenderer;
  std::unique_ptr<render::BrushRenderer> m_peerBrushRenderer;
  std::unique_ptr<render::PatchRenderer> m_peerPatchRenderer;
  bool m_hasPeerBrushes = false;
  bool m_hasPeerPatches = false;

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

  void beginDrag();
  void updateDrag(int segments, double radius);
  bool endDrag();
  void cancelDrag();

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
  void connectObservers();
  void documentWasLoaded();
  void selectionDidChange(const mdl::SelectionChange& selectionChange);
  void nodesWillBeRemoved(const std::vector<mdl::Node*>& nodes);
  void pruneInvalidSelections();
};

} // namespace ui
} // namespace tb
