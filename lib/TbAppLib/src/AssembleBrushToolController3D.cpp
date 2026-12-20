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

#include "ui/AssembleBrushToolController3D.h"

#include "base/PreferenceManager.h"
#include "gl/Camera.h"
#include "mdl/BrushFace.h"
#include "mdl/BrushFaceHandle.h"
#include "mdl/BrushNode.h"
#include "mdl/Grid.h"
#include "mdl/Hit.h"
#include "mdl/HitAdapter.h"
#include "mdl/HitFilter.h"
#include "mdl/Map.h"
#include "mdl/PatchNode.h"
#include "mdl/PickResult.h"
#include "mdl/Polyhedron3.h"
#include "prefs/Preferences.h"
#include "render/RenderService.h"
#include "ui/AssembleBrushTool.h"
#include "ui/HandleDragTracker.h"
#include "ui/InputState.h"
#include "ui/MapDocument.h"
#include "ui/ScrollUtils.h"

#include "kd/contracts.h"
#include "kd/ranges/concat_view.h"
#include "kd/ranges/to.h"
#include "kd/vector_utils.h"

#include "vm/bbox.h"
#include "vm/line.h"
#include "vm/plane.h"
#include "vm/vec.h"
#include "vm/vec_ext.h"

#include <algorithm>
#include <memory>
#include <ranges>

namespace tb::ui
{
namespace
{

class Part
{
protected:
  AssembleBrushTool& m_tool;
  mdl::Polyhedron3 m_oldPolyhedron;

protected:
  explicit Part(AssembleBrushTool& tool)
    : m_tool{tool}
  {
  }

public:
  virtual ~Part() = default;
};

class DrawFaceDragDelegate : public HandleDragTrackerDelegate
{
private:
  AssembleBrushTool& m_tool;
  vm::plane3d m_plane;
  const mdl::Polyhedron3 m_oldPolyhedron;

public:
  DrawFaceDragDelegate(AssembleBrushTool& tool, const vm::plane3d plane)
    : m_tool{tool}
    , m_plane{plane}
    , m_oldPolyhedron{m_tool.polyhedron()}
  {
  }

  HandlePositionProposer start(
    const InputState&,
    const vm::vec3d& initialHandlePosition,
    const vm::vec3d& handleOffset) override
  {
    using namespace mdl::HitFilters;

    updatePolyhedron(initialHandlePosition, initialHandlePosition);

    return makeHandlePositionProposer(
      makeSurfaceHandlePicker(type(mdl::BrushNode::BrushHitType), handleOffset),
      makeIdentityHandleSnapper());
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
    m_tool.commitPolyhedronChange(
      m_oldPolyhedron, m_tool.polyhedron(), "Draw Brush Face");
  }

  void cancel(const DragState&) override { m_tool.update(m_oldPolyhedron); }

private:
  void updatePolyhedron(
    const vm::vec3d& initialHandlePosition, const vm::vec3d& currentHandlePosition)
  {
    const auto& grid = m_tool.grid();

    const auto axis = vm::find_abs_max_component(m_plane.normal);
    const auto swizzledPlane =
      vm::plane3d{vm::swizzle(m_plane.anchor(), axis), vm::swizzle(m_plane.normal, axis)};
    const auto theMin = vm::swizzle(
      grid.snapDown(vm::min(initialHandlePosition, currentHandlePosition)), axis);
    const auto theMax = vm::swizzle(
      grid.snapUp(vm::max(initialHandlePosition, currentHandlePosition)), axis);

    const auto topLeft2 = vm::vec2d{theMin.x(), theMin.y()};
    const auto topRight2 = vm::vec2d{theMax.x(), theMin.y()};
    const auto bottomLeft2 = vm::vec2d{theMin.x(), theMax.y()};
    const auto bottomRight2 = vm::vec2d{theMax.x(), theMax.y()};

    const auto newVertices = std::vector<vm::vec3d>{
      vm::unswizzle(vm::vec3d{topLeft2, swizzledPlane.zAt(topLeft2)}, axis),
      vm::unswizzle(vm::vec3d{topRight2, swizzledPlane.zAt(topRight2)}, axis),
      vm::unswizzle(vm::vec3d{bottomLeft2, swizzledPlane.zAt(bottomLeft2)}, axis),
      vm::unswizzle(vm::vec3d{bottomRight2, swizzledPlane.zAt(bottomRight2)}, axis)};

    m_tool.update(mdl::Polyhedron3{
      kdl::views::concat(newVertices, m_oldPolyhedron.vertexPositions())
      | kdl::ranges::to<std::vector>()});
  }
};

class DrawFacePart : public Part, public ToolController
{
private:
  vm::plane3d m_plane;
  vm::vec3d m_initialPoint;

public:
  explicit DrawFacePart(AssembleBrushTool& tool)
    : Part{tool}
  {
  }

private:
  Tool& tool() override { return m_tool; }
  const Tool& tool() const override { return m_tool; }

