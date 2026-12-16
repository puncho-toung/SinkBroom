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

#include "ui/AssemblePatchToolController.h"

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
#include "ui/AssemblePatchTool.h"
#include "ui/HandleDragTracker.h"
#include "ui/InputState.h"
#include "ui/MapDocument.h"

#include "kd/ranges/concat_view.h"
#include "kd/ranges/to.h"
#include "kd/vector_utils.h"

#include "vm/bbox.h"
#include "vm/intersection.h"
#include "vm/line.h"
#include "vm/plane.h"
#include "vm/vec.h"
#include "vm/vec_ext.h"

#include <algorithm>
#include <cmath>
#include <optional>
#include <vector>

namespace tb::ui
{
namespace
{

vm::plane3d workingPlane2D(const AssemblePatchTool& tool, const gl::Camera& camera)
{
  const vm::vec3d normal{vm::get_abs_max_component_axis(camera.direction())};
  if (!tool.polyhedron().empty())
  {
    return vm::plane3d{tool.polyhedron().vertices().front()->position(), normal};
  }
  const vm::vec3d anchor = tool.document().map().referenceBounds().center();
  return vm::plane3d{tool.grid().snap(anchor), normal};
}

vm::plane3d workingPlane3D(const AssemblePatchTool& tool)
{
  const auto& poly = tool.polyhedron();
  if (poly.polygon() && !poly.faces().empty())
  {
    const auto* face = poly.faces().front();
    return vm::plane3d{face->origin(), face->normal()};
  }
  if (!poly.empty())
  {
    return vm::horizontal_plane(poly.vertices().front()->position());
  }
  const vm::vec3d anchor = tool.document().map().selectionBounds()
                             ? tool.document().map().selectionBounds()->center()
                             : vm::vec3d{0, 0, 0};
  return vm::horizontal_plane(tool.grid().snap(anchor));
}

size_t stepPatchGridSize(const size_t current, const int delta)
{
  const int next = std::clamp(static_cast<int>(current) + delta * 2, 3, 31);
  const int odd =
    (next % 2 == 0) ? std::clamp(next + (delta >= 0 ? 1 : -1), 3, 31) : next;
  return static_cast<size_t>(odd);
}

bool patchShapeAcceptsScroll(const PatchShapeKind kind, const bool shiftDown)
{
  switch (kind)
  {
  case PatchShapeKind::Freeform:
  case PatchShapeKind::Cuboid:
  case PatchShapeKind::QuadSphere:
  case PatchShapeKind::Sheet:
  case PatchShapeKind::Cylinder:
  case PatchShapeKind::Cone:
  case PatchShapeKind::Arch:
  case PatchShapeKind::UvSphere:
  case PatchShapeKind::Stairs:
    return true;
  case PatchShapeKind::IcoSphere:
    return !shiftDown;
  }
  return false;
}

bool applyPatchShapeScroll(
  AssemblePatchTool& tool, const int delta, const bool shiftDown)
{
  const auto kind = tool.shapeKind();
  if (delta == 0 || !patchShapeAcceptsScroll(kind, shiftDown))
  {
    return false;
  }

  auto& params = tool.extensionManager().parameters();
  const double gridStep = std::max(1.0, tool.grid().actualSize());

  switch (kind)
  {
  case PatchShapeKind::Freeform:
  case PatchShapeKind::Cuboid:
  case PatchShapeKind::QuadSphere:
    if (shiftDown)
    {
      const size_t prevCols = tool.pointColumnCount();
      const size_t nextCols = stepPatchGridSize(prevCols, delta);
      if (nextCols == prevCols)
      {
        return false;
      }
      tool.setPointColumnCount(nextCols);
    }
    else
    {
      const size_t prevRows = tool.pointRowCount();
      const size_t nextRows = stepPatchGridSize(prevRows, delta);
      if (nextRows == prevRows)
      {
        return false;
      }
      tool.setPointRowCount(nextRows);
    }
    return true;

  case PatchShapeKind::Sheet:
  case PatchShapeKind::Cylinder:
  case PatchShapeKind::Cone:
  case PatchShapeKind::UvSphere:
    if (shiftDown)
    {
      const auto prevAxis = params.axis();
      const auto nextAxis = cycleAxis(prevAxis, delta);
      if (nextAxis == prevAxis)
      {
        return false;
      }
      params.setAxis(nextAxis);
    }
    else
    {
      const size_t prevRows = tool.pointRowCount();
      const size_t prevCols = tool.pointColumnCount();
      const size_t nextRows = stepPatchGridSize(prevRows, delta);
      const size_t nextCols = stepPatchGridSize(prevCols, delta);
      if (nextRows == prevRows && nextCols == prevCols)
      {
        return false;
      }
      tool.setPointGridSize(nextRows, nextCols);
    }
    return true;

  case PatchShapeKind::Arch:
    if (shiftDown)
    {
      const double prevThickness = params.thickness();
      const double nextThickness =
        std::clamp(prevThickness + static_cast<double>(delta) * gridStep, 1.0, 1024.0);
      if (nextThickness == prevThickness)
      {
        return false;
      }
      params.setThickness(nextThickness);
    }
    else
    {
      const size_t prevRows = tool.pointRowCount();
      const size_t prevCols = tool.pointColumnCount();
      const size_t nextRows = stepPatchGridSize(prevRows, delta);
      const size_t nextCols = stepPatchGridSize(prevCols, delta);
      if (nextRows == prevRows && nextCols == prevCols)
      {
        return false;
      }
      tool.setPointGridSize(nextRows, nextCols);
    }
    return true;

  case PatchShapeKind::IcoSphere: {
    const size_t prevAcc = params.accuracy();
    const size_t nextAcc =
      static_cast<size_t>(std::clamp(static_cast<int>(prevAcc) + delta, 1, 4));
    if (nextAcc == prevAcc)
    {
      return false;
    }
    params.setAccuracy(nextAcc);
    return true;
  }

  case PatchShapeKind::Stairs:
    if (shiftDown)
    {
      const auto prevDir = params.stairDirection();
      const auto nextDir = cycleStairDirection(prevDir, delta);
      if (nextDir == prevDir)
      {
        return false;
      }
      params.setStairDirection(nextDir);
    }
    else
    {
      const double prevStep = params.stepHeight();
      const double nextStep =
        std::clamp(prevStep + static_cast<double>(delta) * gridStep, 1.0, 1024.0);
      if (nextStep == prevStep)
      {
        return false;
      }
      params.setStepHeight(nextStep);
    }
    return true;
  }

  return false;
}

bool consumePatchControllerScroll(
  AssemblePatchTool& tool,
  ScrollNotchAccumulator& accumulator,
  const InputState& inputState)
{
  if (!tool.active() || !hasScrollInput(inputState))
  {
    return false;
  }

  const auto kind = tool.shapeKind();
  const bool eligible = (kind == PatchShapeKind::Freeform)
                          ? !tool.polyhedron().empty()
                          : tool.hasPendingShapeVolume();
  if (!eligible)
  {
    return false;
  }

  const bool shiftDown = inputState.modifierKeysPressed(ModifierKeys::Shift);
  const bool noMod = inputState.modifierKeysPressed(ModifierKeys::None);
  if ((!shiftDown && !noMod) || !patchShapeAcceptsScroll(kind, shiftDown))
  {
    return false;
  }

  const int delta = accumulator.consume(inputState);
  if (delta != 0 && applyPatchShapeScroll(tool, delta, shiftDown))
  {
    if (kind == PatchShapeKind::Freeform)
    {
      const auto poly = tool.polyhedron();
      tool.updatePolyhedron(poly);
    }
  }
  return true;
}

class DrawPatchShape2DDelegate : public HandleDragTrackerDelegate
{
private:
  AssemblePatchTool& m_tool;
  vm::bbox3d m_worldBounds;
  vm::bbox3d m_referenceBounds;
  bool m_use3DVolume;
  mutable vm::bbox3d m_lastFootprint;
  mutable vm::vec3d m_lastCorner;
  mutable vm::axis::type m_extrusionAxis = vm::axis::z;
  mutable double m_preferredSign = 1.0;
  bool m_sheetAxisOverridden = false;
  ScrollNotchAccumulator m_scrollAccumulator;

public:
  DrawPatchShape2DDelegate(
    AssemblePatchTool& tool,
    const vm::bbox3d& worldBounds,
    const vm::bbox3d& referenceBounds,
    const bool use3DVolume)
    : m_tool{tool}
    , m_worldBounds{worldBounds}
    , m_referenceBounds{referenceBounds}
    , m_use3DVolume{use3DVolume}
  {
  }

