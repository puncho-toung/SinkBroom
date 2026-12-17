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

#include "ui/InsetToolController.h"

#include "base/PreferenceManager.h"
#include "gl/Camera.h"
#include "mdl/Brush.h"
#include "mdl/BrushFace.h"
#include "mdl/BrushFaceHandle.h"
#include "mdl/BrushNode.h"
#include "mdl/EditorContext.h"
#include "mdl/Grid.h"
#include "mdl/Hit.h"
#include "mdl/HitAdapter.h"
#include "mdl/HitFilter.h"
#include "mdl/Map.h"
#include "mdl/ModelUtils.h"
#include "mdl/Node.h"
#include "mdl/PatchNode.h"
#include "mdl/PickResult.h"
#include "mdl/Polyhedron3.h"
#include "prefs/Preferences.h"
#include "ui/HandleDragTracker.h"
#include "ui/InputState.h"
#include "ui/InsetTool.h"
#include "ui/MapDocument.h"

#include "kd/ranges/concat_view.h"
#include "kd/ranges/to.h"
#include "kd/vector_utils.h"

#include "vm/bbox.h"
#include "vm/intersection.h"
#include "vm/line.h"
#include "vm/plane.h"
#include "vm/scalar.h"
#include "vm/vec.h"
#include "vm/vec_ext.h"

#include <algorithm>
#include <cmath>
#include <optional>

namespace tb::ui
{
namespace
{

vm::plane3d defaultWorkingPlane2D(
  const InsetTool& tool, const MapDocument& document, const gl::Camera& camera)
{
  const vm::vec3d normal{vm::get_abs_max_component_axis(camera.direction())};
  if (!tool.polyhedron().empty())
  {
    return vm::plane3d{tool.polyhedron().vertices().front()->position(), normal};
  }
  const vm::vec3d anchor = document.map().selectionBounds()
                             ? document.map().selectionBounds()->center()
                             : vm::vec3d{0, 0, 0};
  const vm::vec3d snappedAnchor =
    tool.snapToGrid() ? tool.grid().snap(anchor) : anchor;
  return vm::plane3d{snappedAnchor, normal};
}

const mdl::Hit& frontmostSelectableNodeHit(
  const InputState& inputState, const mdl::EditorContext& editorContext)
{
  using namespace mdl::HitFilters;
  const mdl::HitFilter isSelectable = [&](const mdl::Hit& hit) {
    if (const auto faceHandle = mdl::hitToFaceHandle(hit))
    {
      if (!editorContext.selectable(*faceHandle->node(), faceHandle->face()))
      {
        return false;
      }
    }
    if (const auto* node = mdl::hitToNode(hit))
    {
      return editorContext.selectable(*mdl::findOutermostClosedGroupOrNode(node));
    }
    return false;
  };
  return inputState.pickResult().first(type(mdl::nodeHitType()) && isSelectable);
}

bool isDrawableSelectedGeometryHit(
  const mdl::Hit& hit, const mdl::EditorContext& editorContext)
{
  if (!hit.isMatch())
  {
    return false;
  }

  if (const auto faceHandle = mdl::hitToFaceHandle(hit))
  {
    const auto* brushNode = faceHandle->node();
    return brushNode != nullptr && brushNode->selected() && !brushNode->locked()
           && editorContext.visible(*brushNode)
           && mdl::findOutermostClosedGroup(brushNode) == nullptr;
  }

  if (hit.hasType(mdl::PatchNode::PatchHitType))
  {
    const auto* patchNode = hit.target<mdl::PatchNode*>();
    return patchNode != nullptr && patchNode->selected() && !patchNode->locked()
           && editorContext.visible(*patchNode)
           && mdl::findOutermostClosedGroup(patchNode) == nullptr;
  }

  return false;
}

bool hitsInsetVolume(const InputState& inputState)
{
  using namespace mdl::HitFilters;
  return inputState.pickResult()
    .first(type(
      InsetTool::VolumeVertexHitType | InsetTool::VolumeEdgeHitType
      | InsetTool::VolumeFaceHitType))
    .isMatch();
}

class DrawInsetFaceDelegate : public HandleDragTrackerDelegate
{
private:
  InsetTool& m_tool;
  vm::plane3d m_plane;
  bool m_pickBrushSurface;
  const mdl::Polyhedron3 m_oldPolyhedron;
  const std::optional<mdl::BrushFaceHandle> m_oldTrimFace;

public:
  DrawInsetFaceDelegate(
    InsetTool& tool, const vm::plane3d& plane, const bool pickBrushSurface)
    : m_tool{tool}
    , m_plane{plane}
    , m_pickBrushSurface{pickBrushSurface}
    , m_oldPolyhedron{tool.polyhedron()}
    , m_oldTrimFace{tool.trimFaceHandle()}
  {
  }