  std::unique_ptr<GestureTracker> acceptMouseDrag(const InputState& inputState) override
  {
    using namespace mdl::HitFilters;

    if (m_tool.shapeKind().has_value() || inputState.modifierKeysDown(ModifierKeys::Shift))
    {
      return nullptr;
    }

    const auto& hit = inputState.pickResult().first(type(mdl::BrushNode::BrushHitType));
    const auto faceHandle = mdl::hitToFaceHandle(hit);
    if (!faceHandle)
    {
      return nullptr;
    }

    const auto initialHandlePosition = hit.hitPoint();
    const auto plane = faceHandle->face().boundary();
    return createHandleDragTracker(
      DrawFaceDragDelegate{m_tool, plane},
      inputState,
      initialHandlePosition,
      initialHandlePosition);
  }

  bool cancel() override { return false; }
};

class DuplicateFaceDragDelegate : public HandleDragTrackerDelegate
{
private:
  AssembleBrushTool& m_tool;
  vm::vec3d m_dragDir;
  const mdl::Polyhedron3 m_oldPolyhedron;

public:
  DuplicateFaceDragDelegate(AssembleBrushTool& tool, const vm::vec3d dragDir)
    : m_tool{tool}
    , m_dragDir{dragDir}
    , m_oldPolyhedron{m_tool.polyhedron()}
  {
  }

  HandlePositionProposer start(
    const InputState&,
    const vm::vec3d& initialHandlePosition,
    const vm::vec3d& handleOffset) override
  {
    using namespace mdl::HitFilters;

    const auto line = vm::line3d{initialHandlePosition, m_dragDir};
    return makeHandlePositionProposer(
      makeLineHandlePicker(line, handleOffset),
      makeRelativeLineHandleSnapper(m_tool.grid(), line));
  }

  DragStatus update(
    const InputState&,
    const DragState& dragState,
    const vm::vec3d& proposedHandlePosition) override
  {
    contract_pre(m_oldPolyhedron.polygon());

    const auto delta = proposedHandlePosition - dragState.initialHandlePosition;
    const auto* face = m_oldPolyhedron.faces().front();
    const auto points = face->vertexPositions() + delta;

    m_tool.update(mdl::Polyhedron3{
      kdl::views::concat(points, m_oldPolyhedron.vertexPositions())
      | kdl::ranges::to<std::vector>()});

    return DragStatus::Continue;
  }

  void end(const InputState&, const DragState&) override
  {
    if (m_tool.polyhedron().closed() && m_tool.hasBrushes())
    {
      m_tool.createBrushes(std::nullopt);
    }
    else
    {
      m_tool.update(m_oldPolyhedron);
    }
  }

  void cancel(const DragState&) override { m_tool.update(m_oldPolyhedron); }
};

class DuplicateFacePart : public Part, public ToolController
{
private:
  vm::vec3d m_dragDir;

public:
  explicit DuplicateFacePart(AssembleBrushTool& tool)
    : Part{tool}
  {
  }

private:
  Tool& tool() override { return m_tool; }
  const Tool& tool() const override { return m_tool; }