  HandlePositionProposer start(
    const InputState& inputState,
    const vm::vec3d& initialHandlePosition,
    const vm::vec3d& handleOffset) override
  {
    const auto currentBounds =
      makeBounds(inputState, initialHandlePosition, initialHandlePosition);
    m_tool.updateShapePreview(currentBounds, effectiveSheetAxis(inputState));

    const auto& camera = inputState.camera();
    const auto plane = vm::plane3d{
      initialHandlePosition,
      vm::vec3d{vm::get_abs_max_component_axis(camera.direction())}};
    return makeHandlePositionProposer(
      makePlaneHandlePicker(plane, handleOffset), makeIdentityHandleSnapper());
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
    if (currentBounds.is_empty() || currentBounds == lastBounds)
    {
      return DragStatus::Deny;
    }

    m_tool.updateShapePreview(currentBounds, effectiveSheetAxis(inputState));
    return DragStatus::Continue;
  }

  void end(const InputState& inputState, const DragState& dragState) override
  {
    if (m_use3DVolume)
    {
      static_cast<void>(
        makeBounds(inputState, dragState.initialHandlePosition, dragState.currentHandlePosition));
      const double baseCoord = m_lastFootprint.min[m_extrusionAxis];
      const auto sheetAxis = vm::find_abs_max_component(inputState.camera().direction());
      auto draft = makeShapeVolumeDraft(
        m_lastFootprint,
        m_lastCorner,
        m_extrusionAxis,
        baseCoord,
        m_preferredSign,
        inputState.mouseX(),
        inputState.mouseY(),
        m_tool.grid(),
        m_worldBounds,
        sheetAxis);
      m_tool.beginShapeVolumeExtrusion(std::move(draft));
      return;
    }
    m_tool.createPatches(m_tool.groupNameForCreatedPatches());
  }

