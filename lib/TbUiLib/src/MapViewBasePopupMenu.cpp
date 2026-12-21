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

#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QCoreApplication>
#include <QCursor>
#include <QEvent>
#include <QIcon>
#include <QMenu>
#include <QMetaObject>
#include <QMouseEvent>
#include <QPointer>
#include <QString>
#include <QVariant>
#include <QtGlobal>

#include "ui/MapViewBase.h"

#include "base/PreferenceManager.h"
#include "gl/MaterialManager.h"
#include "mdl/BrushFace.h"
#include "mdl/BrushNode.h"
#include "mdl/EditorContext.h"
#include "mdl/EntityDefinition.h"
#include "mdl/EntityDefinitionGroup.h"
#include "mdl/EntityDefinitionManager.h"
#include "mdl/EntityDefinitionUtils.h"
#include "mdl/EntityNode.h"
#include "mdl/EntityProperties.h"
#include "mdl/GroupNode.h"
#include "mdl/HitAdapter.h"
#include "mdl/HitFilter.h"
#include "mdl/LayerNode.h"
#include "mdl/Map.h"
#include "mdl/MapFormat.h"
#include "mdl/Map_Layers.h"
#include "mdl/Map_Selection.h"
#include "mdl/ModelUtils.h"
#include "mdl/PatchNode.h"
#include "mdl/Transaction.h"
#include "mdl/WorldNode.h"
#include "prefs/Preferences.h"
#include "ui/AssembleBrushTool.h"
#include "ui/AssemblePatchTool.h"
#include "ui/Console.h"
#include "ui/DrawShapeToolExtensionKind.h"
#include "ui/EntityInspector.h"
#include "ui/FaceInspector.h"
#include "ui/ImageUtils.h"
#include "ui/IssueBrowser.h"
#include "ui/MapDocument.h"
#include "ui/MapInspector.h"
#include "ui/MapViewToolBox.h"
#include "ui/MapWindow.h"
#include "ui/RadialMenuConfig.h"
#include "ui/RadialMenuWidget.h"
#include "ui/SidebarManager.h"
#include "ui/SidebarPanel.h"
#include "ui/ToolDescriptor.h"

#include "kd/overload.h"
#include "kd/string_compare.h"

#include <algorithm>
#include <filesystem>
#include <memory>
#include <optional>
#include <ranges>
#include <string>
#include <utility>
#include <vector>

namespace tb::ui
{
namespace
{

const mdl::EntityDefinition* findQuickPointEntityDefinition(
  const mdl::EntityDefinitionManager& manager, const bool isLight)
{
  const mdl::EntityDefinition* best = nullptr;
  int bestRank = 100;

  for (const auto& def : manager.definitions())
  {
    if (mdl::getType(def) != mdl::EntityDefinitionType::Point || !def.pointEntityDefinition)
    {
      continue;
    }

    int rank = 100;
    if (isLight)
    {
      if (kdl::ci::str_is_equal(def.name, "light"))
      {
        return &def;
      }
      if (kdl::ci::str_is_equal(def.name, "idLight"))
      {
        rank = 1;
      }
      else if (kdl::ci::str_is_prefix(def.name, "light_"))
      {
        rank = 2;
      }
    }
    else
    {
      if (kdl::ci::str_is_equal(def.name, "speaker"))
      {
        return &def;
      }
      if (kdl::ci::str_is_equal(def.name, "idSound"))
      {
        rank = 1;
      }
      else if (kdl::ci::str_is_equal(def.name, "ambient_sound"))
      {
        rank = 2;
      }
      else if (kdl::ci::str_is_prefix(def.name, "sound_"))
      {
        rank = 3;
      }
    }

    if (
      rank < bestRank
      || (rank == bestRank && best && kdl::ci::str_compare(def.name, best->name) < 0))
    {
      best = &def;
      bestRank = rank;
    }
  }

  return best;
}

} // namespace

struct MapViewBase::PopupMenuState
{
  bool initialized = false;
  bool nodesValid = true;
  mdl::Node* clickedTarget = nullptr;
  bool clickedSelectable = false;
  bool clickedIsBrush = false;
  bool clickedIsPatch = false;
  bool clickedIsGeometry = false;
  NotifierConnection validityConn;

  static bool isToolImposedSelectionBlock(const MapViewToolBox& toolBox)
  {
    return toolBox.curveShapeToolActive()
           || (toolBox.assembleBrushToolActive()
               && !toolBox.assembleBrushTool().shapeKind().has_value())
           || (toolBox.assemblePatchToolActive()
               && toolBox.assemblePatchTool().shapeKind() == PatchShapeKind::Freeform);
  }

  static bool ensureClickedNodeSelected(
    const QPointer<MapViewBase>& self, const std::shared_ptr<PopupMenuState>& state)
  {
    if (
      !self || !state || !state->nodesValid || !state->clickedTarget
      || !state->clickedSelectable)
    {
      return false;
    }
    if (state->clickedTarget->selected())
    {
      return false;
    }
    auto& curMap = self->m_document.map();
    if (
      !curMap.editorContext().canChangeSelection()
      || !curMap.editorContext().selectable(*state->clickedTarget))
    {
      return false;
    }
    auto transaction = mdl::Transaction{curMap, "Select Object"};
    mdl::deselectAll(curMap);
    mdl::selectNodes(curMap, {state->clickedTarget});
    transaction.commit();
    return true;
  }

  template <typename CanToggleFn, typename IsActiveFn, typename ToggleFn>
  static void activateToolWithAutoSelect(
    const QPointer<MapViewBase>& self,
    const std::shared_ptr<PopupMenuState>& state,
    CanToggleFn&& canToggleFn,
    IsActiveFn&& isActiveFn,
    ToggleFn&& toggleFn,
    const bool autoSelectClicked = true)
  {
    if (!self)
    {
      return;
    }
    const bool toolBlockedSelection = isToolImposedSelectionBlock(self->m_toolBox);
    if (toolBlockedSelection)
    {
      // Switching out of a tool that imposes blockSelection (e.g. Curve / Freeform):
      // arm the target tool first so blockSelection clears, then auto-select the clicked node.
      if (!isActiveFn(*self) && canToggleFn(*self))
      {
        toggleFn(*self);
      }
      if (autoSelectClicked)
      {
        ensureClickedNodeSelected(self, state);
      }
      return;
    }

    if (autoSelectClicked)
    {
      ensureClickedNodeSelected(self, state);
    }
    if (!isActiveFn(*self) && canToggleFn(*self))
    {
      toggleFn(*self);
    }
  }

  static void activateBrushShape(
    const QPointer<MapViewBase>& self,
    const std::shared_ptr<PopupMenuState>& /*state*/,
    const std::optional<DrawShapeToolExtensionKind> kind)
  {
    if (!self)
    {
      return;
    }
    self->m_toolBox.assembleBrushTool().setShapeKind(kind);
    self->m_toolBox.activateAssembleBrushTool();
  }

  static bool isValidLayer(const mdl::Map& map, const mdl::LayerNode* layerNode)
  {
    if (!layerNode)
    {
      return false;
    }
    const auto allLayers = map.worldNode().allLayers();
    return std::ranges::any_of(
      allLayers, [layerNode](const mdl::LayerNode* candidate) { return candidate == layerNode; });
  }