  std::unique_ptr<GestureTracker> acceptMouseDrag(const InputState& inputState) override
  {
    using namespace mdl::HitFilters;

    if (m_tool.shapeKind().has_value() || !inputState.modifierKeysDown(ModifierKeys::Shift))
    {
      return nullptr;
    }

    if (!m_tool.polyhedron().polygon())
    {
      return nullptr;
    }

    const auto hit = m_tool.polyhedron().pickFace(inputState.pickRay());
    if (!hit)
    {
      return nullptr;
    }

    const vm::vec3d initialHandlePosition =
      vm::point_at_distance(inputState.pickRay(), hit->distance);
    const vm::vec3d normal = hit->face.normal();

    return createHandleDragTracker(
      DuplicateFaceDragDelegate{m_tool, normal},
      inputState,
      initialHandlePosition,
      initialHandlePosition);
  }
  bool cancel() override { return false; }
};
class DrawBrushShapeDragDelegate : public HandleDragTrackerDelegate
{
private:
  AssembleBrushTool& m_tool;
  vm::bbox3d m_worldBounds;
  vm::plane3d m_basePlane;
  vm::axis::type m_extrusionAxis;
  double m_preferredSign;
  bool m_use3DVolume;
  bool m_draggedHeightWithAlt = false;
  mutable vm::bbox3d m_lastFootprint;
  mutable vm::vec3d m_lastCorner;
  vm::vec3d m_initialStairDragDirection;
  ScrollNotchAccumulator m_scrollAccumulator;

public:
  DrawBrushShapeDragDelegate(
    AssembleBrushTool& tool,
    const vm::bbox3d& worldBounds,
    const vm::plane3d& basePlane,
    const vm::axis::type extrusionAxis,
    const double preferredSign,
    const bool use3DVolume)
    : m_tool{tool}
    , m_worldBounds{worldBounds}
    , m_basePlane{basePlane}
    , m_extrusionAxis{extrusionAxis}
    , m_preferredSign{preferredSign}
    , m_use3DVolume{use3DVolume}
    , m_initialStairDragDirection{
        tool.extensionManager().parameters().stairDragDirection()}
  {
  }

  HandlePositionProposer start(
    const InputState& inputState,
    const vm::vec3d& initialHandlePosition,
    const vm::vec3d& handleOffset) override
  {
    const auto currentBounds =
      makeBounds(inputState, initialHandlePosition, initialHandlePosition);
    m_tool.extensionManager().parameters().setStairDragDirection(
      vm::step(initialHandlePosition, initialHandlePosition));
    m_tool.updateShapePreview(currentBounds);
    m_tool.refreshViews();

    return makeHandlePositionProposer(
      makePlaneHandlePicker(m_basePlane, handleOffset),
      makeIdentityHandleSnapper());
  }

  std::optional<UpdateDragConfig> modifierKeyChange(
    const InputState& inputState, const DragState& dragState) override
  {
    if (inputState.modifierKeys() == ModifierKeys::Shift)
    {
      const auto currentBounds = makeBounds(
        inputState, dragState.initialHandlePosition, dragState.currentHandlePosition);
      if (!currentBounds.is_empty())
      {
        m_tool.extensionManager().parameters().setStairDragDirection(
          vm::step(dragState.initialHandlePosition, dragState.currentHandlePosition));
        m_tool.updateShapePreview(currentBounds);
        m_tool.refreshViews();
      }
    }

    if (inputState.modifierKeys() == ModifierKeys::Alt)
    {
      m_draggedHeightWithAlt = true;
      return UpdateDragConfig{
        makeHandlePositionProposer(
          makeLineHandlePicker(
            vm::line3d{dragState.currentHandlePosition, vm::vec3d::axis(m_extrusionAxis)},
            dragState.handleOffset),
          makeIdentityHandleSnapper()),
        ResetInitialHandlePosition::Keep};
    }

    return UpdateDragConfig{
      makeHandlePositionProposer(
        makePlaneHandlePicker(
          vm::plane3d{dragState.currentHandlePosition, vm::vec3d::axis(m_extrusionAxis)},
          dragState.handleOffset),
        makeIdentityHandleSnapper()),
      ResetInitialHandlePosition::Keep};
  }

  DragStatus update(
    const InputState& inputState,
    const DragState& dragState,
    const vm::vec3d& proposedHandlePosition) override
  {
    const auto lastBounds = makeBounds(
      inputState, dragState.initialHandlePosition, dragState.currentHandlePosition);
    const auto currentBounds = makeBounds(
      inputState, dragState.initialHandlePosition, proposedHandlePosition);
    const auto lastDragDir =
      vm::step(dragState.initialHandlePosition, dragState.currentHandlePosition);
    const auto currentDragDir =
      vm::step(dragState.initialHandlePosition, proposedHandlePosition);
    if (
      currentBounds.is_empty()
      || (currentBounds == lastBounds && currentDragDir == lastDragDir))
    {
      return DragStatus::Deny;
    }

    // the alien stairs follow the drag: which way it went from where it started
    m_tool.extensionManager().parameters().setStairDragDirection(currentDragDir);
    m_tool.updateShapePreview(currentBounds);
    m_tool.refreshViews();
    return DragStatus::Continue;
  }