  void cancel(const DragState&) override
  {
    m_tool.clearPreview();
    m_tool.refreshViews();
  }

  std::optional<UpdateDragConfig> modifierKeyChange(
    const InputState& inputState, const DragState& dragState) override
  {
    const auto currentBounds = makeBounds(
      inputState, dragState.initialHandlePosition, dragState.currentHandlePosition);
    if (!currentBounds.is_empty())
    {
      m_tool.updateShapePreview(currentBounds, effectiveSheetAxis(inputState));
    }
    return std::nullopt;
  }

  void mouseScroll(const InputState& inputState, const DragState& dragState) override
  {
    if (!hasScrollInput(inputState))
    {
      return;
    }
    const bool shiftDown = inputState.modifierKeysDown(ModifierKeys::Shift);
    if (
      inputState.modifierKeysDown(ModifierKeys::CtrlCmd)
      || inputState.modifierKeysDown(ModifierKeys::Alt)
      || !patchShapeAcceptsScroll(m_tool.shapeKind(), shiftDown))
    {
      return;
    }
    const int delta = m_scrollAccumulator.consume(inputState);
    if (delta != 0)
    {
      if (!m_sheetAxisOverridden && shiftDown && m_tool.shapeKind() == PatchShapeKind::Sheet)
      {
        if (const auto seededAxis = effectiveSheetAxis(inputState))
        {
          m_tool.extensionManager().parameters().setAxis(*seededAxis);
        }
      }
      if (applyPatchShapeScroll(m_tool, delta, shiftDown))
      {
        if (shiftDown && m_tool.shapeKind() == PatchShapeKind::Sheet)
        {
          m_sheetAxisOverridden = true;
        }
        const auto currentBounds = makeBounds(
          inputState, dragState.initialHandlePosition, dragState.currentHandlePosition);
        if (!currentBounds.is_empty())
        {
          m_tool.updateShapePreview(currentBounds, effectiveSheetAxis(inputState));
          m_tool.refreshViews();
        }
      }
    }
  }

private:
  std::optional<vm::axis::type> effectiveSheetAxis(const InputState& inputState) const
  {
    return m_sheetAxisOverridden
             ? std::nullopt
             : std::optional{vm::find_abs_max_component(inputState.camera().direction())};
  }
  vm::bbox3d makeBounds(
    const InputState& inputState,
    const vm::vec3d& initialHandlePosition,
    const vm::vec3d& currentHandlePosition) const
  {
    const auto& grid = m_tool.grid();
    const auto rawBounds = vm::merge(
      vm::bbox3d{initialHandlePosition, initialHandlePosition}, currentHandlePosition);
    const auto min = grid.snapDown(rawBounds.min);
    const auto max = grid.snapUp(rawBounds.max);

    const auto& camera = inputState.camera();
    const auto viewAxisType = vm::find_abs_max_component(camera.direction());

    if (m_use3DVolume)
    {
      m_extrusionAxis = viewAxisType;
      const double dirComp = static_cast<double>(camera.direction()[viewAxisType]);
      m_preferredSign = (viewAxisType == vm::axis::z) ? 1.0 : (dirComp <= 0.0 ? 1.0 : -1.0);
      const double baseCoord = grid.snap(m_referenceBounds.min[viewAxisType]);

      auto footprint = vm::bbox3d{min, max};
      footprint.min[viewAxisType] = baseCoord;
      footprint.max[viewAxisType] = baseCoord;
      for (size_t i = 0; i < 3; ++i)
      {
        if (i != viewAxisType && footprint.max[i] <= footprint.min[i])
        {
          footprint.max[i] = footprint.min[i] + grid.actualSize();
        }
      }

      if (inputState.modifierKeysDown(ModifierKeys::Shift))
      {
        const auto viewAxis = vm::vec3d::axis(viewAxisType);
        const auto orthoAxes = vm::vec3d{1, 1, 1} - viewAxis;
        const auto maxLength = vm::get_abs_max_component(footprint.size() * orthoAxes);
        const auto lengthDiff = orthoAxes * maxLength;
        const auto dragDir = vm::step(initialHandlePosition, currentHandlePosition);
        footprint = vm::bbox3d{
          vm::mix(footprint.min, footprint.max - lengthDiff, vm::vec3d{1, 1, 1} - dragDir),
          vm::mix(footprint.max, footprint.min + lengthDiff, dragDir)};
        footprint.min[viewAxisType] = baseCoord;
        footprint.max[viewAxisType] = baseCoord;
      }

      m_lastFootprint = footprint;
      const auto dragDir = vm::step(initialHandlePosition, currentHandlePosition);
      m_lastCorner = vm::mix(footprint.min, footprint.max, dragDir);
      m_lastCorner[viewAxisType] = baseCoord;

      return makeInitial3DVolumeBounds(
        footprint, viewAxisType, baseCoord, m_preferredSign, grid, m_worldBounds);
    }

    const auto factors =
      vm::vec3d{vm::abs(vm::get_abs_max_component_axis(camera.direction()))};
    auto bounds = vm::bbox3d{
      vm::mix(min, m_referenceBounds.min, factors),
      vm::mix(max, m_referenceBounds.max, factors)};

    for (size_t i = 0; i < 3; ++i)
    {
      if (bounds.max[i] <= bounds.min[i])
      {
        bounds.max[i] = bounds.min[i] + grid.actualSize();
      }
    }

    if (inputState.modifierKeysDown(ModifierKeys::Shift))
    {
      const auto viewAxis = vm::abs(vm::vec3d{camera.direction()});
      const auto orthoAxes = vm::vec3d{1, 1, 1} - viewAxis;
      const auto maxLength = vm::get_abs_max_component(bounds.size() * orthoAxes);
      const auto lengthDiff = inputState.modifierKeysDown(ModifierKeys::Alt)
                                ? vm::vec3d{maxLength, maxLength, maxLength}
                                : viewAxis * bounds.size() + orthoAxes * maxLength;
      const auto dragDir = vm::step(initialHandlePosition, currentHandlePosition);
      bounds = vm::bbox3d{
        vm::mix(bounds.min, bounds.max - lengthDiff, vm::vec3d{1, 1, 1} - dragDir),
        vm::mix(bounds.max, bounds.min + lengthDiff, dragDir)};
    }

    return vm::intersect(bounds, m_worldBounds);
  }
};

class DrawPatchShape3DDelegate : public HandleDragTrackerDelegate
{
private:
  AssemblePatchTool& m_tool;
  vm::bbox3d m_worldBounds;
  vm::plane3d m_basePlane;
  bool m_hasSurfacePlane;
  vm::axis::type m_extrusionAxis;
  double m_preferredSign;
  bool m_use3DVolume;
  bool m_draggedHeightWithAlt = false;
  mutable vm::bbox3d m_lastFootprint;
  mutable vm::vec3d m_lastCorner;
  bool m_sheetAxisOverridden = false;
  ScrollNotchAccumulator m_scrollAccumulator;

public:
  DrawPatchShape3DDelegate(
    AssemblePatchTool& tool,
    const vm::bbox3d& worldBounds,
    const vm::plane3d& basePlane,
    const bool hasSurfacePlane,
    const vm::axis::type extrusionAxis,
    const double preferredSign,
    const bool use3DVolume)
    : m_tool{tool}
    , m_worldBounds{worldBounds}
    , m_basePlane{basePlane}
    , m_hasSurfacePlane{hasSurfacePlane}
    , m_extrusionAxis{extrusionAxis}
    , m_preferredSign{preferredSign}
    , m_use3DVolume{use3DVolume}
  {
  }