  HandlePositionProposer start(
    const InputState&,
    const vm::vec3d& initialHandlePosition,
    const vm::vec3d& handleOffset) override
  {
    using namespace mdl::HitFilters;

    if (m_tool.hasTrimFace())
    {
      m_tool.setTrimFace(std::nullopt);
    }

    m_tool.setDragging(true);
    updatePolyhedron(initialHandlePosition, initialHandlePosition);

    if (m_pickBrushSurface)
    {
      return makeHandlePositionProposer(
        makeSurfaceHandlePicker(type(mdl::BrushNode::BrushHitType), handleOffset),
        makeIdentityHandleSnapper());
    }

    return makeHandlePositionProposer(
      makePlaneHandlePicker(m_plane, handleOffset), makeIdentityHandleSnapper());
  }

  DragStatus update(
    const InputState&,
    const DragState& dragState,
    const vm::vec3d& proposedHandlePosition) override
  {
    updatePolyhedron(dragState.initialHandlePosition, proposedHandlePosition);
    return DragStatus::Continue;
  }

  void end(const InputState&, const DragState&) override
  {
    m_tool.setDragging(false);
    m_tool.commitPolyhedronChange(
      m_oldPolyhedron, m_tool.polyhedron(), "Draw Inset Face");
  }

  void cancel(const DragState&) override
  {
    m_tool.setDragging(false);
    m_tool.updatePolyhedron(m_oldPolyhedron);
    if (m_oldTrimFace)
    {
      m_tool.setTrimFace(m_oldTrimFace);
    }
  }

private:
  void updatePolyhedron(
    const vm::vec3d& initialHandlePosition, const vm::vec3d& currentHandlePosition)
  {
    const auto& grid = m_tool.grid();
    const auto axis = vm::find_abs_max_component(m_plane.normal);
    const auto swizzledPlane =
      vm::plane3d{vm::swizzle(m_plane.anchor(), axis), vm::swizzle(m_plane.normal, axis)};

    const vm::vec3d minRaw = vm::min(initialHandlePosition, currentHandlePosition);
    const vm::vec3d maxRaw = vm::max(initialHandlePosition, currentHandlePosition);
    const auto theMin = vm::swizzle(
      m_tool.snapToGrid() ? grid.snapDown(minRaw) : minRaw, axis);
    const auto theMax = vm::swizzle(
      m_tool.snapToGrid() ? grid.snapUp(maxRaw) : maxRaw, axis);

    const auto topLeft2 = vm::vec2d{theMin.x(), theMin.y()};
    const auto topRight2 = vm::vec2d{theMax.x(), theMin.y()};
    const auto bottomLeft2 = vm::vec2d{theMin.x(), theMax.y()};
    const auto bottomRight2 = vm::vec2d{theMax.x(), theMax.y()};

    const auto newVertices = std::vector<vm::vec3d>{
      vm::unswizzle(vm::vec3d{topLeft2, swizzledPlane.zAt(topLeft2)}, axis),
      vm::unswizzle(vm::vec3d{topRight2, swizzledPlane.zAt(topRight2)}, axis),
      vm::unswizzle(vm::vec3d{bottomLeft2, swizzledPlane.zAt(bottomLeft2)}, axis),
      vm::unswizzle(vm::vec3d{bottomRight2, swizzledPlane.zAt(bottomRight2)}, axis)};

    m_tool.updatePolyhedron(mdl::Polyhedron3{
      kdl::views::concat(newVertices, m_oldPolyhedron.vertexPositions())
      | kdl::ranges::to<std::vector>()});
  }
};

class ExtrudeInsetPolygonDelegate : public HandleDragTrackerDelegate
{
private:
  InsetTool& m_tool;
  vm::vec3d m_dragDir;
  const mdl::Polyhedron3 m_oldPolyhedron;

public:
  ExtrudeInsetPolygonDelegate(InsetTool& tool, const vm::vec3d& dragDir)
    : m_tool{tool}
    , m_dragDir{dragDir}
    , m_oldPolyhedron{tool.polyhedron()}
  {
  }