  void mouseScroll(const InputState& inputState, const DragState& dragState) override
  {
    const auto kind = m_tool.shapeKind();
    if (!kind || !hasScrollInput(inputState))
    {
      return;
    }
    const bool shiftDown = inputState.modifierKeysDown(ModifierKeys::Shift);
    if (
      inputState.modifierKeysDown(ModifierKeys::CtrlCmd)
      || inputState.modifierKeysDown(ModifierKeys::Alt)
      || !drawShapeAcceptsScroll(*kind, shiftDown))
    {
      return;
    }
    const int delta = m_scrollAccumulator.consume(inputState);
    if (
      delta != 0
      && applyDrawShapeScroll(
        m_tool.extensionManager().parameters(), *kind, m_tool.grid(), delta, shiftDown))
    {
      const auto currentBounds = makeBounds(
        inputState, dragState.initialHandlePosition, dragState.currentHandlePosition);
      if (!currentBounds.is_empty())
      {
        m_tool.extensionManager().parameters().setStairDragDirection(
          vm::step(dragState.initialHandlePosition, dragState.currentHandlePosition));
        m_tool.updateShapePreview(currentBounds);
        m_tool.refreshViews();
      }
    }
  }

  void end(const InputState& inputState, const DragState& dragState) override
  {
    if (m_use3DVolume && !m_draggedHeightWithAlt)
    {
      static_cast<void>(
        makeBounds(inputState, dragState.initialHandlePosition, dragState.currentHandlePosition));
      const double baseCoord = m_lastFootprint.min[m_extrusionAxis];
      auto draft = makeShapeVolumeDraft(
        m_lastFootprint,
        m_lastCorner,
        m_extrusionAxis,
        baseCoord,
        m_preferredSign,
        inputState.mouseX(),
        inputState.mouseY(),
        m_tool.grid(),
        m_worldBounds);
      m_tool.beginShapeVolumeExtrusion(std::move(draft));
      return;
    }
    m_tool.createBrushes(m_tool.groupNameForCreatedBrushes());
    m_tool.logPendingExtensionWarning();
  }

  void cancel(const DragState&) override
  {
    m_tool.extensionManager().parameters().setStairDragDirection(
      m_initialStairDragDirection);
    static_cast<void>(m_tool.extensionManager().takeLastWarning());
    m_tool.clearBrushes();
    m_tool.refreshViews();
  }

private:
  vm::bbox3d makeBounds(
    const InputState& inputState,
    const vm::vec3d& initialHandlePosition,
    const vm::vec3d& currentHandlePosition) const
  {
    if (m_use3DVolume && !m_draggedHeightWithAlt)
    {
      const auto& grid = m_tool.grid();
      auto footprint = vm::bbox3d{
        grid.snapDown(vm::correct(vm::min(initialHandlePosition, currentHandlePosition))),
        grid.snapUp(vm::correct(vm::max(initialHandlePosition, currentHandlePosition))),
      };
      const double baseCoord = grid.snap(initialHandlePosition[m_extrusionAxis]);
      footprint.min[m_extrusionAxis] = baseCoord;
      footprint.max[m_extrusionAxis] = baseCoord;

      const auto cameraPosition = vm::vec3d{inputState.camera().position()};
      for (size_t i = 0; i < 3; ++i)
      {
        if (i == m_extrusionAxis)
        {
          continue;
        }
        if (footprint.max[i] <= footprint.min[i])
        {
          if (footprint.min[i] < cameraPosition[i])
          {
            footprint.max[i] = footprint.min[i] + grid.actualSize();
          }
          else
          {
            footprint.min[i] = footprint.max[i] - grid.actualSize();
          }
        }
      }

      if (inputState.modifierKeysDown(ModifierKeys::Shift))
      {
        const auto axisMask = vm::vec3d::axis(m_extrusionAxis);
        const auto planarMask = vm::vec3d{1, 1, 1} - axisMask;
        const auto maxLength = vm::get_abs_max_component(footprint.size() * planarMask);
        const auto lengthDiff = planarMask * maxLength;
        const auto dragDir = vm::step(initialHandlePosition, currentHandlePosition);
        footprint = vm::bbox3d{
          vm::mix(footprint.min, footprint.max - lengthDiff, vm::vec3d{1, 1, 1} - dragDir),
          vm::mix(footprint.max, footprint.min + lengthDiff, dragDir),
        };
        footprint.min[m_extrusionAxis] = baseCoord;
        footprint.max[m_extrusionAxis] = baseCoord;
      }

      m_lastFootprint = footprint;
      const auto dragDir = vm::step(initialHandlePosition, currentHandlePosition);
      m_lastCorner = vm::mix(footprint.min, footprint.max, dragDir);
      m_lastCorner[m_extrusionAxis] = baseCoord;

      return makeInitial3DVolumeBounds(
        footprint, m_extrusionAxis, baseCoord, m_preferredSign, grid, m_worldBounds);
    }

    auto bounds = snapBounds(
      inputState,
      vm::bbox3d{
        vm::min(initialHandlePosition, currentHandlePosition),
        vm::max(initialHandlePosition, currentHandlePosition),
      });

    if (inputState.modifierKeysDown(ModifierKeys::Shift))
    {
      const auto includeZAxis = inputState.modifierKeysDown(ModifierKeys::Alt);
      const auto xyAxes = vm::vec3d{1, 1, 0};
      const auto zAxis = vm::vec3d{0, 0, 1};
      const auto allAxes = vm::vec3d{1, 1, 1};
      const auto noAxis = vm::vec3d{0, 0, 0};
      const auto maxLengthAxes = includeZAxis ? allAxes : xyAxes;
      const auto zLengthAxis = includeZAxis ? noAxis : zAxis;

      const auto maxLength = vm::get_abs_max_component(bounds.size() * maxLengthAxes);
      const auto lengthDiff = zLengthAxis * bounds.size() + maxLengthAxes * maxLength;

      const auto dragDir = vm::step(initialHandlePosition, currentHandlePosition);
      bounds = vm::bbox3d{
        vm::mix(bounds.min, bounds.max - lengthDiff, vm::vec3d{1, 1, 1} - dragDir),
        vm::mix(bounds.max, bounds.min + lengthDiff, dragDir),
      };
    }

    return vm::intersect(bounds, m_worldBounds);
  }