  HandlePositionProposer start(
    const InputState& inputState,
    const vm::vec3d& initialHandlePosition,
    const vm::vec3d& handleOffset) override
  {
    const auto currentBounds =
      makeBounds(inputState, initialHandlePosition, initialHandlePosition);
    m_tool.updateShapePreview(currentBounds, effectiveSheetAxis());

    const auto dragPlane =
      m_use3DVolume ? vm::plane3d{initialHandlePosition, vm::vec3d::axis(m_extrusionAxis)}
                    : vm::horizontal_plane(initialHandlePosition);
    return makeHandlePositionProposer(
      makePlaneHandlePicker(dragPlane, handleOffset), makeIdentityHandleSnapper());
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
        m_tool.updateShapePreview(currentBounds, effectiveSheetAxis());
      }
    }

    if (inputState.modifierKeysDown(ModifierKeys::Alt))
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
    if (currentBounds.is_empty() || currentBounds == lastBounds)
    {
      return DragStatus::Deny;
    }

    m_tool.updateShapePreview(currentBounds, effectiveSheetAxis());
    return DragStatus::Continue;
  }

  void mouseScroll(const InputState& inputState, const DragState& dragState) override
  {
    if (!hasScrollInput(inputState))
    {
      return;
    }
    const bool shiftDown = inputState.modifierKeysDown(ModifierKeys::Shift);
    if (
      inputState.modifierKeysDown(ModifierKeys::CtrlCmd)
      || inputState.modifierKeysDown(ModifierKeys::Alt)
      || !patchShapeAcceptsScroll(m_tool.shapeKind(), shiftDown))
    {
      return;
    }
    const int delta = m_scrollAccumulator.consume(inputState);
    if (delta != 0)
    {
      if (!m_sheetAxisOverridden && shiftDown && m_tool.shapeKind() == PatchShapeKind::Sheet)
      {
        if (const auto seededAxis = effectiveSheetAxis())
        {
          m_tool.extensionManager().parameters().setAxis(*seededAxis);
        }
      }
      if (applyPatchShapeScroll(m_tool, delta, shiftDown))
      {
        if (shiftDown && m_tool.shapeKind() == PatchShapeKind::Sheet)
        {
          m_sheetAxisOverridden = true;
        }
        const auto currentBounds = makeBounds(
          inputState, dragState.initialHandlePosition, dragState.currentHandlePosition);
        if (!currentBounds.is_empty())
        {
          m_tool.updateShapePreview(currentBounds, effectiveSheetAxis());
          m_tool.refreshViews();
        }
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
        m_worldBounds,
        sheetAxis());
      m_tool.beginShapeVolumeExtrusion(std::move(draft));
      return;
    }
    m_tool.createPatches(m_tool.groupNameForCreatedPatches());
  }