  HandlePositionProposer start(
    const InputState&,
    const vm::vec3d& initialHandlePosition,
    const vm::vec3d& handleOffset) override
  {
    m_tool.setDragging(true);
    const auto line = vm::line3d{initialHandlePosition, m_dragDir};
    return makeHandlePositionProposer(
      makeLineHandlePicker(line, handleOffset),
      m_tool.snapToGrid()
        ? DragHandleSnapper{makeRelativeLineHandleSnapper(m_tool.grid(), line)}
        : DragHandleSnapper{makeIdentityHandleSnapper()});
  }

  DragStatus update(
    const InputState&,
    const DragState& dragState,
    const vm::vec3d& proposedHandlePosition) override
  {
    const auto delta = proposedHandlePosition - dragState.initialHandlePosition;
    const auto* face = m_oldPolyhedron.faces().front();
    const auto points = face->vertexPositions() + delta;

    m_tool.updatePolyhedron(mdl::Polyhedron3{
      kdl::views::concat(points, m_oldPolyhedron.vertexPositions())
      | kdl::ranges::to<std::vector>()});

    return DragStatus::Continue;
  }

  void end(const InputState&, const DragState&) override
  {
    m_tool.setDragging(false);
    m_tool.promotePolyhedronToVolume(m_oldPolyhedron, "Extrude Inset Volume");
  }

  void cancel(const DragState&) override
  {
    m_tool.setDragging(false);
    m_tool.updatePolyhedron(m_oldPolyhedron);
  }
};

class EditVolumeVertexDelegate : public HandleDragTrackerDelegate
{
private:
  InsetTool& m_tool;
  mdl::Brush m_baseBrush;
  vm::vec3d m_vertexPos;

public:
  EditVolumeVertexDelegate(InsetTool& tool, mdl::Brush baseBrush, const vm::vec3d& vPos)
    : m_tool{tool}
    , m_baseBrush{std::move(baseBrush)}
    , m_vertexPos{vPos}
  {
  }

  HandlePositionProposer start(
    const InputState& inputState,
    const vm::vec3d& initialHandlePosition,
    const vm::vec3d& handleOffset) override
  {
    m_tool.setDragging(true);
    const vm::plane3d dragPlane{
      initialHandlePosition, vm::vec3d{inputState.camera().direction()}};
    return makeHandlePositionProposer(
      makePlaneHandlePicker(dragPlane, handleOffset),
      m_tool.snapToGrid()
        ? DragHandleSnapper{makeRelativeHandleSnapper(m_tool.grid())}
        : DragHandleSnapper{makeIdentityHandleSnapper()});
  }

  DragStatus update(
    const InputState&,
    const DragState& dragState,
    const vm::vec3d& proposedHandlePosition) override
  {
    const vm::vec3d delta = proposedHandlePosition - dragState.initialHandlePosition;
    return m_tool.moveVolumeVertex(m_vertexPos, delta, m_baseBrush) ? DragStatus::Continue
                                                                    : DragStatus::Deny;
  }

  void end(const InputState&, const DragState&) override
  {
    m_tool.setDragging(false);
    m_tool.recordVolumeEdit(m_baseBrush, "Move Inset Vertex");
  }