  vm::bbox3d snapBounds(const InputState& inputState, vm::bbox3d bounds) const
  {
    bounds.min = vm::correct(bounds.min);
    bounds.max = vm::correct(bounds.max);

    const auto& grid = m_tool.grid();
    bounds.min = grid.snapDown(bounds.min);
    bounds.max = grid.snapUp(bounds.max);

    const auto cameraPosition = vm::vec3d{inputState.camera().position()};
    for (size_t i = 0; i < 3; ++i)
    {
      if (bounds.max[i] <= bounds.min[i])
      {
        if (bounds.min[i] < cameraPosition[i])
        {
          bounds.max[i] = bounds.min[i] + grid.actualSize();
        }
        else
        {
          bounds.min[i] = bounds.max[i] - grid.actualSize();
        }
      }
    }
    return bounds;
  }
};

class DrawBrushShapePart : public Part, public ToolController
{
private:
  ScrollNotchAccumulator m_scrollAccumulator;

public:
  explicit DrawBrushShapePart(AssembleBrushTool& tool)
    : Part{tool}
  {
  }

private:
  Tool& tool() override { return m_tool; }
  const Tool& tool() const override { return m_tool; }

  bool consumeMouseScroll(const InputState& inputState) override
  {
    const auto kind = m_tool.shapeKind();
    if (
      !m_tool.active() || !m_tool.hasPendingShapeVolume() || !kind
      || !hasScrollInput(inputState))
    {
      return false;
    }

    const bool shiftDown = inputState.modifierKeysPressed(ModifierKeys::Shift);
    const bool noMod = inputState.modifierKeysPressed(ModifierKeys::None);
    if ((!shiftDown && !noMod) || !drawShapeAcceptsScroll(*kind, shiftDown))
    {
      return false;
    }

    const int delta = m_scrollAccumulator.consume(inputState);
    if (delta != 0)
    {
      static_cast<void>(applyDrawShapeScroll(
        m_tool.extensionManager().parameters(), *kind, m_tool.grid(), delta, shiftDown));
    }
    return true;
  }