  void cancel(const DragState&) override
  {
    m_tool.clearPreview();
    m_tool.refreshViews();
  }

private:
  vm::axis::type sheetAxis() const
  {
    return m_hasSurfacePlane ? vm::find_abs_max_component(m_basePlane.normal)
                             : vm::axis::z;
  }

  std::optional<vm::axis::type> effectiveSheetAxis() const
  {
    return m_sheetAxisOverridden ? std::nullopt : std::optional{sheetAxis()};
  }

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

class DrawFreeformPatchFaceDelegate : public HandleDragTrackerDelegate
{
private:
  AssemblePatchTool& m_tool;
  vm::plane3d m_plane;
  bool m_pickBrushSurface;
  mdl::Polyhedron3 m_oldPolyhedron;
  ScrollNotchAccumulator m_scrollAccumulator;

public:
  DrawFreeformPatchFaceDelegate(
    AssemblePatchTool& tool, const vm::plane3d& plane, const bool pickBrushSurface)
    : m_tool{tool}
    , m_plane{plane}
    , m_pickBrushSurface{pickBrushSurface}
    , m_oldPolyhedron{tool.polyhedron()}
  {
  }

  HandlePositionProposer start(
    const InputState&,
    const vm::vec3d& initialHandlePosition,
    const vm::vec3d& handleOffset) override
  {
    using namespace mdl::HitFilters;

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

  void mouseScroll(const InputState& inputState, const DragState&) override
  {
    if (
      !hasScrollInput(inputState) || inputState.modifierKeysDown(ModifierKeys::CtrlCmd)
      || inputState.modifierKeysDown(ModifierKeys::Alt))
    {
      return;
    }
    const bool shiftDown = inputState.modifierKeysDown(ModifierKeys::Shift);
    const int delta = m_scrollAccumulator.consume(inputState);
    if (delta != 0 && applyPatchShapeScroll(m_tool, delta, shiftDown))
    {
      const auto poly = m_tool.polyhedron();
      m_tool.updatePolyhedron(poly);
    }
  }

  void end(const InputState&, const DragState&) override
  {
    m_tool.commitPolyhedronChange(
      m_oldPolyhedron, m_tool.polyhedron(), "Draw Patch Face");
  }

  void cancel(const DragState&) override { m_tool.updatePolyhedron(m_oldPolyhedron); }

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

    m_tool.updatePolyhedron(mdl::Polyhedron3{
      kdl::views::concat(newVertices, m_oldPolyhedron.vertexPositions())
      | kdl::ranges::to<std::vector>()});
  }
};

class ExtrudeFreeformPatchDelegate : public HandleDragTrackerDelegate
{
private:
  AssemblePatchTool& m_tool;
  vm::vec3d m_dragDir;
  mdl::Polyhedron3 m_oldPolyhedron;
  ScrollNotchAccumulator m_scrollAccumulator;

public:
  ExtrudeFreeformPatchDelegate(AssemblePatchTool& tool, const vm::vec3d& dragDir)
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
    const auto delta = proposedHandlePosition - dragState.initialHandlePosition;
    const auto* face = m_oldPolyhedron.faces().front();
    const auto points = face->vertexPositions() + delta;

    m_tool.updatePolyhedron(mdl::Polyhedron3{
      kdl::views::concat(points, m_oldPolyhedron.vertexPositions())
      | kdl::ranges::to<std::vector>()});
    return DragStatus::Continue;
  }

  void mouseScroll(const InputState& inputState, const DragState&) override
  {
    if (
      !hasScrollInput(inputState) || inputState.modifierKeysDown(ModifierKeys::CtrlCmd)
      || inputState.modifierKeysDown(ModifierKeys::Alt))
    {
      return;
    }
    const bool shiftDown = inputState.modifierKeysDown(ModifierKeys::Shift);
    const int delta = m_scrollAccumulator.consume(inputState);
    if (delta != 0 && applyPatchShapeScroll(m_tool, delta, shiftDown))
    {
      const auto poly = m_tool.polyhedron();
      m_tool.updatePolyhedron(poly);
    }
  }

  void end(const InputState&, const DragState&) override
  {
    if (m_tool.polyhedron().closed() && m_tool.hasPreviewPatches())
    {
      m_tool.createPatches(std::nullopt);
    }
    else
    {
      m_tool.updatePolyhedron(m_oldPolyhedron);
    }
  }

  void cancel(const DragState&) override { m_tool.updatePolyhedron(m_oldPolyhedron); }
};

} // namespace

// === AssemblePatchToolController2D ===

AssemblePatchToolController2D::AssemblePatchToolController2D(AssemblePatchTool& tool)
  : m_tool{tool}
{
}

Tool& AssemblePatchToolController2D::tool()
{
  return m_tool;
}

const Tool& AssemblePatchToolController2D::tool() const
{
  return m_tool;
}

void AssemblePatchToolController2D::modifierKeyChange(const InputState& inputState)
{
  if (m_tool.hasPendingShapeVolume())
  {
    m_tool.updateShapeVolumeExtrusion(inputState, false);
  }
}

void AssemblePatchToolController2D::mouseDown(const InputState& inputState)
{
  m_tool.handleShapeVolumeMouseDown(inputState);
}