  void cancel(const DragState&) override
  {
    m_tool.setDragging(false);
    m_tool.setVolumeBrush(m_baseBrush);
  }
};

class EditVolumeEdgeDelegate : public HandleDragTrackerDelegate
{
private:
  InsetTool& m_tool;
  mdl::Brush m_baseBrush;
  vm::segment3d m_edgeSeg;

public:
  EditVolumeEdgeDelegate(InsetTool& tool, mdl::Brush baseBrush, const vm::segment3d& seg)
    : m_tool{tool}
    , m_baseBrush{std::move(baseBrush)}
    , m_edgeSeg{seg}
  {
  }

  HandlePositionProposer start(
    const InputState& inputState,
    const vm::vec3d& initialHandlePosition,
    const vm::vec3d& handleOffset) override
  {
    m_tool.setDragging(true);
    const vm::plane3d dragPlane{
      initialHandlePosition, vm::vec3d{inputState.camera().direction()}};
    return makeHandlePositionProposer(
      makePlaneHandlePicker(dragPlane, handleOffset),
      m_tool.snapToGrid()
        ? DragHandleSnapper{makeRelativeHandleSnapper(m_tool.grid())}
        : DragHandleSnapper{makeIdentityHandleSnapper()});
  }

  DragStatus update(
    const InputState&,
    const DragState& dragState,
    const vm::vec3d& proposedHandlePosition) override
  {
    const vm::vec3d delta = proposedHandlePosition - dragState.initialHandlePosition;
    return m_tool.moveVolumeEdge(m_edgeSeg, delta, m_baseBrush) ? DragStatus::Continue
                                                                  : DragStatus::Deny;
  }

  void end(const InputState&, const DragState&) override
  {
    m_tool.setDragging(false);
    m_tool.recordVolumeEdit(m_baseBrush, "Move Inset Edge");
  }

  void cancel(const DragState&) override
  {
    m_tool.setDragging(false);
    m_tool.setVolumeBrush(m_baseBrush);
  }
};

class ExtrudeVolumeFaceDelegate : public HandleDragTrackerDelegate
{
private:
  InsetTool& m_tool;
  mdl::Brush m_baseBrush;
  InsetVolumeFaceHit m_faceHit;

public:
  ExtrudeVolumeFaceDelegate(
    InsetTool& tool, mdl::Brush baseBrush, const InsetVolumeFaceHit& faceHit)
    : m_tool{tool}
    , m_baseBrush{std::move(baseBrush)}
    , m_faceHit{faceHit}
  {
  }

  HandlePositionProposer start(
    const InputState&,
    const vm::vec3d& initialHandlePosition,
    const vm::vec3d& handleOffset) override
  {
    m_tool.setDragging(true);
    const vm::line3d line{initialHandlePosition, m_faceHit.normal};
    return makeHandlePositionProposer(
      makeLineHandlePicker(line, handleOffset),
      m_tool.snapToGrid()
        ? DragHandleSnapper{makeRelativeLineHandleSnapper(m_tool.grid(), line)}
        : DragHandleSnapper{makeIdentityHandleSnapper()});
  }

  DragStatus update(
    const InputState&,
    const DragState& dragState,
    const vm::vec3d& proposedHandlePosition) override
  {
    const vm::vec3d rawDelta = proposedHandlePosition - dragState.initialHandlePosition;
    const double proj = vm::dot(rawDelta, m_faceHit.normal);
    const vm::vec3d normalDelta = m_faceHit.normal * proj;
    return m_tool.extrudeVolumeFace(m_faceHit.faceIndex, normalDelta, m_baseBrush)
             ? DragStatus::Continue
             : DragStatus::Deny;
  }

  void end(const InputState&, const DragState&) override
  {
    m_tool.setDragging(false);
    m_tool.recordVolumeEdit(m_baseBrush, "Extrude Inset Face");
  }

  void cancel(const DragState&) override
  {
    m_tool.setDragging(false);
    m_tool.setVolumeBrush(m_baseBrush);
  }
};

class MoveVolumeDelegate : public HandleDragTrackerDelegate
{
private:
  InsetTool& m_tool;
  mdl::Brush m_baseBrush;

public:
  MoveVolumeDelegate(InsetTool& tool, mdl::Brush baseBrush)
    : m_tool{tool}
    , m_baseBrush{std::move(baseBrush)}
  {
  }