  std::unique_ptr<GestureTracker> acceptMouseDrag(const InputState& inputState) override
  {
    using namespace mdl::HitFilters;

    if (!m_tool.shapeKind().has_value())
    {
      return nullptr;
    }

    if (
      !inputState.mouseButtonsPressed(MouseButtons::Left)
      || !inputState.checkModifierKeys(
        ModifierKeyPressed::No,
        ModifierKeyPressed::DontCare,
        ModifierKeyPressed::DontCare))
    {
      return nullptr;
    }

    if (m_tool.hasPendingShapeVolume())
    {
      if (!m_tool.canStartShapeVolumeDrag())
      {
        return nullptr;
      }
      return makeShapeVolumeExtrudeTracker(
        [this](const InputState& st) { m_tool.updateShapeVolumeExtrusion(st, true); },
        [this]() { m_tool.commitPendingShapeVolume(); },
        [this]() { m_tool.cancelPendingShapeVolume(); },
        [this](const InputState& st) { consumeMouseScroll(st); });
    }

    const auto& map = m_tool.document().map();
    const auto& hit = inputState.pickResult().first(
      type(mdl::BrushNode::BrushHitType | mdl::PatchNode::PatchHitType));
    const auto initialHandlePosition =
      hit.isMatch() ? hit.hitPoint() : inputState.defaultPointUnderMouse();

    const bool use3D = uses3DVolumeDraw(*m_tool.shapeKind());
    auto extrusionAxis = vm::axis::z;
    auto basePlane = vm::horizontal_plane(initialHandlePosition);
    double preferredSign =
      static_cast<double>(inputState.camera().position().z()) >= initialHandlePosition.z()
        ? 1.0
        : -1.0;

    if (use3D)
    {
      if (const auto faceHandle = mdl::hitToFaceHandle(hit))
      {
        const auto normal = faceHandle->face().normal();
        extrusionAxis = vm::find_abs_max_component(normal);
        basePlane = vm::plane3d{initialHandlePosition, vm::vec3d::axis(extrusionAxis)};
        preferredSign = normal[extrusionAxis] >= 0.0 ? 1.0 : -1.0;
      }
    }

    return createHandleDragTracker(
      DrawBrushShapeDragDelegate{
        m_tool, map.worldBounds(), basePlane, extrusionAxis, preferredSign, use3D},
      inputState,
      initialHandlePosition,
      initialHandlePosition);
  }