void AssemblePatchToolController2D::mouseUp(const InputState& inputState)
{
  m_tool.handleShapeVolumeMouseUp(inputState);
}

void AssemblePatchToolController2D::mouseMove(const InputState& inputState)
{
  if (m_tool.hasPendingShapeVolume())
  {
    m_tool.updateShapeVolumeExtrusion(inputState, false);
  }
}

bool AssemblePatchToolController2D::mouseClick(const InputState& inputState)
{
  if (m_tool.handleShapeVolumeMouseClick(inputState))
  {
    return true;
  }

  if (
    m_tool.shapeKind() != PatchShapeKind::Freeform
    || !inputState.mouseButtonsDown(MouseButtons::Left)
    || !inputState.checkModifierKeys(
      ModifierKeyPressed::No, ModifierKeyPressed::No, ModifierKeyPressed::No))
  {
    return false;
  }

  const auto plane = workingPlane2D(m_tool, inputState.camera());
  if (const auto t = vm::intersect_ray_plane(inputState.pickRay(), plane))
  {
    const auto snapped =
      m_tool.grid().snap(vm::point_at_distance(inputState.pickRay(), *t), plane);
    const auto oldPoly = m_tool.polyhedron();
    m_tool.commitPolyhedronChange(
      oldPoly,
      mdl::Polyhedron3{kdl::vec_push_back(oldPoly.vertexPositions(), snapped)},
      "Add Patch Vertex");
    return true;
  }
  return false;
}

bool AssemblePatchToolController2D::mouseDoubleClick(const InputState& inputState)
{
  return m_tool.handleShapeVolumeMouseDoubleClick(inputState);
}

bool AssemblePatchToolController2D::consumeMouseScroll(const InputState& inputState)
{
  return consumePatchControllerScroll(m_tool, m_scrollAccumulator, inputState);
}