  HandlePositionProposer start(
    const InputState& inputState,
    const vm::vec3d& initialHandlePosition,
    const vm::vec3d& handleOffset) override
  {
    m_tool.setDragging(true);
    const vm::plane3d dragPlane{
      initialHandlePosition, vm::vec3d{inputState.camera().direction()}};
    return makeHandlePositionProposer(
      makePlaneHandlePicker(dragPlane, handleOffset),
      m_tool.snapToGrid()
        ? DragHandleSnapper{makeRelativeHandleSnapper(m_tool.grid())}
        : DragHandleSnapper{makeIdentityHandleSnapper()});
  }

  DragStatus update(
    const InputState&,
    const DragState& dragState,
    const vm::vec3d& proposedHandlePosition) override
  {
    const vm::vec3d delta = proposedHandlePosition - dragState.initialHandlePosition;
    mdl::Brush candidate = m_baseBrush;
    const auto res =
      candidate.transform(m_tool.worldBounds(), vm::translation_matrix(delta), false);
    if (!res.is_success())
    {
      return DragStatus::Deny;
    }
    m_tool.setVolumeBrush(std::move(candidate));
    return DragStatus::Continue;
  }

  void end(const InputState&, const DragState&) override
  {
    m_tool.setDragging(false);
    m_tool.recordVolumeEdit(m_baseBrush, "Move Inset Volume");
  }

