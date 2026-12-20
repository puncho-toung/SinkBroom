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
#include "mdl/BezierPatch.h"
#include "mdl/Brush.h"
#include "mdl/Hit.h"
#include "mdl/HitType.h"
#include "mdl/PatchGeometryOps.h"
#include "ui/Tool.h"

#include "vm/ray.h"
#include "vm/vec.h"

#include <cstddef>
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
class Lasso;
class MapDocument;

struct BendHandleData
{
  vm::vec3d center;
  vm::vec3d normal;
  std::vector<vm::vec3d> vertices;
  mdl::BrushNode* brushNode = nullptr;
  mdl::PatchNode* patchNode = nullptr;
};

/**
 * Cantilever Bend tool for brushes and Bezier patches.
 *
 * Displays face vertex points and face handles across the selection. Dragging a face
 * bends all selected brushes/patches along a smooth cantilever arc anchored at the
 * opposite end: brushes closer to the dragged face translate the most while deforming
 * internally the least. Commits on LMB release.
 */
class BendTool : public Tool
{
public:
  static constexpr int MinSlices = 1;
  static constexpr int MaxSlices = 32;

  static const mdl::HitType::Type FaceHandleHitType;
  static const mdl::HitType::Type VertexHandleHitType;

private:
  struct KeyboardBendSession
  {
    struct OrigBrush
    {
      mdl::Node* parent = nullptr;
      mdl::Brush brush;
    };
    struct OrigPatch
    {
      mdl::Node* parent = nullptr;
      mdl::BezierPatch patch;
    };

    std::vector<OrigBrush> origBrushes;
    std::vector<OrigPatch> origPatches;
    std::vector<mdl::Node*> currentNodes;
    vm::vec3d origCenter;
    std::optional<vm::vec3d> origNormal;
    std::vector<vm::vec3d> origSelectedVertices;
    vm::vec3d cumulativeOffset{0, 0, 0};
    bool isFaceHandle = false;
  };

  MapDocument& m_document;
  int m_slices = 1;
  bool m_snapToGrid = true;
  bool m_dragging = false;
  bool m_pendingVertexDrag = false;
  bool m_applyingKeyboardBend = false;
  bool m_restorePreviewAfterMaterialChange = false;

  std::optional<BendHandleData> m_selectedFaceHandle;
  std::vector<vm::vec3d> m_selectedVertices;
  std::optional<KeyboardBendSession> m_keyboardSession;

  std::optional<mdl::BendSpec> m_activeSpec;
  vm::vec3d m_dragStartCenter;
  vm::vec3d m_dragSpineAxis;
  vm::vec3d m_dragAnchor;
  double m_dragSpanLength = 1.0;
  double m_maxCrossSectionHalf = 0.0;

  std::vector<std::pair<mdl::BrushNode*, std::vector<std::unique_ptr<mdl::BrushNode>>>>
    m_previewBrushes;
  std::vector<std::pair<mdl::PatchNode*, std::unique_ptr<mdl::PatchNode>>>
    m_previewPatches;

  std::unique_ptr<render::BrushRenderer> m_brushRenderer;
  std::unique_ptr<render::PatchRenderer> m_patchRenderer;

  NotifierConnection m_notifierConnection;

public:
  Notifier<> parametersDidChangeNotifier;

public:
  explicit BendTool(MapDocument& document);
  ~BendTool() override;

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
  bool applies() const;
  bool dragging() const;
  bool hasPreview() const;

  int slices() const;
  void setSlices(int slices);

  bool snapToGrid() const;
  void setSnapToGrid(bool snapToGrid);

  const std::optional<mdl::BendSpec>& activeSpec() const;

  std::optional<mdl::Hit> pickFaceHandle(
    const vm::ray3d& pickRay, const gl::Camera& camera, double handleRadius) const;
  void pickHandles(
    const vm::ray3d& pickRay,
    const gl::Camera& camera,
    double handleRadius,
    mdl::PickResult& pickResult) const;

  bool hasSelectedHandle() const;
  const std::vector<vm::vec3d>& selectedVertices() const;
  const std::optional<BendHandleData>& selectedFaceHandle() const;

  void selectFaceHandle(const BendHandleData& data);
  void selectVertexHandle(const vm::vec3d& position, bool additive);
  void selectVerticesInLasso(const Lasso& lasso, bool additive);
  void deselectAllHandles();

  bool moveSelectedHandle(const vm::vec3d& delta);

  bool beginBend(const vm::vec3d& faceCenter, const vm::vec3d& faceNormal);
  bool beginBendFromSelectedVertices();
  void updateBend(const vm::vec3d& currentHandlePosition);
  bool commitBend();
  void cancelBend();
  bool cancel();

  void render(
    render::RenderContext& renderContext,
    render::RenderBatch& renderBatch,
    const mdl::PickResult& pickResult) const;

private:
  bool initBendAxis(const vm::vec3d& center, const vm::vec3d& normal);
  void updatePreview();
  void clearPreview();
  void connectObservers();
  void documentWasLoaded();
  void documentDidChange();
  void selectionDidChange(const mdl::SelectionChange& selectionChange);
  void nodesDidChange(const std::vector<mdl::Node*>& nodes);
  void nodesWillBeRemoved(const std::vector<mdl::Node*>& nodes);
  void nodeStateDidChange(const std::vector<mdl::Node*>& nodes);
  void editorContextDidChange();
  void materialCollectionsWillChange();
  void materialCollectionsDidChange();
  void gridDidChange();
};

} // namespace ui
} // namespace tb
