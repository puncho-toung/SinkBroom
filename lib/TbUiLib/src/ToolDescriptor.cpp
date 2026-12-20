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

#include "ui/ToolDescriptor.h"

#include "ui/LightVolumeTool.h"
#include "ui/MapViewToolBox.h"

#include <algorithm>

namespace tb::ui
{
namespace
{

template <typename IsActiveFn, typename CanToggleFn, typename ToggleFn>
std::function<void(MapViewToolBox&)> makeIdempotentArm(
  IsActiveFn isActiveFn, CanToggleFn canToggleFn, ToggleFn toggleFn)
{
  return [isActiveFn, canToggleFn, toggleFn](MapViewToolBox& tb) {
    if (!isActiveFn(tb) && canToggleFn(tb))
    {
      toggleFn(tb);
    }
  };
}

} // namespace

const std::vector<ToolDescriptor>& toolDescriptors()
{
  static const auto descriptors = std::vector<ToolDescriptor>{
    {
      "brush_tool",
      "Brush Tool",
      "BrushTool.svg",
      "Menu/Edit/Tools/Brush Tool",
      ShortcutCategory::ToolsAndGeometry,
      ToolActivationKind::Creation,
      "brush_shape",
      true,
      true,
      [](const MapViewToolBox& tb) { return tb.assembleBrushToolActive(); },
      [](const MapViewToolBox& tb) { return tb.canToggleAssembleBrushTool(); },
      [](MapViewToolBox& tb) { tb.activateAssembleBrushTool(); },
      [](MapViewToolBox& tb) { tb.toggleAssembleBrushTool(); },
    },
    {
      "patch_tool",
      "Bezier Patch Tool",
      "PatchTool.svg",
      "Menu/Edit/Tools/Bezier Patch Tool",
      ShortcutCategory::ToolsAndGeometry,
      ToolActivationKind::Creation,
      "brush_shape",
      true,
      true,
      [](const MapViewToolBox& tb) { return tb.assemblePatchToolActive(); },
      [](const MapViewToolBox& tb) { return tb.canToggleAssemblePatchTool(); },
      makeIdempotentArm(
        [](const MapViewToolBox& tb) { return tb.assemblePatchToolActive(); },
        [](const MapViewToolBox& tb) { return tb.canToggleAssemblePatchTool(); },
        [](MapViewToolBox& tb) { tb.toggleAssemblePatchTool(); }),
      [](MapViewToolBox& tb) { tb.toggleAssemblePatchTool(); },
    },
    {
      "curve_shape",
      "Curve Shape",
      "CurveShapeTool.svg",
      "Menu/Edit/Tools/Curve Shape Tool",
      ShortcutCategory::ToolsAndGeometry,
      ToolActivationKind::Creation,
      "brush_shape",
      true,
      true,
      [](const MapViewToolBox& tb) { return tb.curveShapeToolActive(); },
      [](const MapViewToolBox& tb) { return tb.canToggleCurveShapeTool(); },
      makeIdempotentArm(
        [](const MapViewToolBox& tb) { return tb.curveShapeToolActive(); },
        [](const MapViewToolBox& tb) { return tb.canToggleCurveShapeTool(); },
        [](MapViewToolBox& tb) { tb.toggleCurveShapeTool(); }),
      [](MapViewToolBox& tb) { tb.toggleCurveShapeTool(); },
    },
    {
      "clip_tool",
      "Clip / Inset Tool",
      "ClipTool.svg",
      "Menu/Edit/Tools/Clip Tool",
      ShortcutCategory::ToolsAndGeometry,
      ToolActivationKind::Manipulation,
      "geometry",
      true,
      true,
      [](const MapViewToolBox& tb) { return tb.clipToolActive(); },
      [](const MapViewToolBox& tb) { return tb.canToggleClipTool(); },
      makeIdempotentArm(
        [](const MapViewToolBox& tb) { return tb.clipToolActive(); },
        [](const MapViewToolBox& tb) { return tb.canToggleClipTool(); },
        [](MapViewToolBox& tb) { tb.toggleClipTool(); }),
      [](MapViewToolBox& tb) { tb.toggleClipTool(); },
    },
    {
      "vertex_tool",
      "Vertex Tool",
      "VertexTool.svg",
      "Menu/Edit/Tools/Vertex Tool",
      ShortcutCategory::ToolsAndGeometry,
      ToolActivationKind::Manipulation,
      "geometry",
      true,
      true,
      [](const MapViewToolBox& tb) { return tb.vertexToolActive(); },
      [](const MapViewToolBox& tb) { return tb.canToggleAnyVertexTool(); },
      makeIdempotentArm(
        [](const MapViewToolBox& tb) { return tb.vertexToolActive(); },
        [](const MapViewToolBox& tb) { return tb.canToggleAnyVertexTool(); },
        [](MapViewToolBox& tb) { tb.toggleVertexTool(); }),
      [](MapViewToolBox& tb) { tb.toggleVertexTool(); },
    },
    {
      "edge_tool",
      "Edge Tool",
      "EdgeTool.svg",
      "Menu/Edit/Tools/Edge Tool",
      ShortcutCategory::ToolsAndGeometry,
      ToolActivationKind::Manipulation,
      "geometry",
      true,
      true,
      [](const MapViewToolBox& tb) { return tb.edgeToolActive(); },
      [](const MapViewToolBox& tb) { return tb.canToggleAnyVertexTool(); },
      makeIdempotentArm(
        [](const MapViewToolBox& tb) { return tb.edgeToolActive(); },
        [](const MapViewToolBox& tb) { return tb.canToggleAnyVertexTool(); },
        [](MapViewToolBox& tb) { tb.toggleEdgeTool(); }),
      [](MapViewToolBox& tb) { tb.toggleEdgeTool(); },
    },
    {
      "face_tool",
      "Face Tool",
      "FaceTool.svg",
      "Menu/Edit/Tools/Face Tool",
      ShortcutCategory::ToolsAndGeometry,
      ToolActivationKind::Manipulation,
      "geometry",
      true,
      true,
      [](const MapViewToolBox& tb) { return tb.faceToolActive(); },
      [](const MapViewToolBox& tb) { return tb.canToggleAnyVertexTool(); },
      makeIdempotentArm(
        [](const MapViewToolBox& tb) { return tb.faceToolActive(); },
        [](const MapViewToolBox& tb) { return tb.canToggleAnyVertexTool(); },
        [](MapViewToolBox& tb) { tb.toggleFaceTool(); }),
      [](MapViewToolBox& tb) { tb.toggleFaceTool(); },
    },
    {
      "sculpt_tool",
      "Sculpt Tool",
      "SculptPaintTool.svg",
      "Menu/Edit/Tools/Sculpt and Paint Tool",
      ShortcutCategory::ToolsAndGeometry,
      ToolActivationKind::Manipulation,
      "sculpt",
      true,
      true,
      [](const MapViewToolBox& tb) { return tb.sculptPaintToolActive(); },
      [](const MapViewToolBox& tb) { return tb.canToggleSculptPaintTool(); },
      makeIdempotentArm(
        [](const MapViewToolBox& tb) { return tb.sculptPaintToolActive(); },
        [](const MapViewToolBox& tb) { return tb.canToggleSculptPaintTool(); },
        [](MapViewToolBox& tb) { tb.toggleSculptPaintTool(); }),
      [](MapViewToolBox& tb) { tb.toggleSculptPaintTool(); },
    },
    {
      "control_point_tool",
      "Control Point Tool",
      "ControlPointTool.svg",
      "Menu/Edit/Tools/Control Point Tool",
      ShortcutCategory::ToolsAndGeometry,
      ToolActivationKind::Manipulation,
      "geometry",
      true,
      true,
      [](const MapViewToolBox& tb) { return tb.controlPointToolActive(); },
      [](const MapViewToolBox& tb) { return tb.canToggleControlPointTool(); },
      makeIdempotentArm(
        [](const MapViewToolBox& tb) { return tb.controlPointToolActive(); },
        [](const MapViewToolBox& tb) { return tb.canToggleControlPointTool(); },
        [](MapViewToolBox& tb) { tb.toggleControlPointTool(); }),
      [](MapViewToolBox& tb) { tb.toggleControlPointTool(); },
    },
    {
      "rotate_tool",
      "Rotate Tool",
      "RotateTool.svg",
      "Menu/Edit/Tools/Rotate Tool",
      ShortcutCategory::ToolsAndGeometry,
      ToolActivationKind::Manipulation,
      "geometry",
      true,
      true,
      [](const MapViewToolBox& tb) { return tb.rotateToolActive(); },
      [](const MapViewToolBox& tb) { return tb.canToggleRotateTool(); },
      makeIdempotentArm(
        [](const MapViewToolBox& tb) { return tb.rotateToolActive(); },
        [](const MapViewToolBox& tb) { return tb.canToggleRotateTool(); },
        [](MapViewToolBox& tb) { tb.toggleRotateTool(); }),
      [](MapViewToolBox& tb) { tb.toggleRotateTool(); },
    },
    {
      "scale_tool",
      "Scale Tool",
      "ScaleTool.svg",
      "Menu/Edit/Tools/Scale Tool",
      ShortcutCategory::ToolsAndGeometry,
      ToolActivationKind::Manipulation,
      "geometry",
      true,
      true,
      [](const MapViewToolBox& tb) { return tb.scaleToolActive(); },
      [](const MapViewToolBox& tb) { return tb.canToggleScaleTool(); },
      makeIdempotentArm(
        [](const MapViewToolBox& tb) { return tb.scaleToolActive(); },
        [](const MapViewToolBox& tb) { return tb.canToggleScaleTool(); },
        [](MapViewToolBox& tb) { tb.toggleScaleTool(); }),
      [](MapViewToolBox& tb) { tb.toggleScaleTool(); },
    },
    {
      "shear_tool",
      "Shear Tool",
      "ShearTool.svg",
      "Menu/Edit/Tools/Shear Tool",
      ShortcutCategory::ToolsAndGeometry,
      ToolActivationKind::Manipulation,
      "geometry",
      true,
      true,
      [](const MapViewToolBox& tb) { return tb.shearToolActive(); },
      [](const MapViewToolBox& tb) { return tb.canToggleShearTool(); },
      makeIdempotentArm(
        [](const MapViewToolBox& tb) { return tb.shearToolActive(); },
        [](const MapViewToolBox& tb) { return tb.canToggleShearTool(); },
        [](MapViewToolBox& tb) { tb.toggleShearTool(); }),
      [](MapViewToolBox& tb) { tb.toggleShearTool(); },
    },
    {
      "sweep_tool",
      "Sweep Tool",
      "SweepTool.svg",
      "Menu/Edit/Tools/Sweep Tool",
      ShortcutCategory::ToolsAndGeometry,
      ToolActivationKind::Manipulation,
      "geometry",
      true,
      true,
      [](const MapViewToolBox& tb) { return tb.sweepToolActive(); },
      [](const MapViewToolBox& tb) { return tb.canToggleSweepTool(); },
      makeIdempotentArm(
        [](const MapViewToolBox& tb) { return tb.sweepToolActive(); },
        [](const MapViewToolBox& tb) { return tb.canToggleSweepTool(); },
        [](MapViewToolBox& tb) { tb.toggleSweepTool(); }),
      [](MapViewToolBox& tb) { tb.toggleSweepTool(); },
    },
    {
      "bevel_tool",
      "Bevel Tool",
      "BevelTool.svg",
      "Menu/Edit/Tools/Bevel Tool",
      ShortcutCategory::ToolsAndGeometry,
      ToolActivationKind::Manipulation,
      "geometry",
      true,
      true,
      [](const MapViewToolBox& tb) { return tb.bevelToolActive(); },
      [](const MapViewToolBox& tb) { return tb.canToggleBevelTool(); },
      makeIdempotentArm(
        [](const MapViewToolBox& tb) { return tb.bevelToolActive(); },
        [](const MapViewToolBox& tb) { return tb.canToggleBevelTool(); },
        [](MapViewToolBox& tb) { tb.toggleBevelTool(); }),
      [](MapViewToolBox& tb) { tb.toggleBevelTool(); },
    },
    {
      "twist_tool",
      "Twist Tool",
      "TwistTool.svg",
      "Menu/Edit/Tools/Twist Tool",
      ShortcutCategory::ToolsAndGeometry,
      ToolActivationKind::Manipulation,
      "geometry",
      true,
      true,
      [](const MapViewToolBox& tb) { return tb.twistToolActive(); },
      [](const MapViewToolBox& tb) { return tb.canToggleTwistTool(); },
      makeIdempotentArm(
        [](const MapViewToolBox& tb) { return tb.twistToolActive(); },
        [](const MapViewToolBox& tb) { return tb.canToggleTwistTool(); },
        [](MapViewToolBox& tb) { tb.toggleTwistTool(); }),
      [](MapViewToolBox& tb) { tb.toggleTwistTool(); },
    },
    {
      "bend_tool",
      "Bend Tool",
      "BendTool.svg",
      "Menu/Edit/Tools/Bend Tool",
      ShortcutCategory::ToolsAndGeometry,
      ToolActivationKind::Manipulation,
      "geometry",
      true,
      true,
      [](const MapViewToolBox& tb) { return tb.bendToolActive(); },
      [](const MapViewToolBox& tb) { return tb.canToggleBendTool(); },
      makeIdempotentArm(
        [](const MapViewToolBox& tb) { return tb.bendToolActive(); },
        [](const MapViewToolBox& tb) { return tb.canToggleBendTool(); },
        [](MapViewToolBox& tb) { tb.toggleBendTool(); }),
      [](MapViewToolBox& tb) { tb.toggleBendTool(); },
    },
    {
      "boolean_subtract",
      "Boolean Subtract Tool",
      "BooleanSubtractTool.svg",
      "Menu/Edit/Tools/Boolean Subtract Tool",
      ShortcutCategory::ToolsAndGeometry,
      ToolActivationKind::Manipulation,
      "geometry",
      true,
      true,
      [](const MapViewToolBox& tb) { return tb.booleanSubtractToolActive(); },
      [](const MapViewToolBox& tb) { return tb.canToggleBooleanSubtractTool(); },
      makeIdempotentArm(
        [](const MapViewToolBox& tb) { return tb.booleanSubtractToolActive(); },
        [](const MapViewToolBox& tb) { return tb.canToggleBooleanSubtractTool(); },
        [](MapViewToolBox& tb) { tb.toggleBooleanSubtractTool(); }),
      [](MapViewToolBox& tb) { tb.toggleBooleanSubtractTool(); },
    },
    {
      "boolean_union",
      "Boolean Union Tool",
      "BooleanUnionTool.svg",
      "Menu/Edit/Tools/Boolean Union Tool",
      ShortcutCategory::ToolsAndGeometry,
      ToolActivationKind::Manipulation,
      "geometry",
      true,
      true,
      [](const MapViewToolBox& tb) { return tb.booleanUnionToolActive(); },
      [](const MapViewToolBox& tb) { return tb.canToggleBooleanUnionTool(); },
      makeIdempotentArm(
        [](const MapViewToolBox& tb) { return tb.booleanUnionToolActive(); },
        [](const MapViewToolBox& tb) { return tb.canToggleBooleanUnionTool(); },
        [](MapViewToolBox& tb) { tb.toggleBooleanUnionTool(); }),
      [](MapViewToolBox& tb) { tb.toggleBooleanUnionTool(); },
    },
    {
      "boolean_intersect",
      "Boolean Intersect Tool",
      "BooleanIntersectTool.svg",
      "Menu/Edit/Tools/Boolean Intersect Tool",
      ShortcutCategory::ToolsAndGeometry,
      ToolActivationKind::Manipulation,
      "geometry",
      true,
      true,
      [](const MapViewToolBox& tb) { return tb.booleanIntersectToolActive(); },
      [](const MapViewToolBox& tb) { return tb.canToggleBooleanIntersectTool(); },
      makeIdempotentArm(
        [](const MapViewToolBox& tb) { return tb.booleanIntersectToolActive(); },
        [](const MapViewToolBox& tb) { return tb.canToggleBooleanIntersectTool(); },
        [](MapViewToolBox& tb) { tb.toggleBooleanIntersectTool(); }),
      [](MapViewToolBox& tb) { tb.toggleBooleanIntersectTool(); },
    },
    {
      "modal_extrude_tool",
      "Modal Face Extrude",
      "FaceTool.svg",
      "Menu/Edit/Tools/Modal Face Extrude",
      ShortcutCategory::ToolsAndGeometry,
      ToolActivationKind::ModeToggle,
      "geometry",
      true,
      true,
      [](const MapViewToolBox& tb) { return tb.modalExtrudeToolActive(); },
      [](const MapViewToolBox& tb) { return tb.canToggleModalExtrudeTool(); },
      makeIdempotentArm(
        [](const MapViewToolBox& tb) { return tb.modalExtrudeToolActive(); },
        [](const MapViewToolBox& tb) { return tb.canToggleModalExtrudeTool(); },
        [](MapViewToolBox& tb) { tb.toggleModalExtrudeTool(); }),
      [](MapViewToolBox& tb) { tb.toggleModalExtrudeTool(); },
    },
    {
      "light_volume_tool",
      "Light Volume Tool",
      "LightEditor.svg",
      "",
      ShortcutCategory::ToolsAndGeometry,
      ToolActivationKind::Creation,
      "",
      true,
      false,
      [](const MapViewToolBox& tb) { return tb.lightVolumeToolActive(); },
      [](const MapViewToolBox& tb) { return !tb.dragging(); },
      [](MapViewToolBox& tb) {
        if (tb.dragging())
        {
          return;
        }
        tb.lightVolumeTool().setMode(LightVolumeTool::Mode::Draw);
        if (!tb.lightVolumeToolActive())
        {
          tb.activateTool(tb.lightVolumeTool());
        }
      },
      [](MapViewToolBox& tb) {
        if (tb.dragging())
        {
          return;
        }
        auto& tool = tb.lightVolumeTool();
        if (tool.active() && tool.mode() == LightVolumeTool::Mode::Draw)
        {
          tb.deactivateTool(tool);
        }
        else
        {
          tool.setMode(LightVolumeTool::Mode::Draw);
          if (!tool.active())
          {
            tb.activateTool(tool);
          }
        }
      },
    },
  };
  return descriptors;
}

const ToolDescriptor* findToolDescriptor(const std::string_view id)
{
  const auto& all = toolDescriptors();
  const auto it = std::ranges::find_if(
    all, [&](const auto& desc) { return desc.id == id; });
  return it != all.end() ? &(*it) : nullptr;
}

const ToolDescriptor* findToolDescriptorByActionPath(const std::string_view actionPrefPath)
{
  if (actionPrefPath.empty())
  {
    return nullptr;
  }
  const auto& all = toolDescriptors();
  const auto it = std::ranges::find_if(all, [&](const auto& desc) {
    return !desc.actionPrefPath.empty() && desc.actionPrefPath == actionPrefPath;
  });
  return it != all.end() ? &(*it) : nullptr;
}

} // namespace tb::ui