  void cancel(const DragState&) override
  {
    m_tool.setDragging(false);
    m_tool.setVolumeBrush(m_baseBrush);
  }
};

} // namespace

InsetToolController::InsetToolController(InsetTool& tool, MapDocument& document)
  : m_tool{tool}
  , m_document{document}
{
}

InsetToolController::~InsetToolController() = default;

Tool& InsetToolController::tool()
{
  return m_tool;
}

const Tool& InsetToolController::tool() const
{
  return m_tool;
}

void InsetToolController::pick(const InputState& inputState, mdl::PickResult& pickResult)
{
  if (m_tool.hasVolume())
  {
    if (const auto hit = m_tool.pickVolume(
          inputState.pickRay(),
          inputState.camera(),
          static_cast<double>(pref(Preferences::HandleRadius))))
    {
      pickResult.addHit(*hit);
    }
  }
}

bool InsetToolController::mouseClick(const InputState& inputState)
{
  if (!inputState.mouseButtonsPressed(MouseButtons::Left))
  {
    return false;
  }

  // Protect an active 3D volume from Shift+Click, Alt+Click, or plain click piercing through
  if (
    m_tool.hasVolume() && hitsInsetVolume(inputState)
    && !inputState.modifierKeysPressed(ModifierKeys::CtrlCmd))
  {
    return true;
  }

  // Shift+Left click on a brush face selects/toggles it as the Auto-Trim target
  if (inputState.modifierKeysPressed(ModifierKeys::Shift))
  {
    // Never silently destroy an active 3D subtraction volume on an off-volume Shift+Click
    if (m_tool.hasVolume())
    {
      return true;
    }

    const auto& editorContext = m_document.map().editorContext();
    const auto& frontHit = frontmostSelectableNodeHit(inputState, editorContext);
    if (const auto faceHandle = mdl::hitToFaceHandle(frontHit))
    {
      const auto* node = faceHandle->node();
      if (node != nullptr && mdl::findOutermostClosedGroup(node) == nullptr)
      {
        if (m_tool.trimFaceHandle() == faceHandle)
        {
          m_tool.setTrimFace(std::nullopt);
        }
        else
        {
          m_tool.clearVolume();
          m_tool.setTrimFace(*faceHandle);
        }
        return true;
      }
    }

    if (m_tool.hasTrimFace())
    {
      m_tool.setTrimFace(std::nullopt);
    }
    // Always consume Shift+click so SelectionTool never switches selection to faces.
    return true;
  }

  if (!inputState.modifierKeysPressed(ModifierKeys::None))
  {
    return false;
  }

  if (m_tool.hasVolume())
  {
    return hitsInsetVolume(inputState);
  }

  if (const auto pt = pickDrawPoint(inputState))
  {
    if (m_tool.hasTrimFace())
    {
      m_tool.setTrimFace(std::nullopt);
    }
    const auto oldPoly = m_tool.polyhedron();
    m_tool.commitPolyhedronChange(
      oldPoly,
      mdl::Polyhedron3{kdl::vec_push_back(oldPoly.vertexPositions(), *pt)},
      "Add Inset Vertex");
    return true;
  }

  if (m_tool.hasDrawingShape())
  {
    m_tool.clearVolume();
    return true;
  }

  if (m_tool.hasTrimFace())
  {
    m_tool.setTrimFace(std::nullopt);
    return true;
  }

  return false;
}

bool InsetToolController::mouseDoubleClick(const InputState& inputState)
{
  if (!inputState.mouseButtonsPressed(MouseButtons::Left))
  {
    return false;
  }

  if (
    m_tool.hasVolume() && hitsInsetVolume(inputState)
    && !inputState.modifierKeysPressed(ModifierKeys::CtrlCmd))
  {
    return true;
  }

  if (inputState.modifierKeysPressed(ModifierKeys::Shift))
  {
    return mouseClick(inputState);
  }

  if (!inputState.modifierKeysPressed(ModifierKeys::None))
  {
    return false;
  }

  if (m_tool.hasVolume())
  {
    return hitsInsetVolume(inputState);
  }

  const auto& editorContext = m_document.map().editorContext();
  const auto& frontHit = frontmostSelectableNodeHit(inputState, editorContext);
  if (isDrawableSelectedGeometryHit(frontHit, editorContext))
  {
    if (const auto faceHandle = mdl::hitToFaceHandle(frontHit))
    {
      if (m_tool.hasTrimFace())
      {
        m_tool.setTrimFace(std::nullopt);
      }
      const auto& face = faceHandle->face();
      const auto oldPoly = m_tool.polyhedron();
      m_tool.commitPolyhedronChange(
        oldPoly,
        mdl::Polyhedron3{
          kdl::views::concat(face.vertexPositions(), oldPoly.vertexPositions())
          | kdl::ranges::to<std::vector>()},
        "Add Inset Face");
    }
    return true;
  }

  return false;
}

bool InsetToolController::consumeMouseScroll(const InputState& inputState)
{
  if (
    !m_tool.active() || m_tool.dragging() || !m_tool.hasTrimFace()
    || !hasScrollInput(inputState))
  {
    return false;
  }

  if (inputState.modifierKeysPressed(ModifierKeys::None))
  {
    const int delta = m_scrollAccumulator.consume(inputState);
    if (delta != 0)
    {
      const double step = std::max(1.0, m_tool.grid().actualSize());
      m_tool.setTrimWidth(
        std::clamp(m_tool.trimWidth() + static_cast<double>(delta) * step, 1.0, 1024.0));
    }
    return true;
  }

  if (inputState.modifierKeysPressed(ModifierKeys::Shift))
  {
    if (m_tool.trimFullDepth())
    {
      return false;
    }

    const int delta = m_scrollAccumulator.consume(inputState);
    if (delta != 0)
    {
      const double step = std::max(1.0, m_tool.grid().actualSize());
      m_tool.setTrimDepth(
        std::clamp(m_tool.trimDepth() + static_cast<double>(delta) * step, 1.0, 1024.0));
    }
    return true;
  }

  return false;
}

std::unique_ptr<GestureTracker> InsetToolController::acceptMouseDrag(
  const InputState& inputState)
{
  if (!inputState.mouseButtonsPressed(MouseButtons::Left))
  {
    return nullptr;
  }

  // Volume keeps tool attention: only handle drags on its vertices, edges, or faces
  if (m_tool.hasVolume() && m_tool.volumeBrush())
  {
    using namespace mdl::HitFilters;
    const auto& hit = inputState.pickResult().first(type(
      InsetTool::VolumeVertexHitType | InsetTool::VolumeEdgeHitType
      | InsetTool::VolumeFaceHitType));

    if (!hit.isMatch())
    {
      return nullptr;
    }

    if (inputState.modifierKeysPressed(ModifierKeys::Alt))
    {
      return createHandleDragTracker(
        MoveVolumeDelegate{m_tool, *m_tool.volumeBrush()},
        inputState,
        hit.hitPoint(),
        hit.hitPoint());
    }

    if (hit.hasType(InsetTool::VolumeFaceHitType)
        && (inputState.modifierKeysPressed(ModifierKeys::None)
            || inputState.modifierKeysPressed(ModifierKeys::Shift)))
    {
      const auto faceHit = hit.target<InsetVolumeFaceHit>();
      return createHandleDragTracker(
        ExtrudeVolumeFaceDelegate{m_tool, *m_tool.volumeBrush(), faceHit},
        inputState,
        faceHit.center,
        hit.hitPoint());
    }

    if (inputState.modifierKeysPressed(ModifierKeys::None))
    {
      if (hit.hasType(InsetTool::VolumeVertexHitType))
      {
        const auto vPos = hit.target<vm::vec3d>();
        return createHandleDragTracker(
          EditVolumeVertexDelegate{m_tool, *m_tool.volumeBrush(), vPos},
          inputState,
          vPos,
          hit.hitPoint());
      }
      if (hit.hasType(InsetTool::VolumeEdgeHitType))
      {
        const auto seg = hit.target<vm::segment3d>();
        return createHandleDragTracker(
          EditVolumeEdgeDelegate{m_tool, *m_tool.volumeBrush(), seg},
          inputState,
          seg.center(),
          hit.hitPoint());
      }
    }

    return nullptr;
  }

  if (
    inputState.modifierKeysPressed(ModifierKeys::Shift)
    && m_tool.polyhedron().polygon())
  {
    return acceptExtrudePolygonDrag(inputState);
  }

  if (inputState.modifierKeysPressed(ModifierKeys::None))
  {
    return acceptDrawFaceDrag(inputState);
  }

  return nullptr;
}

void InsetToolController::render(
  const InputState& inputState,
  render::RenderContext& renderContext,
  render::RenderBatch& renderBatch)
{
  m_tool.render(
    renderContext,
    renderBatch,
    inputState.pickResult(),
    inputState.pickRay(),
    inputState.modifierKeysDown(ModifierKeys::Shift));
}

bool InsetToolController::cancel()
{
  return m_tool.cancel();
}

InsetToolController2D::InsetToolController2D(InsetTool& tool, MapDocument& document)
  : InsetToolController{tool, document}
{
}

std::optional<vm::vec3d> InsetToolController2D::pickDrawPoint(
  const InputState& inputState) const
{
  const auto& editorContext = m_document.map().editorContext();
  const auto& frontHit = frontmostSelectableNodeHit(inputState, editorContext);
  if (!isDrawableSelectedGeometryHit(frontHit, editorContext))
  {
    return std::nullopt;
  }

  const vm::plane3d plane = defaultWorkingPlane2D(m_tool, m_document, inputState.camera());
  const auto t = vm::intersect_ray_plane(inputState.pickRay(), plane);
  if (!t)
  {
    return std::nullopt;
  }
  const vm::vec3d pt = vm::point_at_distance(inputState.pickRay(), *t);
  return m_tool.snapToGrid() ? m_tool.grid().snap(pt, plane) : pt;
}

std::unique_ptr<GestureTracker> InsetToolController2D::acceptDrawFaceDrag(
  const InputState& inputState)
{
  const auto& editorContext = m_document.map().editorContext();
  const auto& frontHit = frontmostSelectableNodeHit(inputState, editorContext);
  if (!isDrawableSelectedGeometryHit(frontHit, editorContext))
  {
    return nullptr;
  }

  const vm::plane3d plane = defaultWorkingPlane2D(m_tool, m_document, inputState.camera());
  const auto t = vm::intersect_ray_plane(inputState.pickRay(), plane);
  const vm::vec3d startPt =
    t ? vm::point_at_distance(inputState.pickRay(), *t)
      : inputState.defaultPointUnderMouse();

  return createHandleDragTracker(
    DrawInsetFaceDelegate{m_tool, plane, false}, inputState, startPt, startPt);
}

std::unique_ptr<GestureTracker> InsetToolController2D::acceptExtrudePolygonDrag(
  const InputState& inputState)
{
  const auto& poly = m_tool.polyhedron();
  if (!poly.polygon() || poly.faces().empty())
  {
    return nullptr;
  }

  const auto* face = poly.faces().front();
  const vm::vec3d normal = face->normal();
  if (std::abs(vm::dot(normal, vm::vec3d{inputState.camera().direction()})) >= 0.05)
  {
    return nullptr;
  }

  const double handleRadius = static_cast<double>(pref(Preferences::HandleRadius));
  for (const auto* edge : poly.edges())
  {
    if (
      const auto dist = inputState.camera().pickLineSegmentHandle(
        inputState.pickRay(),
        vm::segment3d{edge->firstVertex()->position(), edge->secondVertex()->position()},
        handleRadius * 1.5))
    {
      const vm::vec3d hitPt = vm::point_at_distance(inputState.pickRay(), *dist);
      return createHandleDragTracker(
        ExtrudeInsetPolygonDelegate{m_tool, normal}, inputState, hitPt, hitPt);
    }
  }

  return nullptr;
}

InsetToolController3D::InsetToolController3D(InsetTool& tool, MapDocument& document)
  : InsetToolController{tool, document}
{
}

std::optional<vm::vec3d> InsetToolController3D::pickDrawPoint(
  const InputState& inputState) const
{
  const auto& editorContext = m_document.map().editorContext();
  const auto& frontHit = frontmostSelectableNodeHit(inputState, editorContext);
  if (!isDrawableSelectedGeometryHit(frontHit, editorContext))
  {
    return std::nullopt;
  }

  if (const auto faceHandle = mdl::hitToFaceHandle(frontHit))
  {
    const auto& face = faceHandle->face();
    return m_tool.snapToGrid()
             ? m_tool.grid().snap(frontHit.hitPoint(), face.boundary())
             : frontHit.hitPoint();
  }

  if (frontHit.hasType(mdl::PatchNode::PatchHitType))
  {
    return m_tool.snapToGrid() ? m_tool.grid().snap(frontHit.hitPoint())
                               : frontHit.hitPoint();
  }

  return std::nullopt;
}

std::unique_ptr<GestureTracker> InsetToolController3D::acceptDrawFaceDrag(
  const InputState& inputState)
{
  const auto& editorContext = m_document.map().editorContext();
  const auto& frontHit = frontmostSelectableNodeHit(inputState, editorContext);
  if (!isDrawableSelectedGeometryHit(frontHit, editorContext))
  {
    return nullptr;
  }

  if (const auto faceHandle = mdl::hitToFaceHandle(frontHit))
  {
    const vm::vec3d startPt = frontHit.hitPoint();
    const vm::plane3d plane = faceHandle->face().boundary();
    return createHandleDragTracker(
      DrawInsetFaceDelegate{m_tool, plane, true}, inputState, startPt, startPt);
  }

  if (frontHit.hasType(mdl::PatchNode::PatchHitType))
  {
    const vm::vec3d startPt = frontHit.hitPoint();
    const vm::vec3d anchor = m_tool.snapToGrid() ? m_tool.grid().snap(startPt) : startPt;
    const vm::plane3d plane = vm::horizontal_plane(anchor);
    return createHandleDragTracker(
      DrawInsetFaceDelegate{m_tool, plane, false}, inputState, startPt, startPt);
  }

  return nullptr;
}

std::unique_ptr<GestureTracker> InsetToolController3D::acceptExtrudePolygonDrag(
  const InputState& inputState)
{
  const auto& poly = m_tool.polyhedron();
  if (!poly.polygon())
  {
    return nullptr;
  }

  const auto hit = poly.pickFace(inputState.pickRay());
  if (!hit)
  {
    return nullptr;
  }

  const vm::vec3d hitPt = vm::point_at_distance(inputState.pickRay(), hit->distance);
  const vm::vec3d normal = hit->face.normal();
  return createHandleDragTracker(
    ExtrudeInsetPolygonDelegate{m_tool, normal}, inputState, hitPt, hitPt);
}

} // namespace tb::ui