  bool cancel() override { return false; }
};
} // namespace

AssembleBrushToolController3D::AssembleBrushToolController3D(AssembleBrushTool& tool)
  : m_tool{tool}
{
  addController(std::make_unique<DrawBrushShapePart>(m_tool));
  addController(std::make_unique<DrawFacePart>(m_tool));
  addController(std::make_unique<DuplicateFacePart>(m_tool));
}

Tool& AssembleBrushToolController3D::tool()
{
  return m_tool;
}

const Tool& AssembleBrushToolController3D::tool() const
{
  return m_tool;
}

void AssembleBrushToolController3D::modifierKeyChange(const InputState& inputState)
{
  ToolControllerGroup::modifierKeyChange(inputState);
  if (m_tool.hasPendingShapeVolume())
  {
    m_tool.updateShapeVolumeExtrusion(inputState, false);
  }
  else if (!m_tool.shapeKind().has_value() && m_tool.polyhedron().polygon())
  {
    m_tool.refreshViews();
  }
}

void AssembleBrushToolController3D::mouseDown(const InputState& inputState)
{
  ToolControllerGroup::mouseDown(inputState);
  m_tool.handleShapeVolumeMouseDown(inputState);
}

void AssembleBrushToolController3D::mouseUp(const InputState& inputState)
{
  ToolControllerGroup::mouseUp(inputState);
  m_tool.handleShapeVolumeMouseUp(inputState);
}

void AssembleBrushToolController3D::mouseMove(const InputState& inputState)
{
  ToolControllerGroup::mouseMove(inputState);
  if (m_tool.hasPendingShapeVolume())
  {
    m_tool.updateShapeVolumeExtrusion(inputState, false);
  }
}

bool AssembleBrushToolController3D::mouseClick(const InputState& inputState)
{
  if (m_tool.handleShapeVolumeMouseClick(inputState))
  {
    return true;
  }

  if (
    m_tool.shapeKind().has_value() || !inputState.mouseButtonsPressed(MouseButtons::Left)
    || !inputState.checkModifierKeys(
      ModifierKeyPressed::No, ModifierKeyPressed::No, ModifierKeyPressed::No))
  {
    return false;
  }

  using namespace mdl::HitFilters;
  const auto& hit = inputState.pickResult().first(type(mdl::BrushNode::BrushHitType));
  if (const auto faceHandle = mdl::hitToFaceHandle(hit))
  {
    const auto& grid = m_tool.grid();

    const auto& face = faceHandle->face();
    const auto snapped = grid.snap(hit.hitPoint(), face.boundary());

    const auto oldPoly = m_tool.polyhedron();
    m_tool.commitPolyhedronChange(
      oldPoly,
      mdl::Polyhedron3{kdl::vec_push_back(oldPoly.vertexPositions(), snapped)},
      "Add Brush Vertex");

    return true;
  }

  return false;
}

bool AssembleBrushToolController3D::mouseDoubleClick(const InputState& inputState)
{
  if (m_tool.handleShapeVolumeMouseDoubleClick(inputState))
  {
    return true;
  }

  if (
    m_tool.shapeKind().has_value() || !inputState.mouseButtonsPressed(MouseButtons::Left)
    || !inputState.checkModifierKeys(
      ModifierKeyPressed::No, ModifierKeyPressed::No, ModifierKeyPressed::No))
  {
    return false;
  }

  using namespace mdl::HitFilters;
  const auto& hit = inputState.pickResult().first(type(mdl::BrushNode::BrushHitType));
  if (const auto faceHandle = mdl::hitToFaceHandle(hit))
  {
    const auto& face = faceHandle->face();

    const auto oldPoly = m_tool.polyhedron();
    m_tool.commitPolyhedronChange(
      oldPoly,
      mdl::Polyhedron3{
        kdl::views::concat(face.vertexPositions(), oldPoly.vertexPositions())
        | kdl::ranges::to<std::vector>()},
      "Add Brush Face");

    return true;
  }

  return false;
}

bool AssembleBrushToolController3D::doShouldHandleMouseDrag(
  const InputState& inputState) const
{
  if (m_tool.shapeKind().has_value())
  {
    return inputState.mouseButtonsPressed(MouseButtons::Left)
           && inputState.checkModifierKeys(
             ModifierKeyPressed::No,
             ModifierKeyPressed::DontCare,
             ModifierKeyPressed::DontCare);
  }
  return inputState.mouseButtonsPressed(MouseButtons::Left)
         && inputState.checkModifierKeys(
           ModifierKeyPressed::No, ModifierKeyPressed::No, ModifierKeyPressed::DontCare);
}

void AssembleBrushToolController3D::render(
  const InputState& inputState,
  render::RenderContext& renderContext,
  render::RenderBatch& renderBatch)
{
  m_tool.render(renderContext, renderBatch);

  if (m_tool.pendingShapeVolume())
  {
    renderShapeVolumeOverlay(
      *m_tool.pendingShapeVolume(), m_tool.currentShapeName(), renderContext, renderBatch);
  }

  const auto& polyhedron = m_tool.polyhedron();
  if (!polyhedron.empty())
  {
    auto renderService = render::RenderService{renderContext, renderBatch};
    renderService.setForegroundColor(pref(Preferences::HandleColor));
    renderService.setLineWidth(2.0f);

    for (const auto* edge : polyhedron.edges())
    {
      renderService.renderLine(
        vm::vec3f(edge->firstVertex()->position()),
        vm::vec3f(edge->secondVertex()->position()));
    }

    for (const auto* vertex : polyhedron.vertices())
    {
      renderService.renderHandle(vm::vec3f(vertex->position()));
    }

    if (polyhedron.polygon() && inputState.modifierKeysDown(ModifierKeys::Shift))
    {
      if (polyhedron.pickFace(inputState.pickRay()))
      {
        const auto* face = polyhedron.faces().front();
        const auto pos3 = face->vertexPositions();
        auto pos3f =
          pos3 | std::views::transform([](const auto& pos) { return vm::vec3f{pos}; })
          | kdl::ranges::to<std::vector>();

        renderService.setForegroundColor(
          RgbaF{pref(Preferences::HandleColor).to<RgbF>(), 0.5f});
        renderService.renderFilledPolygon(pos3f);

        std::ranges::reverse(pos3f);
        renderService.renderFilledPolygon(pos3f);
      }
    }
  }
}

bool AssembleBrushToolController3D::cancel()
{
  if (m_tool.cancelPendingShapeVolume())
  {
    return true;
  }

  const auto& polyhedron = m_tool.polyhedron();
  if (polyhedron.empty() && !m_tool.hasBrushes())
  {
    return false;
  }

  m_tool.clearHistory();
  m_tool.update(mdl::Polyhedron3{});
  return true;
}

} // namespace tb::ui