std::unique_ptr<GestureTracker> AssemblePatchToolController2D::acceptMouseDrag(
  const InputState& inputState)
{
  if (!inputState.mouseButtonsPressed(MouseButtons::Left))
  {
    return nullptr;
  }

  if (m_tool.shapeKind() != PatchShapeKind::Freeform)
  {
    if (!inputState.checkModifierKeys(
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
    const auto& bounds = map.referenceBounds();
    const auto plane = vm::plane3d{
      bounds.min, vm::vec3d{vm::get_abs_max_component_axis(inputState.camera().direction())}};
    if (const auto distance = vm::intersect_ray_plane(inputState.pickRay(), plane))
    {
      const auto initialHandlePosition =
        vm::point_at_distance(inputState.pickRay(), *distance);
      return createHandleDragTracker(
        DrawPatchShape2DDelegate{
          m_tool, map.worldBounds(), bounds, uses3DVolumeDraw(m_tool.shapeKind())},
        inputState,
        initialHandlePosition,
        initialHandlePosition);
    }
    return nullptr;
  }

  if (
    inputState.modifierKeysPressed(ModifierKeys::Shift) && m_tool.polyhedron().polygon()
    && !m_tool.polyhedron().faces().empty())
  {
    const auto* face = m_tool.polyhedron().faces().front();
    const vm::vec3d normal = face->normal();
    if (std::abs(vm::dot(normal, vm::vec3d{inputState.camera().direction()})) < 0.05)
    {
      const double handleRadius = static_cast<double>(pref(Preferences::HandleRadius));
      for (const auto* edge : m_tool.polyhedron().edges())
      {
        if (
          const auto dist = inputState.camera().pickLineSegmentHandle(
            inputState.pickRay(),
            vm::segment3d{edge->firstVertex()->position(), edge->secondVertex()->position()},
            handleRadius * 1.5))
        {
          const vm::vec3d hitPt = vm::point_at_distance(inputState.pickRay(), *dist);
          return createHandleDragTracker(
            ExtrudeFreeformPatchDelegate{m_tool, normal}, inputState, hitPt, hitPt);
        }
      }
    }
  }

  if (!inputState.modifierKeysPressed(ModifierKeys::None))
  {
    return nullptr;
  }

  const auto plane = workingPlane2D(m_tool, inputState.camera());
  const auto t = vm::intersect_ray_plane(inputState.pickRay(), plane);
  const auto startPt =
    t ? vm::point_at_distance(inputState.pickRay(), *t)
      : inputState.defaultPointUnderMouse();
  return createHandleDragTracker(
    DrawFreeformPatchFaceDelegate{m_tool, plane, false}, inputState, startPt, startPt);
}

void AssemblePatchToolController2D::render(
  const InputState& inputState,
  render::RenderContext& renderContext,
  render::RenderBatch& renderBatch)
{
  m_tool.render(
    renderContext,
    renderBatch,
    inputState.pickRay(),
    inputState.modifierKeysDown(ModifierKeys::Shift));
}

bool AssemblePatchToolController2D::cancel()
{
  if (m_tool.cancelPendingShapeVolume())
  {
    return true;
  }

  if (m_tool.polyhedron().empty() && !m_tool.hasPreviewPatches())
  {
    return false;
  }
  m_tool.clearHistory();
  m_tool.updatePolyhedron(mdl::Polyhedron3{});
  return true;
}

// === AssemblePatchToolController3D ===

AssemblePatchToolController3D::AssemblePatchToolController3D(AssemblePatchTool& tool)
  : m_tool{tool}
{
}

Tool& AssemblePatchToolController3D::tool()
{
  return m_tool;
}

const Tool& AssemblePatchToolController3D::tool() const
{
  return m_tool;
}

void AssemblePatchToolController3D::modifierKeyChange(const InputState& inputState)
{
  if (m_tool.hasPendingShapeVolume())
  {
    m_tool.updateShapeVolumeExtrusion(inputState, false);
  }
}

void AssemblePatchToolController3D::mouseDown(const InputState& inputState)
{
  m_tool.handleShapeVolumeMouseDown(inputState);
}

void AssemblePatchToolController3D::mouseUp(const InputState& inputState)
{
  m_tool.handleShapeVolumeMouseUp(inputState);
}

void AssemblePatchToolController3D::mouseMove(const InputState& inputState)
{
  if (m_tool.hasPendingShapeVolume())
  {
    m_tool.updateShapeVolumeExtrusion(inputState, false);
  }
}

bool AssemblePatchToolController3D::mouseClick(const InputState& inputState)
{
  if (m_tool.handleShapeVolumeMouseClick(inputState))
  {
    return true;
  }

  if (
    m_tool.shapeKind() != PatchShapeKind::Freeform
    || !inputState.mouseButtonsDown(MouseButtons::Left)
    || !inputState.checkModifierKeys(
      ModifierKeyPressed::No, ModifierKeyPressed::No, ModifierKeyPressed::No))
  {
    return false;
  }

  using namespace mdl::HitFilters;
  const auto& brushHit =
    inputState.pickResult().first(type(mdl::BrushNode::BrushHitType));
  if (const auto faceHandle = mdl::hitToFaceHandle(brushHit))
  {
    const auto& face = faceHandle->face();
    const auto snapped = m_tool.grid().snap(brushHit.hitPoint(), face.boundary());
    const auto oldPoly = m_tool.polyhedron();
    m_tool.commitPolyhedronChange(
      oldPoly,
      mdl::Polyhedron3{kdl::vec_push_back(oldPoly.vertexPositions(), snapped)},
      "Add Patch Vertex");
    return true;
  }

  const auto& patchHit =
    inputState.pickResult().first(type(mdl::PatchNode::PatchHitType));
  if (patchHit.isMatch())
  {
    const auto snapped = m_tool.grid().snap(patchHit.hitPoint());
    const auto oldPoly = m_tool.polyhedron();
    m_tool.commitPolyhedronChange(
      oldPoly,
      mdl::Polyhedron3{kdl::vec_push_back(oldPoly.vertexPositions(), snapped)},
      "Add Patch Vertex");
    return true;
  }

  const auto plane = workingPlane3D(m_tool);
  if (const auto t = vm::intersect_ray_plane(inputState.pickRay(), plane))
  {
    const auto snapped =
      m_tool.grid().snap(vm::point_at_distance(inputState.pickRay(), *t), plane);
    const auto oldPoly = m_tool.polyhedron();
    m_tool.commitPolyhedronChange(
      oldPoly,
      mdl::Polyhedron3{kdl::vec_push_back(oldPoly.vertexPositions(), snapped)},
      "Add Patch Vertex");
    return true;
  }

  return false;
}

bool AssemblePatchToolController3D::mouseDoubleClick(const InputState& inputState)
{
  if (m_tool.handleShapeVolumeMouseDoubleClick(inputState))
  {
    return true;
  }

  if (
    m_tool.shapeKind() != PatchShapeKind::Freeform
    || !inputState.mouseButtonsDown(MouseButtons::Left)
    || !inputState.checkModifierKeys(
      ModifierKeyPressed::No, ModifierKeyPressed::No, ModifierKeyPressed::No))
  {
    return false;
  }

  using namespace mdl::HitFilters;
  const auto& hit = inputState.pickResult().first(
    type(mdl::BrushNode::BrushHitType | mdl::PatchNode::PatchHitType));
  if (const auto faceHandle = mdl::hitToFaceHandle(hit))
  {
    const auto& face = faceHandle->face();
    const auto oldPoly = m_tool.polyhedron();
    m_tool.commitPolyhedronChange(
      oldPoly,
      mdl::Polyhedron3{
        kdl::views::concat(face.vertexPositions(), oldPoly.vertexPositions())
        | kdl::ranges::to<std::vector>()},
      "Add Patch Face");
    return true;
  }
  if (hit.hasType(mdl::PatchNode::PatchHitType))
  {
    const auto* patchNode = hit.target<mdl::PatchNode*>();
    if (patchNode)
    {
      auto cornerPts = std::vector<vm::vec3d>{};
      const auto& p = patchNode->patch();
      cornerPts.push_back(p.controlPoint(0u, 0u).xyz());
      cornerPts.push_back(p.controlPoint(0u, p.pointColumnCount() - 1u).xyz());
      cornerPts.push_back(
        p.controlPoint(p.pointRowCount() - 1u, p.pointColumnCount() - 1u).xyz());
      cornerPts.push_back(p.controlPoint(p.pointRowCount() - 1u, 0u).xyz());
      const auto oldPoly = m_tool.polyhedron();
      m_tool.commitPolyhedronChange(
        oldPoly,
        mdl::Polyhedron3{
          kdl::views::concat(cornerPts, oldPoly.vertexPositions())
          | kdl::ranges::to<std::vector>()},
        "Add Patch Corners");
      return true;
    }
  }
  return false;
}

bool AssemblePatchToolController3D::consumeMouseScroll(const InputState& inputState)
{
  return consumePatchControllerScroll(m_tool, m_scrollAccumulator, inputState);
}

std::unique_ptr<GestureTracker> AssemblePatchToolController3D::acceptMouseDrag(
  const InputState& inputState)
{
  using namespace mdl::HitFilters;

  if (!inputState.mouseButtonsPressed(MouseButtons::Left))
  {
    return nullptr;
  }

  if (m_tool.shapeKind() != PatchShapeKind::Freeform)
  {
    if (!inputState.checkModifierKeys(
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

    const bool use3D = uses3DVolumeDraw(m_tool.shapeKind());
    const auto& map = m_tool.document().map();
    const auto& brushHit =
      inputState.pickResult().first(type(mdl::BrushNode::BrushHitType));
    if (const auto faceHandle = mdl::hitToFaceHandle(brushHit))
    {
      const auto initialHandlePosition = brushHit.hitPoint();
      const auto normal = faceHandle->face().normal();
      const auto extrusionAxis =
        use3D ? vm::find_abs_max_component(normal) : vm::axis::z;
      const double preferredSign =
        use3D
          ? (normal[extrusionAxis] >= 0.0 ? 1.0 : -1.0)
          : (static_cast<double>(inputState.camera().position().z()) >= initialHandlePosition.z()
               ? 1.0
               : -1.0);
      return createHandleDragTracker(
        DrawPatchShape3DDelegate{
          m_tool,
          map.worldBounds(),
          faceHandle->face().boundary(),
          true,
          extrusionAxis,
          preferredSign,
          use3D},
        inputState,
        initialHandlePosition,
        initialHandlePosition);
    }

    const auto& patchHit =
      inputState.pickResult().first(type(mdl::PatchNode::PatchHitType));
    const auto initialHandlePosition =
      patchHit.isMatch() ? patchHit.hitPoint() : inputState.defaultPointUnderMouse();
    const double preferredSign =
      static_cast<double>(inputState.camera().position().z()) >= initialHandlePosition.z()
        ? 1.0
        : -1.0;
    return createHandleDragTracker(
      DrawPatchShape3DDelegate{
        m_tool,
        map.worldBounds(),
        vm::horizontal_plane(initialHandlePosition),
        false,
        vm::axis::z,
        preferredSign,
        use3D},
      inputState,
      initialHandlePosition,
      initialHandlePosition);
  }

  if (inputState.modifierKeysPressed(ModifierKeys::Shift))
  {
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
    return createHandleDragTracker(
      ExtrudeFreeformPatchDelegate{m_tool, hit->face.normal()},
      inputState,
      initialHandlePosition,
      initialHandlePosition);
  }

  if (!inputState.modifierKeysPressed(ModifierKeys::None))
  {
    return nullptr;
  }

  const auto& surfaceHit = inputState.pickResult().first(
    type(mdl::BrushNode::BrushHitType | mdl::PatchNode::PatchHitType));
  if (const auto faceHandle = mdl::hitToFaceHandle(surfaceHit))
  {
    const auto initialHandlePosition = surfaceHit.hitPoint();
    return createHandleDragTracker(
      DrawFreeformPatchFaceDelegate{m_tool, faceHandle->face().boundary(), true},
      inputState,
      initialHandlePosition,
      initialHandlePosition);
  }
  if (surfaceHit.hasType(mdl::PatchNode::PatchHitType))
  {
    const auto initialHandlePosition = surfaceHit.hitPoint();
    return createHandleDragTracker(
      DrawFreeformPatchFaceDelegate{
        m_tool, vm::horizontal_plane(initialHandlePosition), false},
      inputState,
      initialHandlePosition,
      initialHandlePosition);
  }

  const auto plane = workingPlane3D(m_tool);
  const auto t = vm::intersect_ray_plane(inputState.pickRay(), plane);
  const auto startPt =
    t ? vm::point_at_distance(inputState.pickRay(), *t)
      : inputState.defaultPointUnderMouse();
  return createHandleDragTracker(
    DrawFreeformPatchFaceDelegate{m_tool, plane, false}, inputState, startPt, startPt);
}

void AssemblePatchToolController3D::render(
  const InputState& inputState,
  render::RenderContext& renderContext,
  render::RenderBatch& renderBatch)
{
  m_tool.render(
    renderContext,
    renderBatch,
    inputState.pickRay(),
    inputState.modifierKeysDown(ModifierKeys::Shift));
}

bool AssemblePatchToolController3D::cancel()
{
  if (m_tool.cancelPendingShapeVolume())
  {
    return true;
  }

  if (m_tool.polyhedron().empty() && !m_tool.hasPreviewPatches())
  {
    return false;
  }
  m_tool.clearHistory();
  m_tool.updatePolyhedron(mdl::Polyhedron3{});
  return true;
}

} // namespace tb::ui