  static std::vector<mdl::LayerNode*> filterValidLayers(
    const mdl::Map& map, const std::vector<mdl::LayerNode*>& layers)
  {
    const auto allLayers = map.worldNode().allLayers();
    auto valid = std::vector<mdl::LayerNode*>{};
    valid.reserve(layers.size());
    for (auto* layer : layers)
    {
      if (
        layer
        && std::ranges::any_of(
          allLayers,
          [layer](const mdl::LayerNode* candidate) { return candidate == layer; }))
      {
        valid.push_back(layer);
      }
    }
    return valid;
  }
};

void MapViewBase::doShowPopupMenu()
{
  if (m_popupMenuOpen || m_popupMenuPending)
  {
    return;
  }

  m_popupMenuPending = true;
  // We process input events during paint event processing, but we cannot show a popup
  // menu during paint processing, so we enqueue an event for later.
  QMetaObject::invokeMethod(this, "showPopupMenuLater", Qt::QueuedConnection);
}

std::vector<RadialMenuSector> MapViewBase::buildRadialMenuSectorsForTesting(
  const mdl::PickResult* pickResultOverride)
{
  auto state = std::make_shared<PopupMenuState>();
  const auto config = parseRadialMenuConfig(pref(Preferences::RadialMenuConfig));
  return buildRadialMenuSectors(
    config, state, pickResultOverride ? *pickResultOverride : pickResult());
}

std::vector<RadialMenuAction> MapViewBase::buildRadialMenuQuickAccessForTesting(
  const mdl::PickResult* pickResultOverride)
{
  auto state = std::make_shared<PopupMenuState>();
  const auto config = parseRadialMenuConfig(pref(Preferences::RadialMenuConfig));
  return buildRadialMenuQuickAccess(
    config, state, pickResultOverride ? *pickResultOverride : pickResult());
}

void MapViewBase::initPopupMenuState(
  const std::shared_ptr<PopupMenuState>& state,
  const mdl::PickResult& currentPickResult)
{
  if (!state || state->initialized)
  {
    return;
  }
  state->initialized = true;

  const auto weakState = std::weak_ptr<PopupMenuState>{state};
  state->validityConn += m_document.nodesWillBeRemovedNotifier.connect(
    [weakState](const auto&) {
      if (auto locked = weakState.lock())
      {
        locked->nodesValid = false;
        locked->clickedTarget = nullptr;
      }
    });
  state->validityConn += m_document.documentWasLoadedNotifier.connect([weakState]() {
    if (auto locked = weakState.lock())
    {
      locked->nodesValid = false;
      locked->clickedTarget = nullptr;
    }
  });

  const auto& map = m_document.map();
  using namespace mdl::HitFilters;

  auto* hitNode = mdl::hitToNode(currentPickResult.first(type(mdl::nodeHitType())));
  auto* clickedGroup = hitNode ? mdl::findOutermostClosedGroup(hitNode) : nullptr;
  mdl::Node* clickedTarget =
    clickedGroup ? static_cast<mdl::Node*>(clickedGroup) : hitNode;
  const bool canChangeOrToolBlocked =
    map.editorContext().canChangeSelection()
    || PopupMenuState::isToolImposedSelectionBlock(m_toolBox);
  const bool clickedSelectable =
    clickedTarget && canChangeOrToolBlocked
    && map.editorContext().selectable(*clickedTarget);
  const bool clickedIsBrush =
    clickedSelectable && dynamic_cast<mdl::BrushNode*>(clickedTarget) != nullptr;
  const bool clickedIsPatch =
    clickedSelectable && dynamic_cast<mdl::PatchNode*>(clickedTarget) != nullptr;
  const bool clickedIsGeometry = clickedIsBrush || clickedIsPatch;

  state->clickedTarget = clickedTarget;
  state->clickedSelectable = clickedSelectable;
  state->clickedIsBrush = clickedIsBrush;
  state->clickedIsPatch = clickedIsPatch;
  state->clickedIsGeometry = clickedIsGeometry;
}

RadialMenuSector MapViewBase::buildRadialSectorForCategory(
  const QString& categoryId,
  const RadialMenuConfigData& config,
  const std::shared_ptr<PopupMenuState>& state,
  const mdl::PickResult& currentPickResult)
{
  initPopupMenuState(state, currentPickResult);

  const auto hasQuickAccessId = [&](const QLatin1StringView id) {
    return std::ranges::find(config.quickAccessIds, id) != config.quickAccessIds.end();
  };

  auto self = QPointer<MapViewBase>{this};
  auto* mapWindow = dynamic_cast<MapWindow*>(window());
  auto win = QPointer<MapWindow>{mapWindow};

  auto& map = m_document.map();
  const auto& nodes = map.selection().nodes;
  const bool clickedIsBrush = state->clickedIsBrush;
  const bool clickedIsPatch = state->clickedIsPatch;
  const bool clickedIsGeometry = state->clickedIsGeometry;

  using namespace mdl::HitFilters;
  auto* hitNode = mdl::hitToNode(currentPickResult.first(type(mdl::nodeHitType())));

  const auto addMainMenuAction =
    [mapWindow, win](
      std::vector<RadialMenuAction>& target,
      const std::filesystem::path& path,
      const QString& labelOverride = {},
      const char* fallbackIconFile = nullptr) {
      if (!mapWindow)
      {
        return;
      }
      auto* qAct = mapWindow->findAction(path);
      if (!qAct)
      {
        return;
      }

      auto item = RadialMenuAction{};
      item.label = labelOverride.isEmpty() ? qAct->text() : labelOverride;
      item.icon =
        !qAct->icon().isNull()
          ? qAct->icon()
          : (fallbackIconFile ? loadSVGIcon(fallbackIconFile) : QIcon{});
      item.enabled = qAct->isEnabled();
      item.checked = qAct->isCheckable() && qAct->isChecked();
      item.callback = [win, path]() {
        if (win)
        {
          if (auto* a = win->findAction(path); a && a->isEnabled())
          {
            a->trigger();
          }
        }
      };
      target.push_back(std::move(item));
    };

  if (categoryId == QStringLiteral("properties"))
  {
    auto sector = RadialMenuSector{};
    sector.label = tr("Properties");
    sector.icon = loadSVGIcon("EntityInspector.svg");
    sector.enabled = mapWindow != nullptr;
    sector.callback = [self, win, state]() {
      if (!self || !win)
      {
        return;
      }
      PopupMenuState::ensureClickedNodeSelected(self, state);
      win->openEntityProperties();
    };
    return sector;
  }

  if (categoryId == QStringLiteral("geometry"))
  {
    auto sector = RadialMenuSector{};
    sector.label = tr("Geometry");
    sector.icon = loadSVGIcon("GeometryTools.svg");
    sector.hasActiveTool =
      m_toolBox.anyGeometryToolActive() || m_toolBox.clipToolActive()
      || m_toolBox.rotateToolActive() || m_toolBox.scaleToolActive()
      || m_toolBox.anyVertexToolActive() || m_toolBox.controlPointToolActive()
      || m_toolBox.modalExtrudeToolActive();

    const auto addGeometryTool = [self, state, &sector](
                                   const QString& label,
                                   const char* iconFile,
                                   const bool enabled,
                                   const bool checked,
                                   auto canToggleFn,
                                   auto isActiveFn,
                                   auto toggleFn,
                                   const bool autoSelectClicked = true) {
      auto item = RadialMenuAction{};
      item.label = label;
      item.icon = loadSVGIcon(iconFile);
      item.enabled = enabled;
      item.checked = checked;
      item.callback =
        [self, state, canToggleFn, isActiveFn, toggleFn, autoSelectClicked]() {
          PopupMenuState::activateToolWithAutoSelect(
            self, state, canToggleFn, isActiveFn, toggleFn, autoSelectClicked);
        };
      sector.items.push_back(std::move(item));
    };

    addGeometryTool(
      tr("Shear"),
      "ShearTool.svg",
      m_toolBox.canToggleShearTool() || clickedIsBrush,
      m_toolBox.shearToolActive(),
      [](MapViewBase& v) { return v.m_toolBox.canToggleShearTool(); },
      [](MapViewBase& v) { return v.m_toolBox.shearToolActive(); },
      [](MapViewBase& v) { v.m_toolBox.toggleShearTool(); });
    addGeometryTool(
      tr("Sweep"),
      "SweepTool.svg",
      m_toolBox.canToggleSweepTool() || clickedIsBrush,
      m_toolBox.sweepToolActive(),
      [](MapViewBase& v) { return v.m_toolBox.canToggleSweepTool(); },
      [](MapViewBase& v) { return v.m_toolBox.sweepToolActive(); },
      [](MapViewBase& v) { v.m_toolBox.toggleSweepTool(); });
    addGeometryTool(
      tr("Bevel"),
      "BevelTool.svg",
      m_toolBox.canToggleBevelTool() || clickedIsBrush,
      m_toolBox.bevelToolActive(),
      [](MapViewBase& v) { return v.m_toolBox.canToggleBevelTool(); },
      [](MapViewBase& v) { return v.m_toolBox.bevelToolActive(); },
      [](MapViewBase& v) { v.m_toolBox.toggleBevelTool(); });
    addGeometryTool(
      tr("Twist"),
      "TwistTool.svg",
      m_toolBox.canToggleTwistTool() || clickedIsBrush,
      m_toolBox.twistToolActive(),
      [](MapViewBase& v) { return v.m_toolBox.canToggleTwistTool(); },
      [](MapViewBase& v) { return v.m_toolBox.twistToolActive(); },
      [](MapViewBase& v) { v.m_toolBox.toggleTwistTool(); });
    addGeometryTool(
      tr("Bend"),
      "BendTool.svg",
      m_toolBox.canToggleBendTool() || clickedIsBrush,
      m_toolBox.bendToolActive(),
      [](MapViewBase& v) { return v.m_toolBox.canToggleBendTool(); },
      [](MapViewBase& v) { return v.m_toolBox.bendToolActive(); },
      [](MapViewBase& v) { v.m_toolBox.toggleBendTool(); });
    addGeometryTool(
      tr("Clip / Inset"),
      "ClipTool.svg",
      m_toolBox.canToggleClipTool() || clickedIsGeometry,
      m_toolBox.clipToolActive(),
      [](MapViewBase& v) { return v.m_toolBox.canToggleClipTool(); },
      [](MapViewBase& v) { return v.m_toolBox.clipToolActive(); },
      [](MapViewBase& v) { v.m_toolBox.toggleClipTool(); });
    addGeometryTool(
      tr("Subtract"),
      "BooleanSubtractTool.svg",
      m_toolBox.canToggleBooleanSubtractTool() || clickedIsBrush,
      m_toolBox.booleanSubtractToolActive(),
      [](MapViewBase& v) { return v.m_toolBox.canToggleBooleanSubtractTool(); },
      [](MapViewBase& v) { return v.m_toolBox.booleanSubtractToolActive(); },
      [](MapViewBase& v) { v.m_toolBox.toggleBooleanSubtractTool(); });
    addGeometryTool(
      tr("Union"),
      "BooleanUnionTool.svg",
      m_toolBox.canToggleBooleanUnionTool() || clickedIsBrush,
      m_toolBox.booleanUnionToolActive(),
      [](MapViewBase& v) { return v.m_toolBox.canToggleBooleanUnionTool(); },
      [](MapViewBase& v) { return v.m_toolBox.booleanUnionToolActive(); },
      [](MapViewBase& v) { v.m_toolBox.toggleBooleanUnionTool(); });
    addGeometryTool(
      tr("Intersect"),
      "BooleanIntersectTool.svg",
      m_toolBox.canToggleBooleanIntersectTool() || clickedIsBrush,
      m_toolBox.booleanIntersectToolActive(),
      [](MapViewBase& v) { return v.m_toolBox.canToggleBooleanIntersectTool(); },
      [](MapViewBase& v) { return v.m_toolBox.booleanIntersectToolActive(); },
      [](MapViewBase& v) { v.m_toolBox.toggleBooleanIntersectTool(); });
    addGeometryTool(
      tr("Rotate"),
      "RotateTool.svg",
      m_toolBox.canToggleRotateTool() || clickedIsGeometry,
      m_toolBox.rotateToolActive(),
      [](MapViewBase& v) { return v.m_toolBox.canToggleRotateTool(); },
      [](MapViewBase& v) { return v.m_toolBox.rotateToolActive(); },
      [](MapViewBase& v) { v.m_toolBox.toggleRotateTool(); });
    addGeometryTool(
      tr("Scale"),
      "ScaleTool.svg",
      m_toolBox.canToggleScaleTool() || clickedIsGeometry,
      m_toolBox.scaleToolActive(),
      [](MapViewBase& v) { return v.m_toolBox.canToggleScaleTool(); },
      [](MapViewBase& v) { return v.m_toolBox.scaleToolActive(); },
      [](MapViewBase& v) { v.m_toolBox.toggleScaleTool(); });

    sector.items.push_back(RadialMenuAction::separator());

    addGeometryTool(
      tr("Vertex"),
      "VertexTool.svg",
      m_toolBox.canToggleAnyVertexTool() || clickedIsBrush,
      m_toolBox.vertexToolActive(),
      [](MapViewBase& v) { return v.m_toolBox.canToggleAnyVertexTool(); },
      [](MapViewBase& v) { return v.m_toolBox.vertexToolActive(); },
      [](MapViewBase& v) { v.m_toolBox.toggleVertexTool(); });
    addGeometryTool(
      tr("Edge"),
      "EdgeTool.svg",
      m_toolBox.canToggleAnyVertexTool() || clickedIsBrush,
      m_toolBox.edgeToolActive(),
      [](MapViewBase& v) { return v.m_toolBox.canToggleAnyVertexTool(); },
      [](MapViewBase& v) { return v.m_toolBox.edgeToolActive(); },
      [](MapViewBase& v) { v.m_toolBox.toggleEdgeTool(); });
    addGeometryTool(
      tr("Face"),
      "FaceTool.svg",
      m_toolBox.canToggleAnyVertexTool() || clickedIsBrush,
      m_toolBox.faceToolActive(),
      [](MapViewBase& v) { return v.m_toolBox.canToggleAnyVertexTool(); },
      [](MapViewBase& v) { return v.m_toolBox.faceToolActive(); },
      [](MapViewBase& v) { v.m_toolBox.toggleFaceTool(); });
    addGeometryTool(
      tr("Control Points"),
      "ControlPointTool.svg",
      m_toolBox.canToggleControlPointTool() || clickedIsPatch,
      m_toolBox.controlPointToolActive(),
      [](MapViewBase& v) { return v.m_toolBox.canToggleControlPointTool(); },
      [](MapViewBase& v) { return v.m_toolBox.controlPointToolActive(); },
      [](MapViewBase& v) { v.m_toolBox.toggleControlPointTool(); });
    addGeometryTool(
      tr("Modal Face Extrude"),
      "FaceTool.svg",
      m_toolBox.canToggleModalExtrudeTool() || clickedIsBrush,
      m_toolBox.modalExtrudeToolActive(),
      [](MapViewBase& v) { return v.m_toolBox.canToggleModalExtrudeTool(); },
      [](MapViewBase& v) { return v.m_toolBox.modalExtrudeToolActive(); },
      [](MapViewBase& v) { v.m_toolBox.toggleModalExtrudeTool(); });

    sector.items.push_back(RadialMenuAction::separator());

    {
      auto snapItem = RadialMenuAction{};
      snapItem.label = tr("Snap Vertices to Grid");
      snapItem.icon = loadSVGIcon("VertexTool.svg");
      snapItem.enabled =
        mapWindow != nullptr && (mapWindow->canSnapVertices() || clickedIsGeometry);
      snapItem.callback = [self, win, state]() {
        if (!self || !win)
        {
          return;
        }
        PopupMenuState::ensureClickedNodeSelected(self, state);
        win->snapVerticesToGrid();
      };
      sector.items.push_back(std::move(snapItem));
    }
    {
      auto safeSnapItem = RadialMenuAction{};
      safeSnapItem.label = tr("Safe Snap Vertices to Grid");
      safeSnapItem.icon = loadSVGIcon("VertexTool.svg");
      safeSnapItem.enabled =
        mapWindow != nullptr && (mapWindow->canSnapVertices() || clickedIsGeometry);
      safeSnapItem.callback = [self, win, state]() {
        if (!self || !win)
        {
          return;
        }
        PopupMenuState::ensureClickedNodeSelected(self, state);
        win->safeSnapVerticesToGrid();
      };
      sector.items.push_back(std::move(safeSnapItem));
    }

    return sector;
  }

  if (categoryId == QStringLiteral("brush_shape"))
  {
    auto sector = RadialMenuSector{};
    sector.label = tr("Brush / Shape");
    sector.icon = loadSVGIcon("BrushTool.svg");
    sector.hasActiveTool =
      m_toolBox.assembleBrushToolActive() || m_toolBox.assemblePatchToolActive()
      || m_toolBox.curveShapeToolActive();

    const bool canAssembleBrush = m_toolBox.canToggleAssembleBrushTool();
    const bool brushActive = m_toolBox.assembleBrushToolActive();
    const auto activeShapeKind = m_toolBox.assembleBrushTool().shapeKind();

    {
      auto freeform = RadialMenuAction{};
      freeform.label = tr("Freeform Brush");
      freeform.icon = loadSVGIcon("BrushTool.svg");
      freeform.enabled = canAssembleBrush;
      freeform.checked = brushActive && !activeShapeKind.has_value();
      freeform.callback = [self, state]() {
        PopupMenuState::activateBrushShape(self, state, std::nullopt);
      };
      sector.items.push_back(std::move(freeform));
    }

    sector.items.push_back(RadialMenuAction::separator());

    struct ShapeEntry
    {
      DrawShapeToolExtensionKind kind;
      const char* label;
      const char* iconFile;
    };
    constexpr ShapeEntry shapeEntries[] = {
      {DrawShapeToolExtensionKind::Cuboid, "Cuboid", "ShapeTool_Cuboid.svg"},
      {DrawShapeToolExtensionKind::Stairs, "Stairs", "ShapeTool_Stairs.svg"},
      {DrawShapeToolExtensionKind::Arch, "Arch", "ShapeTool_Arch.svg"},
      {DrawShapeToolExtensionKind::Cylinder, "Cylinder", "ShapeTool_Cylinder.svg"},
      {DrawShapeToolExtensionKind::Cone, "Cone", "ShapeTool_Cone.svg"},
      {DrawShapeToolExtensionKind::UvSphere, "UV Sphere", "ShapeTool_UVSphere.svg"},
      {DrawShapeToolExtensionKind::IcoSphere, "Ico Sphere", "ShapeTool_IcoSphere.svg"},
      {DrawShapeToolExtensionKind::QuadSphere, "Quad Sphere", "ShapeTool_QuadSphere.svg"},
    };
    for (const auto& entry : shapeEntries)
    {
      auto item = RadialMenuAction{};
      item.label = tr(entry.label);
      item.icon = loadSVGIcon(entry.iconFile);
      item.enabled = canAssembleBrush;
      item.checked = brushActive && activeShapeKind == entry.kind;
      item.callback = [self, state, kind = entry.kind]() {
        PopupMenuState::activateBrushShape(self, state, kind);
      };
      sector.items.push_back(std::move(item));
    }

    sector.items.push_back(RadialMenuAction::separator());

    {
      auto patchItem = RadialMenuAction{};
      patchItem.label = tr("Bezier Patch");
      patchItem.icon = loadSVGIcon("PatchTool.svg");
      patchItem.enabled = m_toolBox.canToggleAssemblePatchTool();
      patchItem.checked = m_toolBox.assemblePatchToolActive();
      patchItem.callback = [self, state]() {
        PopupMenuState::activateToolWithAutoSelect(
          self,
          state,
          [](MapViewBase& v) { return v.m_toolBox.canToggleAssemblePatchTool(); },
          [](MapViewBase& v) { return v.m_toolBox.assemblePatchToolActive(); },
          [](MapViewBase& v) { v.m_toolBox.toggleAssemblePatchTool(); },
          false);
      };
      sector.items.push_back(std::move(patchItem));
    }

    {
      auto curveItem = RadialMenuAction{};
      curveItem.label = tr("Curve Shape");
      curveItem.icon = loadSVGIcon("CurveShapeTool.svg");
      curveItem.enabled = m_toolBox.canToggleCurveShapeTool();
      curveItem.checked = m_toolBox.curveShapeToolActive();
      curveItem.callback = [self, state]() {
        PopupMenuState::activateToolWithAutoSelect(
          self,
          state,
          [](MapViewBase& v) { return v.m_toolBox.canToggleCurveShapeTool(); },
          [](MapViewBase& v) { return v.m_toolBox.curveShapeToolActive(); },
          [](MapViewBase& v) { v.m_toolBox.toggleCurveShapeTool(); },
          false);
      };
      sector.items.push_back(std::move(curveItem));
    }

    return sector;
  }

  if (categoryId == QStringLiteral("sculpt"))
  {
    auto sector = RadialMenuSector{};
    sector.label = tr("Sculpt");
    sector.icon = loadSVGIcon("SculptPaintTool.svg");
    sector.enabled = m_toolBox.canToggleSculptPaintTool() || clickedIsGeometry;
    sector.hasActiveTool = m_toolBox.sculptPaintToolActive();
    sector.callback = [self, state]() {
      PopupMenuState::activateToolWithAutoSelect(
        self,
        state,
        [](MapViewBase& v) { return v.m_toolBox.canToggleSculptPaintTool(); },
        [](MapViewBase& v) { return v.m_toolBox.sculptPaintToolActive(); },
        [](MapViewBase& v) { v.m_toolBox.toggleSculptPaintTool(); });
    };
    return sector;
  }

  if (categoryId == QStringLiteral("create"))
  {
    const auto buildEntityGroupsActions =
      [this, self, state](
        const mdl::EntityDefinitionType defType, const bool enableBrush) {
        auto groupItems = std::vector<RadialMenuAction>{};
        const auto& curMap = m_document.map();
        for (const auto& group : curMap.entityDefinitionManager().groups())
        {
          auto creatableDefinitions =
            filterAndSort(group.definitions, defType, mdl::EntityDefinitionSortOrder::Name)
            | std::views::filter([](const auto* d) {
                return !kdl::cs::str_is_equal(
                  d->name, mdl::EntityPropertyValues::WorldspawnClassname);
              });

          if (!std::ranges::empty(creatableDefinitions))
          {
            auto groupAction = RadialMenuAction{};
            groupAction.label = QString::fromStdString(displayName(group));
            groupAction.enabled =
              defType == mdl::EntityDefinitionType::Point || enableBrush;

            for (const auto* definition : creatableDefinitions)
            {
              auto defAction = RadialMenuAction{};
              defAction.label =
                QString::fromStdString(std::string{mdl::getShortName(*definition)});
              const auto defName = definition->name;

              if (defType == mdl::EntityDefinitionType::Point)
              {
                defAction.enabled = curMap.editorContext().canChangeSelection();
                defAction.callback = [self, defName]() {
                  if (!self || !self->m_document.map().editorContext().canChangeSelection())
                  {
                    return;
                  }
                  if (
                    const auto* def =
                      self->m_document.map().entityDefinitionManager().definition(defName);
                    def && mdl::getType(*def) == mdl::EntityDefinitionType::Point
                    && def->pointEntityDefinition)
                  {
                    self->createPointEntity(*def);
                  }
                };
              }
              else
              {
                defAction.enabled = enableBrush;
                defAction.callback = [self, state, defName]() {
                  if (!self)
                  {
                    return;
                  }
                  if (!self->canCreateBrushEntity())
                  {
                    PopupMenuState::ensureClickedNodeSelected(self, state);
                  }
                  if (!self->canCreateBrushEntity())
                  {
                    return;
                  }
                  if (
                    const auto* def =
                      self->m_document.map().entityDefinitionManager().definition(defName);
                    def && mdl::getType(*def) == mdl::EntityDefinitionType::Brush)
                  {
                    self->createBrushEntity(*def);
                  }
                };
              }

              groupAction.submenu.push_back(std::move(defAction));
            }

            groupItems.push_back(std::move(groupAction));
          }
        }
        return groupItems;
      };

    auto& newNodeParent = findNewParentEntityForNodes(nodes, &currentPickResult);

    auto sector = RadialMenuSector{};
    sector.label = tr("Create");
    sector.icon = loadSVGIcon("Add.svg");

    const bool addFallbackLight = !hasQuickAccessId(QLatin1StringView{"create_light"});
    const bool addFallbackSound = !hasQuickAccessId(QLatin1StringView{"create_sound"});
    if (addFallbackLight || addFallbackSound)
    {
      const auto makeQuickEntityAction =
        [this, self, &map](
          const QString& label, const char* iconFile, const bool isLight) {
          const auto* entityDef =
            findQuickPointEntityDefinition(map.entityDefinitionManager(), isLight);
          auto item = RadialMenuAction{};
          item.label = label;
          item.icon = loadSVGIcon(iconFile);
          item.enabled = entityDef != nullptr && map.editorContext().canChangeSelection();
          if (entityDef)
          {
            const auto defName = entityDef->name;
            item.callback = [self, defName]() {
              if (!self || !self->m_document.map().editorContext().canChangeSelection())
              {
                return;
              }
              if (
                const auto* def =
                  self->m_document.map().entityDefinitionManager().definition(defName);
                def && mdl::getType(*def) == mdl::EntityDefinitionType::Point
                && def->pointEntityDefinition)
              {
                self->createPointEntity(*def);
              }
            };
          }
          return item;
        };

      if (addFallbackLight)
      {
        sector.items.push_back(
          makeQuickEntityAction(tr("Create Light"), "LightEditor.svg", true));
      }
      if (addFallbackSound)
      {
        sector.items.push_back(
          makeQuickEntityAction(tr("Create Sound"), "Add.svg", false));
      }
      sector.items.push_back(RadialMenuAction::separator());
    }

    {
      auto pointMenu = RadialMenuAction{};
      pointMenu.label = tr("Create Point Entity");
      pointMenu.submenu = buildEntityGroupsActions(mdl::EntityDefinitionType::Point, true);
      pointMenu.enabled =
        !pointMenu.submenu.empty() && map.editorContext().canChangeSelection();
      sector.items.push_back(std::move(pointMenu));
    }

    {
      const bool enableBrushEntity = canCreateBrushEntity() || clickedIsGeometry;
      auto brushMenu = RadialMenuAction{};
      brushMenu.label = tr("Designate Brush Entity");
      brushMenu.submenu =
        buildEntityGroupsActions(mdl::EntityDefinitionType::Brush, enableBrushEntity);
      brushMenu.enabled = !brushMenu.submenu.empty() && enableBrushEntity;
      sector.items.push_back(std::move(brushMenu));
    }

    auto contextualItems = std::vector<RadialMenuAction>{};

    if (map.selection().hasOnlyGeometryNodes())
    {
      auto structuralItem = RadialMenuAction{};
      structuralItem.label = tr("Make Structural");
      structuralItem.enabled = canMakeSelectionStructural();
      structuralItem.callback = [self]() {
        if (self && self->canMakeSelectionStructural())
        {
          self->makeSelectionStructural();
        }
      };
      contextualItems.push_back(std::move(structuralItem));

      const auto isEntity = newNodeParent.accept(kdl::overload(
        [](const mdl::WorldNode&) { return false; },
        [](const mdl::LayerNode&) { return false; },
        [](const mdl::GroupNode&) { return false; },
        [](const mdl::EntityNode&) { return true; },
        [](const mdl::BrushNode&) { return false; },
        [](const mdl::PatchNode&) { return false; }));

      if (isEntity && canReparentNodes(nodes, &newNodeParent))
      {
        auto moveToEntityItem = RadialMenuAction{};
        moveToEntityItem.label =
          tr("Move to Entity %1").arg(QString::fromStdString(newNodeParent.name()));
        moveToEntityItem.callback = [self, state]() {
          if (self && state && state->nodesValid)
          {
            self->moveSelectedNodesToEntity();
          }
        };
        contextualItems.push_back(std::move(moveToEntityItem));
      }
    }

    if (hitNode)
    {
      // brushes and patches report their containing entity, while a point entity is hit
      // directly
      const auto* entityNode = dynamic_cast<const mdl::EntityNodeBase*>(hitNode);
      if (!entityNode)
      {
        entityNode = mdl::findContainingEntity(hitNode);
      }

      if (entityNode && entityNode != &map.worldNode())
      {
        const auto classname = entityNode->entity().classname();
        auto selectAllItem = RadialMenuAction{};
        selectAllItem.label =
          tr("Select All %1").arg(QString::fromStdString(classname));
        selectAllItem.enabled = canSelectEntitiesWithClassname(map, classname);
        selectAllItem.callback = [self, classname]() {
          if (self && canSelectEntitiesWithClassname(self->m_document.map(), classname))
          {
            selectEntitiesWithClassname(self->m_document.map(), classname);
          }
        };
        contextualItems.push_back(std::move(selectAllItem));
      }
    }

    if (!contextualItems.empty())
    {
      sector.items.push_back(RadialMenuAction::separator());
      for (auto& item : contextualItems)
      {
        sector.items.push_back(std::move(item));
      }
    }

    return sector;
  }

  if (categoryId == QStringLiteral("groups"))
  {
    auto* currentGroup = map.editorContext().currentGroup();
    auto* newGroup = findNewGroupForObjects(nodes, &currentPickResult);
    auto* mergeGroup = findGroupToMergeGroupsInto(map.selection(), &currentPickResult);

    auto sector = RadialMenuSector{};
    sector.label = tr("Groups");
    sector.icon = loadSVGIcon("DuplicateObjects.svg");

    const size_t beforeFallbackGroupItems = sector.items.size();
    if (!hasQuickAccessId(QLatin1StringView{"group_objects"}))
    {
      addMainMenuAction(
        sector.items, "Menu/Edit/Group", tr("Group Objects"), "DuplicateObjects.svg");
    }
    if (!hasQuickAccessId(QLatin1StringView{"ungroup_objects"}))
    {
      addMainMenuAction(
        sector.items, "Menu/Edit/Ungroup", tr("Ungroup Objects"), "DuplicateObjects.svg");
    }
    if (!hasQuickAccessId(QLatin1StringView{"save_prefab"}))
    {
      addMainMenuAction(
        sector.items,
        "Menu/Edit/Save Selection as Prefab...",
        tr("Save Selection as Prefab..."),
        "Prefabs.svg");
    }
    if (sector.items.size() > beforeFallbackGroupItems)
    {
      sector.items.push_back(RadialMenuAction::separator());
    }

    {
      auto mergeItem = RadialMenuAction{};
      mergeItem.label =
        mergeGroup
          ? tr("Merge Groups into %1").arg(QString::fromStdString(mergeGroup->name()))
          : tr("Merge Groups");
      mergeItem.enabled = canMergeGroups(&currentPickResult);
      mergeItem.callback = [self, state]() {
        if (self && state && state->nodesValid && self->canMergeGroups())
        {
          self->mergeSelectedGroups();
        }
      };
      sector.items.push_back(std::move(mergeItem));
    }

    addMainMenuAction(sector.items, "Menu/Edit/Rename Groups");

    if (newGroup && canReparentNodes(nodes, newGroup))
    {
      auto addItem = RadialMenuAction{};
      addItem.label =
        tr("Add Objects to Group %1").arg(QString::fromStdString(newGroup->name()));
      addItem.callback = [self, state]() {
        if (self && state && state->nodesValid)
        {
          self->addSelectedObjectsToGroup();
        }
      };
      sector.items.push_back(std::move(addItem));
    }
    if (currentGroup && map.selection().hasNodes())
    {
      auto removeItem = RadialMenuAction{};
      removeItem.label =
        tr("Remove Objects from Group %1")
          .arg(QString::fromStdString(currentGroup->name()));
      removeItem.callback = [self, state]() {
        if (self && state && state->nodesValid)
        {
          self->removeSelectedObjectsFromGroup();
        }
      };
      sector.items.push_back(std::move(removeItem));
    }

    sector.items.push_back(RadialMenuAction::separator());

    // Linked group operations
    addMainMenuAction(sector.items, "Menu/Edit/Create Linked Duplicate");
    addMainMenuAction(sector.items, "Menu/Edit/Select Linked Groups");
    addMainMenuAction(sector.items, "Menu/Edit/Separate Linked Groups");
    addMainMenuAction(sector.items, "Menu/Edit/Extract Linked Groups");

    sector.items.push_back(RadialMenuAction::separator());

    // Layer operations
    const auto selectedObjectLayers = mdl::collectContainingLayersUserSorted(nodes);

    {
      auto moveToLayerItem = RadialMenuAction{};
      moveToLayerItem.label = tr("Move to Layer");
      for (auto* layerNode : map.worldNode().allLayersUserSorted())
      {
        auto layerItem = RadialMenuAction{};
        layerItem.label = QString::fromStdString(layerNode->name());
        layerItem.enabled = canMoveSelectedNodesToLayer(map, layerNode);
        layerItem.callback = [self, state, layerNode]() {
          if (!self || !state || !state->nodesValid)
          {
            return;
          }
          auto& curMap = self->m_document.map();
          if (
            PopupMenuState::isValidLayer(curMap, layerNode)
            && canMoveSelectedNodesToLayer(curMap, layerNode))
          {
            moveSelectedNodesToLayer(curMap, layerNode);
          }
        };
        moveToLayerItem.submenu.push_back(std::move(layerItem));
      }
      moveToLayerItem.enabled = std::ranges::any_of(
        moveToLayerItem.submenu, [](const auto& action) { return action.enabled; });
      sector.items.push_back(std::move(moveToLayerItem));
    }

    if (selectedObjectLayers.size() == 1u)
    {
      auto* layerNode = selectedObjectLayers[0];
      auto activeItem = RadialMenuAction{};
      activeItem.label =
        tr("Make Layer %1 Active").arg(QString::fromStdString(layerNode->name()));
      activeItem.enabled = canSetCurrentLayer(map, layerNode);
      activeItem.callback = [self, state, layerNode]() {
        if (!self || !state || !state->nodesValid)
        {
          return;
        }
        auto& curMap = self->m_document.map();
        if (
          PopupMenuState::isValidLayer(curMap, layerNode)
          && canSetCurrentLayer(curMap, layerNode))
        {
          setCurrentLayer(curMap, layerNode);
        }
      };
      sector.items.push_back(std::move(activeItem));
    }
    else
    {
      auto makeLayerActiveItem = RadialMenuAction{};
      makeLayerActiveItem.label = tr("Make Layer Active");
      for (auto* layerNode : selectedObjectLayers)
      {
        auto layerItem = RadialMenuAction{};
        layerItem.label = QString::fromStdString(layerNode->name());
        layerItem.enabled = canSetCurrentLayer(map, layerNode);
        layerItem.callback = [self, state, layerNode]() {
          if (!self || !state || !state->nodesValid)
          {
            return;
          }
          auto& curMap = self->m_document.map();
          if (
            PopupMenuState::isValidLayer(curMap, layerNode)
            && canSetCurrentLayer(curMap, layerNode))
          {
            setCurrentLayer(curMap, layerNode);
          }
        };
        makeLayerActiveItem.submenu.push_back(std::move(layerItem));
      }
      makeLayerActiveItem.enabled = !makeLayerActiveItem.submenu.empty();
      sector.items.push_back(std::move(makeLayerActiveItem));
    }

    {
      auto hideItem = RadialMenuAction{};
      hideItem.label = tr("Hide Layers");
      hideItem.enabled = canHideLayers(selectedObjectLayers);
      hideItem.callback = [self, state, selectedObjectLayers]() {
        if (!self || !state || !state->nodesValid)
        {
          return;
        }
        auto& curMap = self->m_document.map();
        const auto validLayers =
          PopupMenuState::filterValidLayers(curMap, selectedObjectLayers);
        if (!validLayers.empty() && canHideLayers(validLayers))
        {
          hideLayers(curMap, validLayers);
        }
      };
      sector.items.push_back(std::move(hideItem));
    }

    {
      auto isolateItem = RadialMenuAction{};
      isolateItem.label = tr("Isolate Layers");
      isolateItem.enabled = canIsolateLayers(map, selectedObjectLayers);
      isolateItem.callback = [self, state, selectedObjectLayers]() {
        if (!self || !state || !state->nodesValid)
        {
          return;
        }
        auto& curMap = self->m_document.map();
        const auto validLayers =
          PopupMenuState::filterValidLayers(curMap, selectedObjectLayers);
        if (!validLayers.empty() && canIsolateLayers(curMap, validLayers))
        {
          isolateLayers(curMap, validLayers);
        }
      };
      sector.items.push_back(std::move(isolateItem));
    }

    {
      auto selectLayersItem = RadialMenuAction{};
      selectLayersItem.label = tr("Select All in Layers");
      selectLayersItem.enabled = canSelectAllInLayers(map, selectedObjectLayers);
      selectLayersItem.callback = [self, state, selectedObjectLayers]() {
        if (!self || !state || !state->nodesValid)
        {
          return;
        }
        auto& curMap = self->m_document.map();
        const auto validLayers =
          PopupMenuState::filterValidLayers(curMap, selectedObjectLayers);
        if (!validLayers.empty() && canSelectAllInLayers(curMap, validLayers))
        {
          selectAllInLayers(curMap, validLayers);
        }
      };
      sector.items.push_back(std::move(selectLayersItem));
    }

    return sector;
  }

  if (categoryId == QStringLiteral("surface"))
  {
    auto sector = RadialMenuSector{};
    sector.label = tr("Surface");
    sector.icon = loadSVGIcon("FaceInspector.svg");

    const auto& hit = currentPickResult.first(
      type(mdl::BrushNode::BrushHitType | mdl::PatchNode::PatchHitType));
    std::optional<std::string> hitMaterialName;
    if (const auto faceHandle = mdl::hitToFaceHandle(hit))
    {
      hitMaterialName = faceHandle->face().materialName();
    }
    else if (hit.type() == mdl::PatchNode::PatchHitType)
    {
      if (const auto* patchNode = dynamic_cast<const mdl::PatchNode*>(mdl::hitToNode(hit)))
      {
        hitMaterialName = patchNode->patch().materialName();
      }
    }

    if (hitMaterialName)
    {
      const auto materialName = *hitMaterialName;
      auto revealItem = RadialMenuAction{};
      revealItem.label =
        tr("Reveal %1 in Material Browser").arg(QString::fromStdString(materialName));
      revealItem.enabled = mapWindow != nullptr;
      revealItem.callback = [self, win, materialName]() {
        if (self && win)
        {
          const auto* material =
            self->m_document.map().materialManager().material(materialName);
          win->revealMaterial(material);
        }
      };
      sector.items.push_back(std::move(revealItem));

      auto copyItem = RadialMenuAction{};
      copyItem.label = tr("Copy Material Name");
      copyItem.callback = [materialName]() {
        if (auto* clipboard = QApplication::clipboard())
        {
          clipboard->setText(QString::fromStdString(materialName));
        }
      };
      sector.items.push_back(std::move(copyItem));

      sector.items.push_back(RadialMenuAction::separator());
    }

    {
      auto faceInspectorItem = RadialMenuAction{};
      faceInspectorItem.label = tr("Material Palette");
      faceInspectorItem.icon = loadSVGIcon("FaceInspector.svg");
      faceInspectorItem.enabled = mapWindow != nullptr;
      faceInspectorItem.callback = [win]() {
        if (win)
        {
          win->showSidebarPanel(QString::fromLatin1(FaceInspector::PanelId));
        }
      };
      sector.items.push_back(std::move(faceInspectorItem));
    }

    const auto canConvertPatches =
      mdl::hasPatchSupport(map.worldNode().mapFormat())
      && !map.selection().allBrushes().empty();
    const auto canInvertPatches = !map.selection().allPatches().empty();
    const auto canWrapUv =
      (mdl::isParallelUvCoordSystem(map.worldNode().mapFormat())
       && map.selection().hasAnyBrushFaces())
      || !map.selection().allPatches().empty();

    if (canConvertPatches || canInvertPatches || canWrapUv)
    {
      sector.items.push_back(RadialMenuAction::separator());
      if (canConvertPatches)
      {
        addMainMenuAction(
          sector.items, "Menu/Edit/Convert and Merge Brushes to Patches");
      }
      if (canInvertPatches)
      {
        addMainMenuAction(sector.items, "Menu/Edit/Invert Patch Facing");
      }
      if (canWrapUv)
      {
        auto wrapUvItem = RadialMenuAction{};
        wrapUvItem.label = tr("Wrap UV");
        for (const auto* path : {
               "Menu/Edit/Wrap UV/Cylindrical",
               "Menu/Edit/Wrap UV/Spherical",
               "Menu/Edit/Wrap UV/Planar",
               "Menu/Edit/Wrap UV/Box",
             })
        {
          addMainMenuAction(wrapUvItem.submenu, path);
        }
        wrapUvItem.enabled = !wrapUvItem.submenu.empty();
        sector.items.push_back(std::move(wrapUvItem));
      }
    }

    return sector;
  }

  if (categoryId == QStringLiteral("edit"))
  {
    auto sector = RadialMenuSector{};
    sector.label = tr("Edit / Selection");
    sector.icon = loadSVGIcon("DuplicateObjects.svg");

    addMainMenuAction(
      sector.items, "Menu/Edit/Duplicate", tr("Duplicate"), "DuplicateObjects.svg");
    addMainMenuAction(sector.items, "Menu/Edit/Delete", tr("Delete"), "Remove.svg");
    sector.items.push_back(RadialMenuAction::separator());
    addMainMenuAction(sector.items, "Menu/Edit/Cut", tr("Cut"));
    addMainMenuAction(sector.items, "Menu/Edit/Copy", tr("Copy"));
    addMainMenuAction(sector.items, "Menu/Edit/Paste", tr("Paste"));
    sector.items.push_back(RadialMenuAction::separator());
    addMainMenuAction(
      sector.items,
      "Controls/Map view/Flip objects horizontally",
      tr("Flip Horizontally"),
      "FlipHorizontally.svg");
    addMainMenuAction(
      sector.items,
      "Controls/Map view/Flip objects vertically",
      tr("Flip Vertically"),
      "FlipVertically.svg");
    sector.items.push_back(RadialMenuAction::separator());
    addMainMenuAction(
      sector.items, "Menu/View/Hide", tr("Hide Selected"), "Hidden.svg");
    addMainMenuAction(
      sector.items, "Menu/View/Isolate", tr("Isolate Selected"), "Hidden.svg");
    addMainMenuAction(
      sector.items, "Menu/View/Show All", tr("Unhide All"), "Hidden.svg");

    return sector;
  }

  if (categoryId == QStringLiteral("view"))
  {
    auto sector = RadialMenuSector{};
    sector.label = tr("View / Panels");
    sector.icon = loadSVGIcon("ViewPreferences.svg");

    const auto addPanelItem =
      [mapWindow, win, &sector](
        const QString& label, const QString& panelId, const std::filesystem::path& iconPath) {
        auto item = RadialMenuAction{};
        item.label = label;
        item.icon = !iconPath.empty() ? loadSVGIcon(iconPath)
                                      : loadSVGIcon("ViewPreferences.svg");
        item.enabled = mapWindow != nullptr;
        if (mapWindow && mapWindow->sidebarManager())
        {
          if (auto* toggleAction = mapWindow->sidebarManager()->toggleAction(panelId))
          {
            item.checked = toggleAction->isChecked();
          }
        }
        item.callback = [win, panelId]() {
          if (win)
          {
            win->showSidebarPanel(panelId);
          }
        };
        sector.items.push_back(std::move(item));
      };

    if (mapWindow && mapWindow->sidebarManager() && !mapWindow->sidebarManager()->panels().empty())
    {
      for (const auto* panel : mapWindow->sidebarManager()->panels())
      {
        if (panel)
        {
          addPanelItem(panel->title(), panel->panelId(), panel->iconPath());
        }
      }
    }
    else
    {
      addPanelItem(tr("Map Inspector"), QString::fromLatin1(MapInspector::PanelId), "MapInspector.svg");
      addPanelItem(tr("Entity Palette"), QString::fromLatin1(EntityInspector::PanelId), "EntityInspector.svg");
      addPanelItem(tr("Material Palette"), QString::fromLatin1(FaceInspector::PanelId), "FaceInspector.svg");
      addPanelItem(tr("Console"), QString::fromLatin1(Console::PanelId), "Console.svg");
      addPanelItem(tr("Issues"), QString::fromLatin1(IssueBrowser::PanelId), "Issues.svg");
    }

    sector.items.push_back(RadialMenuAction::separator());

    addMainMenuAction(
      sector.items,
      "Menu/View/Camera/Focus on Selection",
      tr("Center Camera on Selection"),
      "ViewPreferences.svg");

    return sector;
  }

  // Fallback for unknown category IDs (should not occur after normalization)
  return buildRadialSectorForCategory(
    QStringLiteral("geometry"), config, state, currentPickResult);
}

std::vector<RadialMenuSector> MapViewBase::buildRadialMenuSectors(
  const RadialMenuConfigData& config,
  const std::shared_ptr<PopupMenuState>& state,
  const mdl::PickResult& currentPickResult)
{
  initPopupMenuState(state, currentPickResult);

  auto sectors = std::vector<RadialMenuSector>{};
  sectors.reserve(config.wedgeCategoryIds.size());
  for (const auto& categoryId : config.wedgeCategoryIds)
  {
    sectors.push_back(
      buildRadialSectorForCategory(categoryId, config, state, currentPickResult));
  }
  return sectors;
}

std::vector<RadialMenuAction> MapViewBase::buildRadialMenuQuickAccess(
  const RadialMenuConfigData& config,
  const std::shared_ptr<PopupMenuState>& state,
  const mdl::PickResult& currentPickResult)
{
  initPopupMenuState(state, currentPickResult);

  auto self = QPointer<MapViewBase>{this};
  auto* mapWindow = dynamic_cast<MapWindow*>(window());
  auto win = QPointer<MapWindow>{mapWindow};
  const auto& map = m_document.map();
  const bool clickedIsGeometry = state->clickedIsGeometry;

  const auto makeMainMenuAction =
    [mapWindow, win](
      const std::filesystem::path& path,
      const QString& label,
      const char* fallbackIconFile) {
      auto item = RadialMenuAction{};
      item.label = label;
      item.icon = fallbackIconFile ? loadSVGIcon(fallbackIconFile) : QIcon{};
      item.enabled = false;
      if (mapWindow)
      {
        if (auto* qAct = mapWindow->findAction(path))
        {
          if (!qAct->icon().isNull())
          {
            item.icon = qAct->icon();
          }
          item.enabled = qAct->isEnabled();
          item.checked = qAct->isCheckable() && qAct->isChecked();
          item.callback = [win, path]() {
            if (win)
            {
              if (auto* a = win->findAction(path); a && a->isEnabled())
              {
                a->trigger();
              }
            }
          };
        }
      }
      return item;
    };

  auto items = std::vector<RadialMenuAction>{};
  items.reserve(config.quickAccessIds.size());

  for (const auto& id : config.quickAccessIds)
  {
    if (id == QStringLiteral("properties"))
    {
      auto item = RadialMenuAction{};
      item.label = tr("Properties");
      item.icon = loadSVGIcon("EntityInspector.svg");
      item.enabled = mapWindow != nullptr;
      item.callback = [self, win, state]() {
        if (!self || !win)
        {
          return;
        }
        PopupMenuState::ensureClickedNodeSelected(self, state);
        win->openEntityProperties();
      };
      items.push_back(std::move(item));
    }
    else if (id == QStringLiteral("create_light"))
    {
      const auto* lightDef =
        findQuickPointEntityDefinition(map.entityDefinitionManager(), true);
      auto item = RadialMenuAction{};
      item.label = tr("Create Light");
      item.icon = loadSVGIcon("LightEditor.svg");
      item.enabled = lightDef != nullptr && map.editorContext().canChangeSelection();
      if (lightDef)
      {
        const auto defName = lightDef->name;
        item.callback = [self, defName]() {
          if (!self || !self->m_document.map().editorContext().canChangeSelection())
          {
            return;
          }
          if (
            const auto* def =
              self->m_document.map().entityDefinitionManager().definition(defName);
            def && mdl::getType(*def) == mdl::EntityDefinitionType::Point
            && def->pointEntityDefinition)
          {
            self->createPointEntity(*def);
          }
        };
      }
      items.push_back(std::move(item));
    }
    else if (id == QStringLiteral("create_sound"))
    {
      const auto* soundDef =
        findQuickPointEntityDefinition(map.entityDefinitionManager(), false);
      auto item = RadialMenuAction{};
      item.label = tr("Create Sound");
      item.icon = loadSVGIcon("Add.svg");
      item.enabled = soundDef != nullptr && map.editorContext().canChangeSelection();
      if (soundDef)
      {
        const auto defName = soundDef->name;
        item.callback = [self, defName]() {
          if (!self || !self->m_document.map().editorContext().canChangeSelection())
          {
            return;
          }
          if (
            const auto* def =
              self->m_document.map().entityDefinitionManager().definition(defName);
            def && mdl::getType(*def) == mdl::EntityDefinitionType::Point
            && def->pointEntityDefinition)
          {
            self->createPointEntity(*def);
          }
        };
      }
      items.push_back(std::move(item));
    }
    else if (id == QStringLiteral("group_objects"))
    {
      items.push_back(makeMainMenuAction(
        "Menu/Edit/Group", tr("Group Objects"), "DuplicateObjects.svg"));
    }
    else if (id == QStringLiteral("ungroup_objects"))
    {
      items.push_back(makeMainMenuAction(
        "Menu/Edit/Ungroup", tr("Ungroup Objects"), "DuplicateObjects.svg"));
    }
    else if (id == QStringLiteral("save_prefab"))
    {
      items.push_back(makeMainMenuAction(
        "Menu/Edit/Save Selection as Prefab...",
        tr("Save Selection as Prefab..."),
        "Prefabs.svg"));
    }
    else if (id == QStringLiteral("duplicate"))
    {
      items.push_back(makeMainMenuAction(
        "Menu/Edit/Duplicate", tr("Duplicate"), "DuplicateObjects.svg"));
    }
    else if (id == QStringLiteral("delete"))
    {
      items.push_back(makeMainMenuAction("Menu/Edit/Delete", tr("Delete"), "Remove.svg"));
    }
    else if (id == QStringLiteral("make_structural"))
    {
      auto item = RadialMenuAction{};
      item.label = tr("Make Structural");
      item.icon = loadSVGIcon("BrushTool.svg");
      item.enabled = canMakeSelectionStructural();
      item.callback = [self]() {
        if (self && self->canMakeSelectionStructural())
        {
          self->makeSelectionStructural();
        }
      };
      items.push_back(std::move(item));
    }
    else if (id == QStringLiteral("snap_vertices_to_grid"))
    {
      auto item = RadialMenuAction{};
      item.label = tr("Snap Vertices to Grid");
      item.icon = loadSVGIcon("VertexTool.svg");
      item.enabled =
        mapWindow != nullptr && (mapWindow->canSnapVertices() || clickedIsGeometry);
      item.callback = [self, win, state]() {
        if (!self || !win)
        {
          return;
        }
        PopupMenuState::ensureClickedNodeSelected(self, state);
        win->snapVerticesToGrid();
      };
      items.push_back(std::move(item));
    }
    else if (id == QStringLiteral("safe_snap_vertices_to_grid"))
    {
      auto item = RadialMenuAction{};
      item.label = tr("Safe Snap Vertices to Grid");
      item.icon = loadSVGIcon("VertexTool.svg");
      item.enabled =
        mapWindow != nullptr && (mapWindow->canSnapVertices() || clickedIsGeometry);
      item.callback = [self, win, state]() {
        if (!self || !win)
        {
          return;
        }
        PopupMenuState::ensureClickedNodeSelected(self, state);
        win->safeSnapVerticesToGrid();
      };
      items.push_back(std::move(item));
    }
    else if (id == QStringLiteral("texture_lock"))
    {
      items.push_back(makeMainMenuAction(
        "Menu/Edit/Texture Lock", tr("Texture Lock"), "AlignmentLock.svg"));
    }
    else if (id == QStringLiteral("uv_lock"))
    {
      items.push_back(
        makeMainMenuAction("Menu/Edit/UV Lock", tr("UV Lock"), "UVLock.svg"));
    }
    else if (id == QStringLiteral("face_inspector"))
    {
      auto item = RadialMenuAction{};
      item.label = tr("Material Palette");
      item.icon = loadSVGIcon("FaceInspector.svg");
      item.enabled = mapWindow != nullptr;
      item.callback = [win]() {
        if (win)
        {
          win->showSidebarPanel(QString::fromLatin1(FaceInspector::PanelId));
        }
      };
      items.push_back(std::move(item));
    }
    else if (id == QStringLiteral("sculpt_tool"))
    {
      auto item = RadialMenuAction{};
      item.label = tr("Sculpt Tool");
      item.icon = loadSVGIcon("SculptPaintTool.svg");
      item.enabled = m_toolBox.canToggleSculptPaintTool() || clickedIsGeometry;
      item.checked = m_toolBox.sculptPaintToolActive();
      item.callback = [self, state]() {
        PopupMenuState::activateToolWithAutoSelect(
          self,
          state,
          [](MapViewBase& v) { return v.m_toolBox.canToggleSculptPaintTool(); },
          [](MapViewBase& v) { return v.m_toolBox.sculptPaintToolActive(); },
          [](MapViewBase& v) { v.m_toolBox.toggleSculptPaintTool(); });
      };
      items.push_back(std::move(item));
    }
    else if (id == QStringLiteral("clip_tool"))
    {
      auto item = RadialMenuAction{};
      item.label = tr("Clip / Inset Tool");
      item.icon = loadSVGIcon("ClipTool.svg");
      item.enabled = m_toolBox.canToggleClipTool() || clickedIsGeometry;
      item.checked = m_toolBox.clipToolActive();
      item.callback = [self, state]() {
        PopupMenuState::activateToolWithAutoSelect(
          self,
          state,
          [](MapViewBase& v) { return v.m_toolBox.canToggleClipTool(); },
          [](MapViewBase& v) { return v.m_toolBox.clipToolActive(); },
          [](MapViewBase& v) { v.m_toolBox.toggleClipTool(); });
      };
      items.push_back(std::move(item));
    }
    else if (id == QStringLiteral("brush_tool"))
    {
      auto item = RadialMenuAction{};
      item.label = tr("Brush Tool");
      item.icon = loadSVGIcon("BrushTool.svg");
      item.enabled = m_toolBox.canToggleAssembleBrushTool();
      item.checked = m_toolBox.assembleBrushToolActive();
      item.callback = [self]() {
        if (self)
        {
          self->m_toolBox.activateAssembleBrushTool();
        }
      };
      items.push_back(std::move(item));
    }
    else if (id == QStringLiteral("curve_shape"))
    {
      auto item = RadialMenuAction{};
      item.label = tr("Curve Shape");
      item.icon = loadSVGIcon("CurveShapeTool.svg");
      item.enabled = m_toolBox.canToggleCurveShapeTool();
      item.checked = m_toolBox.curveShapeToolActive();
      item.callback = [self, state]() {
        PopupMenuState::activateToolWithAutoSelect(
          self,
          state,
          [](MapViewBase& v) { return v.m_toolBox.canToggleCurveShapeTool(); },
          [](MapViewBase& v) { return v.m_toolBox.curveShapeToolActive(); },
          [](MapViewBase& v) { v.m_toolBox.toggleCurveShapeTool(); },
          false);
      };
      items.push_back(std::move(item));
    }
    else if (id == QStringLiteral("flip_h"))
    {
      items.push_back(makeMainMenuAction(
        "Controls/Map view/Flip objects horizontally",
        tr("Flip Horizontally"),
        "FlipHorizontally.svg"));
    }
    else if (id == QStringLiteral("flip_v"))
    {
      items.push_back(makeMainMenuAction(
        "Controls/Map view/Flip objects vertically",
        tr("Flip Vertically"),
        "FlipVertically.svg"));
    }
    else if (id == QStringLiteral("hide_selected"))
    {
      items.push_back(
        makeMainMenuAction("Menu/View/Hide", tr("Hide Selected"), "Hidden.svg"));
    }
    else if (id == QStringLiteral("isolate_selected"))
    {
      items.push_back(
        makeMainMenuAction("Menu/View/Isolate", tr("Isolate Selected"), "Hidden.svg"));
    }
    else if (id == QStringLiteral("unhide_all"))
    {
      items.push_back(
        makeMainMenuAction("Menu/View/Show All", tr("Unhide All"), "Hidden.svg"));
    }
    else if (id == QStringLiteral("center_camera"))
    {
      items.push_back(makeMainMenuAction(
        "Menu/View/Camera/Focus on Selection",
        tr("Center Camera on Selection"),
        "ViewPreferences.svg"));
    }
    else if (const auto* desc = findToolDescriptor(id.toStdString()))
    {
      auto item = RadialMenuAction{};
      item.label = QString::fromStdString(desc->label);
      item.icon = !desc->iconFile.empty() ? loadSVGIcon(desc->iconFile) : QIcon{};
      const bool autoSelect = desc->activationKind != ToolActivationKind::Creation;
      item.enabled = (desc->canActivate && desc->canActivate(m_toolBox))
                     || (autoSelect && clickedIsGeometry);
      item.checked = desc->isActive && desc->isActive(m_toolBox);
      item.callback = [self, state, desc, autoSelect]() {
        if (!self || !desc)
        {
          return;
        }
        PopupMenuState::activateToolWithAutoSelect(
          self,
          state,
          [desc](MapViewBase& v) {
            return desc->canActivate && desc->canActivate(v.m_toolBox);
          },
          [desc](MapViewBase& v) {
            return desc->isActive && desc->isActive(v.m_toolBox);
          },
          [desc](MapViewBase& v) {
            if (desc->arm)
            {
              desc->arm(v.m_toolBox);
            }
          },
          autoSelect);
      };
      items.push_back(std::move(item));
    }
  }

  return items;
}

void MapViewBase::showPopupMenuLater()
{
  m_popupMenuPending = false;
  if (m_popupMenuOpen)
  {
    return;
  }

  auto self = QPointer<MapViewBase>{this};
  struct PopupOpenGuard
  {
    QPointer<MapViewBase> view;
    explicit PopupOpenGuard(MapViewBase* v)
      : view{v}
    {
      if (view)
      {
        view->m_popupMenuOpen = true;
      }
    }
    ~PopupOpenGuard()
    {
      if (view)
      {
        view->m_popupMenuOpen = false;
      }
    }
  };
  const auto openGuard = PopupOpenGuard{this};

  beforePopupMenu();

  auto state = std::make_shared<PopupMenuState>();
  const auto& currentPick = pickResult();
  const auto config = parseRadialMenuConfig(pref(Preferences::RadialMenuConfig));
  auto sectors = buildRadialMenuSectors(config, state, currentPick);
  auto quickAccess = buildRadialMenuQuickAccess(config, state, currentPick);

  auto radialMenu =
    RadialMenuWidget{std::move(sectors), std::move(quickAccess), nullptr};
  if (auto* app = QCoreApplication::instance())
  {
    connect(
      app, &QCoreApplication::aboutToQuit, &radialMenu, &RadialMenuWidget::dismiss);
  }
  connect(this, &QObject::destroyed, &radialMenu, &RadialMenuWidget::dismiss);

  radialMenu.exec(QCursor::pos());
  state->validityConn.disconnect();

  if (!self)
  {
    return;
  }

  // Generate a synthetic mouse move event to update the mouse position after the popup
  // menu closes.
  if (auto* topWin = window())
  {
    const auto screenPos = QCursor::pos();
    const auto windowPos = topWin->mapFromGlobal(screenPos);
    const auto localPos = mapFromGlobal(screenPos);
    auto mouseEvent = QMouseEvent(
      QEvent::MouseMove,
      localPos,
      windowPos,
      screenPos,
      Qt::NoButton,
      Qt::NoButton,
      Qt::NoModifier,
      Qt::MouseEventSynthesizedByApplication);
    mouseMoveEvent(&mouseEvent);
  }
}

void MapViewBase::beforePopupMenu() {}

QMenu* MapViewBase::makeEntityGroupsMenu(const mdl::EntityDefinitionType type)
{
  auto* menu = new QMenu{};

  switch (type)
  {
  case mdl::EntityDefinitionType::Point:
    menu->setTitle(tr("Create Point Entity"));
    break;
  case mdl::EntityDefinitionType::Brush:
    menu->setTitle(tr("Designate Brush Entity"));
    break;
  }

  const auto enableMakeBrushEntity = canCreateBrushEntity();

  const auto& map = m_document.map();
  for (const auto& group : map.entityDefinitionManager().groups())
  {
    auto creatableDefinitions =
      filterAndSort(group.definitions, type, mdl::EntityDefinitionSortOrder::Name)
      | std::views::filter([](const auto* d) {
          return !kdl::cs::str_is_equal(
            d->name, mdl::EntityPropertyValues::WorldspawnClassname);
        });

    if (!std::ranges::empty(creatableDefinitions))
    {
      const auto groupName = QString::fromStdString(displayName(group));
      auto* groupMenu = new QMenu{groupName};

      for (const auto* definition : creatableDefinitions)
      {
        const auto label =
          QString::fromStdString(std::string{mdl::getShortName(*definition)});
        QAction* action = nullptr;

        switch (type)
        {
        case mdl::EntityDefinitionType::Point:
          action = groupMenu->addAction(
            label, this, qOverload<>(&MapViewBase::createPointEntity));
          break;
        case mdl::EntityDefinitionType::Brush:
          action = groupMenu->addAction(
            label, this, qOverload<>(&MapViewBase::createBrushEntity));
          action->setEnabled(enableMakeBrushEntity);
          break;
        }

        action->setData(QVariant::fromValue(QString::fromStdString(definition->name)));
      }

      menu->addMenu(groupMenu);
    }
  }

  return menu;
}

} // namespace tb::ui
