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

#include "ui/MapViewToolBox.h"

#include <QApplication>
#include <QCoreApplication>
#include <QStackedLayout>
#include <QTimer>
#include <QWidget>

#include "mdl/EditorContext.h"
#include "mdl/Map.h"
#include "mdl/Selection.h"
#include "ui/AssembleBrushTool.h"
#include "ui/AssemblePatchTool.h"
#include "ui/BendTool.h"
#include "ui/BevelTool.h"
#include "ui/BooleanTool.h"
#include "ui/ClipTool.h"
#include "ui/ControlPointTool.h"
#include "ui/ControlPointToolPage.h"
#include "ui/CreateEntityTool.h"
#include "ui/CreatePrefabTool.h"
#include "ui/CurveShapeTool.h"
#include "ui/DrawShapeTool.h"
#include "ui/DrawShapeToolPage.h"
#include "ui/EdgeTool.h"
#include "ui/ExtrudeTool.h"
#include "ui/FaceTool.h"
#include "ui/LightVolumeTool.h"
#include "ui/MapDocument.h"
#include "ui/MarqueeSelectTool.h"
#include "ui/MoveObjectsTool.h"
#include "ui/RotateTool.h"
#include "ui/RotateToolPage.h"
#include "ui/ScaleTool.h"
#include "ui/ScaleToolPage.h"
#include "ui/SculptPaintTool.h"
#include "ui/SelectToolPage.h"
#include "ui/ShearTool.h"
#include "ui/SweepTool.h"
#include "ui/TwistTool.h"
#include "ui/VertexTool.h"

#include "kd/contracts.h"
#include "kd/invoke.h"

#include <algorithm>
#include <functional>
#include <optional>

namespace tb::ui
{

class ModalExtrudeTool : public Tool
{
private:
  ExtrudeTool& m_extrudeTool;

public:
  explicit ModalExtrudeTool(ExtrudeTool& extrudeTool)
    : Tool{false}
    , m_extrudeTool{extrudeTool}
  {
  }

  bool doActivate() override
  {
    m_extrudeTool.setModalDisconnectedMode(true);
    return true;
  }

  bool doDeactivate() override
  {
    m_extrudeTool.setModalDisconnectedMode(false);
    return true;
  }
};

class ModalAasEdgePickTool : public Tool
{
private:
  MapDocument& m_document;
  bool& m_syncing;

public:
  ModalAasEdgePickTool(MapDocument& document, bool& syncing)
    : Tool{false}
    , m_document{document}
    , m_syncing{syncing}
  {
  }

  ToolInteractionPolicy interactionPolicy() const override
  {
    return ToolInteractionPolicy{
      EmptySpaceClickPolicy::ToolHandled,
      EmptySpaceDragPolicy::ToolHandled,
      true,
      false};
  }

  bool doActivate() override
  {
    if (!m_syncing && !m_document.aasEdgePickMode())
    {
      m_syncing = true;
      const auto resetSync = kdl::invoke_later{[&]() { m_syncing = false; }};
      m_document.setAasEdgePickMode(true);
    }
    return m_document.aasEdgePickMode();
  }

  bool doDeactivate() override
  {
    if (!m_syncing && m_document.aasEdgePickMode())
    {
      m_syncing = true;
      const auto resetSync = kdl::invoke_later{[&]() { m_syncing = false; }};
      m_document.setAasEdgePickMode(false);
    }
    return true;
  }
};

class ModalAasAreaPickTool : public Tool
{
private:
  MapDocument& m_document;
  bool& m_syncing;

public:
  ModalAasAreaPickTool(MapDocument& document, bool& syncing)
    : Tool{false}
    , m_document{document}
    , m_syncing{syncing}
  {
  }

  ToolInteractionPolicy interactionPolicy() const override
  {
    return ToolInteractionPolicy{
      EmptySpaceClickPolicy::ToolHandled,
      EmptySpaceDragPolicy::ToolHandled,
      true,
      false};
  }

  bool doActivate() override
  {
    if (!m_syncing && !m_document.aasAreaPickMode())
    {
      m_syncing = true;
      const auto resetSync = kdl::invoke_later{[&]() { m_syncing = false; }};
      m_document.setAasAreaPickMode(true);
    }
    return m_document.aasAreaPickMode();
  }

  bool doDeactivate() override
  {
    if (!m_syncing && m_document.aasAreaPickMode())
    {
      m_syncing = true;
      const auto resetSync = kdl::invoke_later{[&]() { m_syncing = false; }};
      m_document.setAasAreaPickMode(false);
    }
    return true;
  }
};

MapViewToolBox::MapViewToolBox(MapDocument& document, QStackedLayout* bookCtrl)
  : m_document{document}
{
  createTools(bookCtrl);
  connectObservers();
}

MapViewToolBox::~MapViewToolBox() = default;

const ClipTool& MapViewToolBox::clipTool() const
{
  return *m_clipTool;
}

ClipTool& MapViewToolBox::clipTool()
{
  return KDL_CONST_OVERLOAD(clipTool());
}

const AssembleBrushTool& MapViewToolBox::assembleBrushTool() const
{
  return *m_assembleBrushTool;
}

AssembleBrushTool& MapViewToolBox::assembleBrushTool()
{
  return KDL_CONST_OVERLOAD(assembleBrushTool());
}

const AssemblePatchTool& MapViewToolBox::assemblePatchTool() const
{
  return *m_assemblePatchTool;
}

AssemblePatchTool& MapViewToolBox::assemblePatchTool()
{
  return KDL_CONST_OVERLOAD(assemblePatchTool());
}

const CurveShapeTool& MapViewToolBox::curveShapeTool() const
{
  return *m_curveShapeTool;
}

CurveShapeTool& MapViewToolBox::curveShapeTool()
{
  return KDL_CONST_OVERLOAD(curveShapeTool());
}

const CreateEntityTool& MapViewToolBox::createEntityTool() const
{
  return *m_createEntityTool;
}

CreateEntityTool& MapViewToolBox::createEntityTool()
{
  return KDL_CONST_OVERLOAD(createEntityTool());
}

const CreatePrefabTool& MapViewToolBox::createPrefabTool() const
{
  return *m_createPrefabTool;
}

CreatePrefabTool& MapViewToolBox::createPrefabTool()
{
  return KDL_CONST_OVERLOAD(createPrefabTool());
}

const DrawShapeTool& MapViewToolBox::drawShapeTool() const
{
  return *m_drawShapeTool;
}

DrawShapeTool& MapViewToolBox::drawShapeTool()
{
  return KDL_CONST_OVERLOAD(drawShapeTool());
}

const MoveObjectsTool& MapViewToolBox::moveObjectsTool() const
{
  return *m_moveObjectsTool;
}

MoveObjectsTool& MapViewToolBox::moveObjectsTool()
{
  return KDL_CONST_OVERLOAD(moveObjectsTool());
}

const ExtrudeTool& MapViewToolBox::extrudeTool() const
{
  return *m_extrudeTool;
}

ExtrudeTool& MapViewToolBox::extrudeTool()
{
  return KDL_CONST_OVERLOAD(extrudeTool());
}

const RotateTool& MapViewToolBox::rotateTool() const
{
  return *m_rotateTool;
}

RotateTool& MapViewToolBox::rotateTool()
{
  return KDL_CONST_OVERLOAD(rotateTool());
}

const SweepTool& MapViewToolBox::sweepTool() const
{
  return *m_sweepTool;
}

SweepTool& MapViewToolBox::sweepTool()
{
  return KDL_CONST_OVERLOAD(sweepTool());
}

const ScaleTool& MapViewToolBox::scaleTool() const
{
  return *m_scaleTool;
}

ScaleTool& MapViewToolBox::scaleTool()
{
  return KDL_CONST_OVERLOAD(scaleTool());
}

const ShearTool& MapViewToolBox::shearTool() const
{
  return *m_shearTool;
}

ShearTool& MapViewToolBox::shearTool()
{
  return KDL_CONST_OVERLOAD(shearTool());
}

const BevelTool& MapViewToolBox::bevelTool() const
{
  return *m_bevelTool;
}

BevelTool& MapViewToolBox::bevelTool()
{
  return KDL_CONST_OVERLOAD(bevelTool());
}

const TwistTool& MapViewToolBox::twistTool() const
{
  return *m_twistTool;
}

TwistTool& MapViewToolBox::twistTool()
{
  return KDL_CONST_OVERLOAD(twistTool());
}

const BendTool& MapViewToolBox::bendTool() const
{
  return *m_bendTool;
}

BendTool& MapViewToolBox::bendTool()
{
  return KDL_CONST_OVERLOAD(bendTool());
}

const BooleanTool& MapViewToolBox::booleanSubtractTool() const
{
  return *m_booleanSubtractTool;
}

BooleanTool& MapViewToolBox::booleanSubtractTool()
{
  return KDL_CONST_OVERLOAD(booleanSubtractTool());
}

const BooleanTool& MapViewToolBox::booleanUnionTool() const
{
  return *m_booleanUnionTool;
}

BooleanTool& MapViewToolBox::booleanUnionTool()
{
  return KDL_CONST_OVERLOAD(booleanUnionTool());
}

const BooleanTool& MapViewToolBox::booleanIntersectTool() const
{
  return *m_booleanIntersectTool;
}

BooleanTool& MapViewToolBox::booleanIntersectTool()
{
  return KDL_CONST_OVERLOAD(booleanIntersectTool());
}

const ModalExtrudeTool& MapViewToolBox::modalExtrudeTool() const
{
  return *m_modalExtrudeTool;
}

ModalExtrudeTool& MapViewToolBox::modalExtrudeTool()
{
  return KDL_CONST_OVERLOAD(modalExtrudeTool());
}

const VertexTool& MapViewToolBox::vertexTool() const
{
  return *m_vertexTool;
}

VertexTool& MapViewToolBox::vertexTool()
{
  return KDL_CONST_OVERLOAD(vertexTool());
}

const EdgeTool& MapViewToolBox::edgeTool() const
{
  return *m_edgeTool;
}

EdgeTool& MapViewToolBox::edgeTool()
{
  return KDL_CONST_OVERLOAD(edgeTool());
}

const FaceTool& MapViewToolBox::faceTool() const
{
  return *m_faceTool;
}

FaceTool& MapViewToolBox::faceTool()
{
  return KDL_CONST_OVERLOAD(faceTool());
}

const SculptPaintTool& MapViewToolBox::sculptPaintTool() const
{
  return *m_sculptPaintTool;
}

SculptPaintTool& MapViewToolBox::sculptPaintTool()
{
  return KDL_CONST_OVERLOAD(sculptPaintTool());
}

const ControlPointTool& MapViewToolBox::controlPointTool() const
{
  return *m_controlPointTool;
}

ControlPointTool& MapViewToolBox::controlPointTool()
{
  return KDL_CONST_OVERLOAD(controlPointTool());
}

const LightVolumeTool& MapViewToolBox::lightVolumeTool() const
{
  return *m_lightVolumeTool;
}

LightVolumeTool& MapViewToolBox::lightVolumeTool()
{
  return KDL_CONST_OVERLOAD(lightVolumeTool());
}

const MarqueeSelectTool& MapViewToolBox::marqueeSelectTool() const
{
  return *m_marqueeSelectTool;
}

MarqueeSelectTool& MapViewToolBox::marqueeSelectTool()
{
  return KDL_CONST_OVERLOAD(marqueeSelectTool());
}

bool MapViewToolBox::marqueeSelectToolActive() const
{
  return m_marqueeSelectTool && m_marqueeSelectTool->active();
}

DefaultToolMode MapViewToolBox::defaultToolMode() const
{
  return m_defaultToolMode;
}

void MapViewToolBox::setDefaultToolMode(const DefaultToolMode mode)
{
  if (m_defaultToolMode != mode)
  {
    m_defaultToolMode = mode;
    updateDefaultTools();
    updateToolPage();
    defaultToolModeDidChangeNotifier(m_defaultToolMode);
  }
}

void MapViewToolBox::toggleDefaultToolMode()
{
  setDefaultToolMode(
    m_defaultToolMode == DefaultToolMode::Select ? DefaultToolMode::DrawShape
                                                 : DefaultToolMode::Select);
}

bool MapViewToolBox::canToggleAssembleBrushTool() const
{
  return !dragging();
}

void MapViewToolBox::toggleAssembleBrushTool()
{
  if (canToggleAssembleBrushTool())
  {
    if (curveShapeToolActive())
    {
      toggleTool(curveShapeTool());
      return;
    }
    toggleTool(assembleBrushTool());
  }
}

void MapViewToolBox::activateAssembleBrushTool()
{
  if (canToggleAssembleBrushTool())
  {
    activateTool(assembleBrushTool());
  }
}

bool MapViewToolBox::assembleBrushToolActive() const
{
  return m_assembleBrushTool->active();
}

void MapViewToolBox::performAssembleBrush()
{
  contract_pre(assembleBrushToolActive());

  if (m_assembleBrushTool->hasPendingShapeVolume())
  {
    m_assembleBrushTool->commitPendingShapeVolume();
    return;
  }

  m_assembleBrushTool->createBrushes(m_assembleBrushTool->groupNameForCreatedBrushes());
}

bool MapViewToolBox::canToggleAssemblePatchTool() const
{
  return !dragging();
}

void MapViewToolBox::toggleAssemblePatchTool()
{
  if (canToggleAssemblePatchTool())
  {
    toggleTool(assemblePatchTool());
  }
}

bool MapViewToolBox::assemblePatchToolActive() const
{
  return m_assemblePatchTool->active();
}

void MapViewToolBox::performAssemblePatch()
{
  contract_pre(assemblePatchToolActive());

  if (m_assemblePatchTool->hasPendingShapeVolume())
  {
    m_assemblePatchTool->commitPendingShapeVolume();
    return;
  }

  m_assemblePatchTool->createFlatPatchesFromPolyhedron();
}

bool MapViewToolBox::canToggleCurveShapeTool() const
{
  return !dragging();
}

void MapViewToolBox::toggleCurveShapeTool()
{
  if (canToggleCurveShapeTool())
  {
    toggleTool(curveShapeTool());
  }
}

bool MapViewToolBox::curveShapeToolActive() const
{
  return m_curveShapeTool->active();
}

void MapViewToolBox::performCurveShape()
{
  contract_pre(curveShapeToolActive());

  m_curveShapeTool->commitBrushes();
}

void MapViewToolBox::performDrawShape()
{
  if (m_drawShapeTool->hasPendingShapeVolume())
  {
    m_drawShapeTool->commitPendingShapeVolume();
  }
}

bool MapViewToolBox::canToggleClipTool() const
{
  return !dragging();
}

void MapViewToolBox::toggleClipTool()
{
  if (canToggleClipTool())
  {
    toggleTool(clipTool());
  }
}

bool MapViewToolBox::clipToolActive() const
{
  return m_clipTool->active();
}

void MapViewToolBox::toggleClipSide()
{
  contract_pre(clipToolActive());

  m_clipTool->toggleSide();
}

void MapViewToolBox::performClip()
{
  contract_pre(clipToolActive());

  m_clipTool->performClip();
}

void MapViewToolBox::removeLastClipPoint()
{
  contract_pre(clipToolActive());

  m_clipTool->removeLastPoint();
}

void MapViewToolBox::moveClipVolume(const vm::vec3d& delta)
{
  contract_pre(clipToolActive());

  const auto prevBrushes = m_clipTool->volumeBrushes();
  const auto prevDecomp = m_clipTool->volumeBaseDecomposition();
  const double prevMin = m_clipTool->volumeDepthMin();
  const double prevMax = m_clipTool->volumeDepthMax();
  if (m_clipTool->moveVolume(delta) && !prevBrushes.empty())
  {
    m_clipTool->recordVolumeStateEdit(
      prevBrushes, prevDecomp, prevMin, prevMax, "Move Clip Volume");
  }
}

bool MapViewToolBox::canToggleRotateTool() const
{
  return !dragging();
}

void MapViewToolBox::toggleRotateTool()
{
  if (canToggleRotateTool())
  {
    toggleTool(rotateTool());
  }
}

bool MapViewToolBox::rotateToolActive() const
{
  return m_rotateTool->active();
}

double MapViewToolBox::rotateToolAngle() const
{
  contract_pre(rotateToolActive());

  return m_rotateTool->angle();
}

vm::vec3d MapViewToolBox::rotateToolCenter() const
{
  contract_pre(rotateToolActive());

  return m_rotateTool->rotationCenter();
}

void MapViewToolBox::moveRotationCenter(const vm::vec3d& delta)
{
  contract_pre(rotateToolActive());

  const vm::vec3d center = m_rotateTool->rotationCenter();
  m_rotateTool->setRotationCenter(center + delta);
}

bool MapViewToolBox::canToggleSweepTool() const
{
  return !dragging();
}

void MapViewToolBox::toggleSweepTool()
{
  if (canToggleSweepTool())
  {
    toggleTool(sweepTool());
  }
}

bool MapViewToolBox::sweepToolActive() const
{
  return m_sweepTool->active();
}

bool MapViewToolBox::canToggleScaleTool() const
{
  return !dragging();
}

void MapViewToolBox::toggleScaleTool()
{
  if (canToggleScaleTool())
  {
    toggleTool(scaleTool());
  }
}

bool MapViewToolBox::scaleToolActive() const
{
  return m_scaleTool->active();
}

bool MapViewToolBox::canToggleShearTool() const
{
  return !dragging();
}

void MapViewToolBox::toggleShearTool()
{
  if (canToggleShearTool())
  {
    toggleTool(shearTool());
  }
}

bool MapViewToolBox::shearToolActive() const
{
  return m_shearTool->active();
}

bool MapViewToolBox::canToggleBevelTool() const
{
  return !dragging();
}

void MapViewToolBox::toggleBevelTool()
{
  if (canToggleBevelTool())
  {
    toggleTool(bevelTool());
  }
}

bool MapViewToolBox::bevelToolActive() const
{
  return m_bevelTool->active();
}

bool MapViewToolBox::canToggleTwistTool() const
{
  return !dragging();
}

void MapViewToolBox::toggleTwistTool()
{
  if (canToggleTwistTool())
  {
    toggleTool(twistTool());
  }
}

bool MapViewToolBox::twistToolActive() const
{
  return m_twistTool->active();
}

void MapViewToolBox::performTwist()
{
  contract_pre(twistToolActive());

  m_twistTool->commitTwist();
}

bool MapViewToolBox::canToggleBendTool() const
{
  return !dragging();
}

void MapViewToolBox::toggleBendTool()
{
  if (canToggleBendTool())
  {
    toggleTool(bendTool());
  }
}

bool MapViewToolBox::bendToolActive() const
{
  return m_bendTool->active();
}

void MapViewToolBox::moveBendHandle(const vm::vec3d& delta)
{
  contract_pre(bendToolActive());

  m_bendTool->moveSelectedHandle(delta);
}

bool MapViewToolBox::canToggleBooleanSubtractTool() const
{
  return !dragging();
}

void MapViewToolBox::toggleBooleanSubtractTool()
{
  if (canToggleBooleanSubtractTool())
  {
    toggleTool(booleanSubtractTool());
  }
}

bool MapViewToolBox::booleanSubtractToolActive() const
{
  return m_booleanSubtractTool && m_booleanSubtractTool->active();
}

bool MapViewToolBox::canToggleBooleanUnionTool() const
{
  return !dragging();
}

void MapViewToolBox::toggleBooleanUnionTool()
{
  if (canToggleBooleanUnionTool())
  {
    toggleTool(booleanUnionTool());
  }
}

bool MapViewToolBox::booleanUnionToolActive() const
{
  return m_booleanUnionTool && m_booleanUnionTool->active();
}

bool MapViewToolBox::canToggleBooleanIntersectTool() const
{
  return !dragging();
}

void MapViewToolBox::toggleBooleanIntersectTool()
{
  if (canToggleBooleanIntersectTool())
  {
    toggleTool(booleanIntersectTool());
  }
}

bool MapViewToolBox::booleanIntersectToolActive() const
{
  return m_booleanIntersectTool && m_booleanIntersectTool->active();
}

BooleanTool* MapViewToolBox::activeBooleanTool()
{
  if (booleanSubtractToolActive())
  {
    return m_booleanSubtractTool.get();
  }
  if (booleanUnionToolActive())
  {
    return m_booleanUnionTool.get();
  }
  if (booleanIntersectToolActive())
  {
    return m_booleanIntersectTool.get();
  }
  return nullptr;
}

const BooleanTool* MapViewToolBox::activeBooleanTool() const
{
  if (booleanSubtractToolActive())
  {
    return m_booleanSubtractTool.get();
  }
  if (booleanUnionToolActive())
  {
    return m_booleanUnionTool.get();
  }
  if (booleanIntersectToolActive())
  {
    return m_booleanIntersectTool.get();
  }
  return nullptr;
}

bool MapViewToolBox::anyBooleanToolActive() const
{
  return booleanSubtractToolActive() || booleanUnionToolActive()
         || booleanIntersectToolActive();
}

void MapViewToolBox::performBoolean()
{
  if (auto* tool = activeBooleanTool())
  {
    tool->applyToSelectionOrOverlapping();
  }
}

bool MapViewToolBox::canUndoTool() const
{
  if (assembleBrushToolActive())
  {
    return m_assembleBrushTool->canUndo();
  }
  if (assemblePatchToolActive())
  {
    return m_assemblePatchTool->canUndo();
  }
  if (curveShapeToolActive())
  {
    return m_curveShapeTool->canUndo();
  }
  if (clipToolActive())
  {
    return m_clipTool->canUndo();
  }
  return false;
}

bool MapViewToolBox::canRedoTool() const
{
  if (assembleBrushToolActive())
  {
    return m_assembleBrushTool->canRedo();
  }
  if (assemblePatchToolActive())
  {
    return m_assemblePatchTool->canRedo();
  }
  if (curveShapeToolActive())
  {
    return m_curveShapeTool->canRedo();
  }
  if (clipToolActive())
  {
    return m_clipTool->canRedo();
  }
  return false;
}

const std::string* MapViewToolBox::toolUndoCommandName() const
{
  if (assembleBrushToolActive())
  {
    return m_assembleBrushTool->undoName();
  }
  if (assemblePatchToolActive())
  {
    return m_assemblePatchTool->undoName();
  }
  if (curveShapeToolActive())
  {
    return m_curveShapeTool->undoName();
  }
  if (clipToolActive())
  {
    return m_clipTool->undoName();
  }
  return nullptr;
}

const std::string* MapViewToolBox::toolRedoCommandName() const
{
  if (assembleBrushToolActive())
  {
    return m_assembleBrushTool->redoName();
  }
  if (assemblePatchToolActive())
  {
    return m_assemblePatchTool->redoName();
  }
  if (curveShapeToolActive())
  {
    return m_curveShapeTool->redoName();
  }
  if (clipToolActive())
  {
    return m_clipTool->redoName();
  }
  return nullptr;
}

bool MapViewToolBox::undoTool()
{
  if (assembleBrushToolActive())
  {
    return m_assembleBrushTool->undo();
  }
  if (assemblePatchToolActive())
  {
    return m_assemblePatchTool->undo();
  }
  if (curveShapeToolActive())
  {
    return m_curveShapeTool->undo();
  }
  if (clipToolActive())
  {
    return m_clipTool->undo();
  }
  return false;
}

bool MapViewToolBox::redoTool()
{
  if (assembleBrushToolActive())
  {
    return m_assembleBrushTool->redo();
  }
  if (assemblePatchToolActive())
  {
    return m_assemblePatchTool->redo();
  }
  if (curveShapeToolActive())
  {
    return m_curveShapeTool->redo();
  }
  if (clipToolActive())
  {
    return m_clipTool->redo();
  }
  return false;
}

void MapViewToolBox::clearToolRedoHistory()
{
  if (assembleBrushToolActive())
  {
    m_assembleBrushTool->clearRedoHistory();
  }
  else if (assemblePatchToolActive())
  {
    m_assemblePatchTool->clearRedoHistory();
  }
  else if (curveShapeToolActive())
  {
    m_curveShapeTool->clearRedoHistory();
  }
  else if (clipToolActive())
  {
    m_clipTool->clearRedoHistory();
  }
}

bool MapViewToolBox::canToggleModalExtrudeTool() const
{
  return !dragging();
}

void MapViewToolBox::toggleModalExtrudeTool()
{
  if (canToggleModalExtrudeTool())
  {
    toggleTool(modalExtrudeTool());
  }
}

bool MapViewToolBox::modalExtrudeToolActive() const
{
  return m_modalExtrudeTool->active();
}

bool MapViewToolBox::anyGeometryToolActive() const
{
  return shearToolActive() || sweepToolActive() || bevelToolActive()
         || twistToolActive() || bendToolActive() || clipToolActive()
         || anyBooleanToolActive();
}

void MapViewToolBox::deactivateGeometryTools()
{
  if (shearToolActive())
  {
    toggleTool(shearTool());
  }
  if (sweepToolActive())
  {
    toggleTool(sweepTool());
  }
  if (bevelToolActive())
  {
    toggleTool(bevelTool());
  }
  if (twistToolActive())
  {
    toggleTool(twistTool());
  }
  if (bendToolActive())
  {
    toggleTool(bendTool());
  }
  if (clipToolActive())
  {
    toggleTool(clipTool());
  }
  if (booleanSubtractToolActive())
  {
    toggleTool(booleanSubtractTool());
  }
  if (booleanUnionToolActive())
  {
    toggleTool(booleanUnionTool());
  }
  if (booleanIntersectToolActive())
  {
    toggleTool(booleanIntersectTool());
  }
}

bool MapViewToolBox::canToggleAnyVertexTool() const
{
  return !dragging();
}

bool MapViewToolBox::anyVertexToolActive() const
{
  return vertexToolActive() || edgeToolActive() || faceToolActive();
}

bool MapViewToolBox::anyNodeHandleToolActive() const
{
  return anyVertexToolActive() || controlPointToolActive();
}

void MapViewToolBox::toggleVertexTool()
{
  if (canToggleAnyVertexTool())
  {
    toggleTool(vertexTool());
  }
}

bool MapViewToolBox::vertexToolActive() const
{
  return m_vertexTool->active();
}

void MapViewToolBox::toggleEdgeTool()
{
  if (canToggleAnyVertexTool())
  {
    toggleTool(edgeTool());
  }
}

bool MapViewToolBox::edgeToolActive() const
{
  return m_edgeTool->active();
}

void MapViewToolBox::toggleFaceTool()
{
  if (canToggleAnyVertexTool())
  {
    toggleTool(faceTool());
  }
}

bool MapViewToolBox::faceToolActive() const
{
  return m_faceTool->active();
}

bool MapViewToolBox::canToggleSculptPaintTool() const
{
  return !dragging();
}

void MapViewToolBox::toggleSculptPaintTool()
{
  if (canToggleSculptPaintTool())
  {
    toggleTool(sculptPaintTool());
  }
}

bool MapViewToolBox::sculptPaintToolActive() const
{
  return m_sculptPaintTool->active();
}

bool MapViewToolBox::canToggleControlPointTool() const
{
  return !dragging();
}

void MapViewToolBox::toggleControlPointTool()
{
  if (canToggleControlPointTool())
  {
    toggleTool(controlPointTool());
  }
}

bool MapViewToolBox::controlPointToolActive() const
{
  return m_controlPointTool->active();
}

bool MapViewToolBox::lightVolumeToolActive() const
{
  return m_lightVolumeTool->active();
}

bool MapViewToolBox::aasEdgePickToolActive() const
{
  return m_aasEdgePickTool && m_aasEdgePickTool->active();
}

bool MapViewToolBox::aasAreaPickToolActive() const
{
  return m_aasAreaPickTool && m_aasAreaPickTool->active();
}

bool MapViewToolBox::anyModalToolActive() const
{
  return rotateToolActive() || sweepToolActive() || scaleToolActive() || shearToolActive()
         || bevelToolActive() || twistToolActive() || bendToolActive()
         || anyBooleanToolActive() || modalExtrudeToolActive()
         || anyNodeHandleToolActive();
}

void MapViewToolBox::moveNodeHandles(const vm::vec3d& delta)
{
  contract_pre(anyNodeHandleToolActive());

  if (vertexToolActive())
  {
    vertexTool().moveSelection(delta);
  }
  else if (edgeToolActive())
  {
    edgeTool().moveSelection(delta);
  }
  else if (faceToolActive())
  {
    faceTool().moveSelection(delta);
  }
  else if (controlPointToolActive())
  {
    controlPointTool().moveSelection(delta);
  }
}

bool MapViewToolBox::cancel(ToolChain& chain)
{
  if (dragging())
  {
    cancelMouseDrag();
    return true;
  }

  if (anyVertexToolActive())
  {
    if (rotateToolActive())
    {
      deactivateTool(rotateTool());
      return true;
    }
    if (scaleToolActive())
    {
      deactivateTool(scaleTool());
      return true;
    }
    if (shearToolActive())
    {
      deactivateTool(shearTool());
      return true;
    }
  }

  return ToolBox::cancel(chain);
}

bool MapViewToolBox::deactivateCurrentTool()
{
  if (anyVertexToolActive())
  {
    if (rotateToolActive())
    {
      deactivateTool(rotateTool());
      return true;
    }
    if (scaleToolActive())
    {
      deactivateTool(scaleTool());
      return true;
    }
    if (shearToolActive())
    {
      deactivateTool(shearTool());
      return true;
    }
  }

  return ToolBox::deactivateCurrentTool();
}

ToolInteractionPolicy MapViewToolBox::activeInteractionPolicy() const
{
  if (hasActiveModalTool())
  {
    return ToolBox::activeInteractionPolicy();
  }
  if (m_defaultToolMode == DefaultToolMode::DrawShape && m_drawShapeTool)
  {
    return m_drawShapeTool->interactionPolicy();
  }
  return ToolInteractionPolicy{
    EmptySpaceClickPolicy::DeselectAll,
    EmptySpaceDragPolicy::BrushMarquee,
    true,
    false};
}

bool MapViewToolBox::nudgeLightVolumeElement(const vm::vec3d& delta)
{
  return m_lightVolumeTool->nudgeClickedElement(delta);
}

void MapViewToolBox::createTools(QStackedLayout* bookCtrl)
{
  m_bookCtrl = bookCtrl;

  m_clipTool = std::make_unique<ClipTool>(m_document);
  m_clipTool->setDeferredCallbackScheduler(
    [](const int delayMs, std::function<void()> cb) {
      if (auto* app = QCoreApplication::instance())
      {
        const int effectiveMs = std::max(delayMs, QApplication::doubleClickInterval());
        QTimer::singleShot(effectiveMs, app, [fn = std::move(cb)]() { fn(); });
      }
    });
  m_assembleBrushTool = std::make_unique<AssembleBrushTool>(m_document);
  m_assemblePatchTool = std::make_unique<AssemblePatchTool>(m_document);
  m_curveShapeTool = std::make_unique<CurveShapeTool>(m_document);
  m_createEntityTool = std::make_unique<CreateEntityTool>(m_document);
  m_createPrefabTool = std::make_unique<CreatePrefabTool>(m_document);
  m_drawShapeTool = std::make_unique<DrawShapeTool>(m_document);
  m_moveObjectsTool = std::make_unique<MoveObjectsTool>(m_document);
  m_extrudeTool = std::make_unique<ExtrudeTool>(m_document);
  m_rotateTool = std::make_unique<RotateTool>(m_document);
  m_sweepTool = std::make_unique<SweepTool>(m_document);
  m_scaleTool = std::make_unique<ScaleTool>(m_document);
  m_scaleTool->setRequireProximityForBackSidePick(true);
  m_shearTool = std::make_unique<ShearTool>(m_document);
  m_shearTool->setRequireProximityForBackSidePick(true);
  m_bevelTool = std::make_unique<BevelTool>(m_document);
  m_twistTool = std::make_unique<TwistTool>(m_document);
  m_bendTool = std::make_unique<BendTool>(m_document);
  m_booleanSubtractTool =
    std::make_unique<BooleanTool>(m_document, mdl::BrushBooleanOp::Subtract);
  m_booleanUnionTool =
    std::make_unique<BooleanTool>(m_document, mdl::BrushBooleanOp::Union);
  m_booleanIntersectTool =
    std::make_unique<BooleanTool>(m_document, mdl::BrushBooleanOp::Intersect);
  m_modalExtrudeTool = std::make_unique<ModalExtrudeTool>(*m_extrudeTool);
  m_aasEdgePickTool =
    std::make_unique<ModalAasEdgePickTool>(m_document, m_syncingAasPickMode);
  m_aasAreaPickTool =
    std::make_unique<ModalAasAreaPickTool>(m_document, m_syncingAasPickMode);
  m_vertexTool = std::make_unique<VertexTool>(m_document);
  m_edgeTool = std::make_unique<EdgeTool>(m_document);
  m_faceTool = std::make_unique<FaceTool>(m_document);
  m_sculptPaintTool = std::make_unique<SculptPaintTool>(m_document);
  m_controlPointTool = std::make_unique<ControlPointTool>(m_document);
  m_lightVolumeTool = std::make_unique<LightVolumeTool>(m_document);
  m_marqueeSelectTool = std::make_unique<MarqueeSelectTool>(m_document);

  // the light volume tool and AAS pick tools are in both groups: the first lacks the vertex tool
  addExclusiveToolGroup(
    assembleBrushTool(),
    assemblePatchTool(),
    curveShapeTool(),
    rotateTool(),
    sweepTool(),
    scaleTool(),
    shearTool(),
    bevelTool(),
    twistTool(),
    bendTool(),
    booleanSubtractTool(),
    booleanUnionTool(),
    booleanIntersectTool(),
    modalExtrudeTool(),
    controlPointTool(),
    sculptPaintTool(),
    clipTool(),
    lightVolumeTool(),
    *m_aasEdgePickTool,
    *m_aasAreaPickTool);

  addExclusiveToolGroup(
    assembleBrushTool(),
    assemblePatchTool(),
    curveShapeTool(),
    sweepTool(),
    bevelTool(),
    twistTool(),
    bendTool(),
    booleanSubtractTool(),
    booleanUnionTool(),
    booleanIntersectTool(),
    modalExtrudeTool(),
    vertexTool(),
    edgeTool(),
    faceTool(),
    sculptPaintTool(),
    controlPointTool(),
    clipTool(),
    lightVolumeTool(),
    *m_aasEdgePickTool,
    *m_aasAreaPickTool);

  addExclusiveToolGroup(scaleTool(), shearTool(), edgeTool(), faceTool());

  // the light volume handles work whenever the move tool does (D56)
  auto& lightVolumeHandles = lightVolumeTool().handles();
  suppressWhileActive(
    assembleBrushTool(), moveObjectsTool(), extrudeTool(), lightVolumeHandles);
  suppressWhileActive(
    assemblePatchTool(), moveObjectsTool(), extrudeTool(), lightVolumeHandles);
  suppressWhileActive(
    curveShapeTool(), moveObjectsTool(), extrudeTool(), lightVolumeHandles);
  suppressWhileActive(
    rotateTool(), moveObjectsTool(), extrudeTool(), lightVolumeHandles);
  suppressWhileActive(sweepTool(), moveObjectsTool(), extrudeTool(), lightVolumeHandles);
  suppressWhileActive(scaleTool(), moveObjectsTool(), extrudeTool(), lightVolumeHandles);
  suppressWhileActive(shearTool(), moveObjectsTool(), extrudeTool(), lightVolumeHandles);
  suppressWhileActive(bevelTool(), moveObjectsTool(), extrudeTool(), lightVolumeHandles);
  suppressWhileActive(twistTool(), moveObjectsTool(), extrudeTool(), lightVolumeHandles);
  suppressWhileActive(bendTool(), moveObjectsTool(), extrudeTool(), lightVolumeHandles);
  suppressWhileActive(
    booleanSubtractTool(), moveObjectsTool(), extrudeTool(), lightVolumeHandles);
  suppressWhileActive(
    booleanUnionTool(), moveObjectsTool(), extrudeTool(), lightVolumeHandles);
  suppressWhileActive(
    booleanIntersectTool(), moveObjectsTool(), extrudeTool(), lightVolumeHandles);
  suppressWhileActive(modalExtrudeTool(), moveObjectsTool(), lightVolumeHandles);
  suppressWhileActive(
    sculptPaintTool(), moveObjectsTool(), extrudeTool(), lightVolumeHandles);
  suppressWhileActive(
    vertexTool(), moveObjectsTool(), extrudeTool(), lightVolumeHandles);
  suppressWhileActive(edgeTool(), moveObjectsTool(), extrudeTool(), lightVolumeHandles);
  suppressWhileActive(faceTool(), moveObjectsTool(), extrudeTool(), lightVolumeHandles);
  suppressWhileActive(
    controlPointTool(), moveObjectsTool(), extrudeTool(), lightVolumeHandles);
  suppressWhileActive(clipTool(), moveObjectsTool(), extrudeTool(), lightVolumeHandles);
  suppressWhileActive(
    *m_aasEdgePickTool, moveObjectsTool(), extrudeTool(), lightVolumeHandles);
  suppressWhileActive(
    *m_aasAreaPickTool, moveObjectsTool(), extrudeTool(), lightVolumeHandles);
  // the move tool and the handles stay: a drag that starts on the light's own box moves
  // the light
  suppressWhileActive(lightVolumeTool(), extrudeTool());

  addTool(moveObjectsTool());
  addTool(rotateTool());
  addTool(sweepTool());
  addTool(scaleTool());
  addTool(shearTool());
  addTool(bevelTool());
  addTool(twistTool());
  addTool(bendTool());
  addTool(booleanSubtractTool());
  addTool(booleanUnionTool());
  addTool(booleanIntersectTool());
  addTool(modalExtrudeTool());
  addTool(*m_aasEdgePickTool);
  addTool(*m_aasAreaPickTool);
  addTool(extrudeTool());
  addTool(assembleBrushTool());
  addTool(assemblePatchTool());
  addTool(curveShapeTool());
  addTool(clipTool());
  addTool(vertexTool());
  addTool(edgeTool());
  addTool(faceTool());
  addTool(sculptPaintTool());
  addTool(controlPointTool());
  addTool(createEntityTool());
  addTool(createPrefabTool());
  addTool(drawShapeTool());
  addTool(lightVolumeTool());
  addTool(marqueeSelectTool());

  auto* parent = bookCtrl->parentWidget();

  m_emptyToolPage = new QWidget{parent};
  bookCtrl->addWidget(m_emptyToolPage);

  m_rotateToolPage = new RotateToolPage{m_document, rotateTool(), parent};
  bookCtrl->addWidget(m_rotateToolPage);

  m_scaleToolPage = new ScaleToolPage{m_document, scaleTool(), parent};
  bookCtrl->addWidget(m_scaleToolPage);

  m_controlPointToolPage = new ControlPointToolPage{m_document, parent};
  bookCtrl->addWidget(m_controlPointToolPage);

  m_selectToolPage = new SelectToolPage{marqueeSelectTool(), parent};
  bookCtrl->addWidget(m_selectToolPage);

  m_drawShapeToolPage = new DrawShapeToolPage{drawShapeTool().extensionManager(), parent};
  bookCtrl->addWidget(m_drawShapeToolPage);

  updateDefaultTools();
  updateToolPage();
}

void MapViewToolBox::connectObservers()
{
  m_notifierConnection +=
    toolActivatedNotifier.connect(this, &MapViewToolBox::toolActivated);
  m_notifierConnection +=
    toolDeactivatedNotifier.connect(this, &MapViewToolBox::toolDeactivated);

  m_notifierConnection += m_document.documentWasLoadedNotifier.connect(
    this, &MapViewToolBox::documentWasLoaded);

  m_notifierConnection += m_document.selectionDidChangeNotifier.connect(
    this, &MapViewToolBox::selectionDidChange);

  m_notifierConnection += lightVolumeTool().modeDidChangeNotifier.connect(
    this, &MapViewToolBox::lightVolumeToolModeDidChange);
  m_notifierConnection +=
    m_document.aasEdgePickModeDidChangeNotifier.connect([this](const bool on) {
      if (m_syncingAasPickMode)
      {
        return;
      }
      m_syncingAasPickMode = true;
      const auto resetSync = kdl::invoke_later{[this]() { m_syncingAasPickMode = false; }};
      if (on)
      {
        activateTool(*m_aasEdgePickTool);
      }
      else if (m_aasEdgePickTool->active())
      {
        deactivateTool(*m_aasEdgePickTool);
      }
    });
  m_notifierConnection +=
    m_document.aasAreaPickModeDidChangeNotifier.connect([this](const bool on) {
      if (m_syncingAasPickMode)
      {
        return;
      }
      m_syncingAasPickMode = true;
      const auto resetSync = kdl::invoke_later{[this]() { m_syncingAasPickMode = false; }};
      if (on)
      {
        activateTool(*m_aasAreaPickTool);
      }
      else if (m_aasAreaPickTool->active())
      {
        deactivateTool(*m_aasAreaPickTool);
      }
    });
  m_notifierConnection +=
    assembleBrushTool().modeDidChangeNotifier.connect([this]() { updateEditorContext(); });
  m_notifierConnection +=
    assemblePatchTool().modeDidChangeNotifier.connect([this]() { updateEditorContext(); });
  m_notifierConnection += vertexTool().toolHandleSelectionChangedNotifier.connect(
    [this](Tool&) {
      m_rotateTool->onComponentSelectionChanged(
        !vertexTool().isNotifyingCommandHandleChange());
    });
  m_notifierConnection += edgeTool().toolHandleSelectionChangedNotifier.connect(
    [this](Tool&) {
      m_rotateTool->onComponentSelectionChanged(
        !edgeTool().isNotifyingCommandHandleChange());
    });
  m_notifierConnection += faceTool().toolHandleSelectionChangedNotifier.connect(
    [this](Tool&) {
      m_rotateTool->onComponentSelectionChanged(
        !faceTool().isNotifyingCommandHandleChange());
    });
}

void MapViewToolBox::updateDefaultTools()
{
  const bool modalSuppressed = hasActiveModalTool() || activatingTool() != nullptr;
  const bool wantSelect = !modalSuppressed && m_defaultToolMode == DefaultToolMode::Select;
  const bool wantDrawShape =
    !modalSuppressed && m_defaultToolMode == DefaultToolMode::DrawShape;

  // Keep MarqueeSelectTool active so empty-space and Ctrl+empty-space brush marquee
  // selection works consistently across resting and armed tool states (gated by
  // ToolInteractionPolicy in MarqueeSelectToolController).
  if (m_marqueeSelectTool && !m_marqueeSelectTool->active())
  {
    m_marqueeSelectTool->activate();
  }
  if (m_drawShapeTool)
  {
    if (wantDrawShape && !m_drawShapeTool->active())
    {
      m_drawShapeTool->activate();
    }
    else if (!wantDrawShape && m_drawShapeTool->active())
    {
      m_drawShapeTool->deactivate();
    }
  }
  if (m_extrudeTool)
  {
    m_extrudeTool->setRequireProximityForHorizonPick(wantSelect);
  }
}

void MapViewToolBox::toolActivated(Tool& tool)
{
  if (&tool != m_marqueeSelectTool.get() && &tool != m_drawShapeTool.get())
  {
    updateDefaultTools();
  }
  updateRotateToolComponentMode();
  updateEditorContext();
  updateToolPage();
}

void MapViewToolBox::toolDeactivated(Tool& tool)
{
  if (&tool != m_marqueeSelectTool.get() && &tool != m_drawShapeTool.get())
  {
    updateDefaultTools();
  }
  updateRotateToolComponentMode();
  updateEditorContext();
  updateToolPage();
}

void MapViewToolBox::updateRotateToolComponentMode()
{
  const auto mode = vertexToolActive() ? RotateTool::ComponentMode::Vertex
                    : edgeToolActive() ? RotateTool::ComponentMode::Edge
                    : faceToolActive() ? RotateTool::ComponentMode::Face
                                       : RotateTool::ComponentMode::None;
  m_rotateTool->setComponentMode(mode);
}

void MapViewToolBox::updateEditorContext()
{
  auto& editorContext = m_document.map().editorContext();
  const bool blockSelection =
    curveShapeToolActive()
    || (assembleBrushToolActive() && !assembleBrushTool().shapeKind().has_value())
    || (assemblePatchToolActive()
        && assemblePatchTool().shapeKind() == PatchShapeKind::Freeform);
  editorContext.setBlockSelection(blockSelection);
}

void MapViewToolBox::documentWasLoaded()
{
  deactivateAllTools();
  setDefaultToolMode(DefaultToolMode::Select);
}

void MapViewToolBox::selectionDidChange(const mdl::SelectionChange&)
{
  updateToolPage();
}

void MapViewToolBox::lightVolumeToolModeDidChange()
{
  // the light volume tool is active only to draw (D56): when a drawn volume ends or Esc
  // leaves draw mode, it turns off once the drag has gone (queued so a synchronous
  // Handles -> Draw re-entry keeps it active).
  if (
    lightVolumeTool().active()
    && lightVolumeTool().mode() == LightVolumeTool::Mode::Handles)
  {
    QMetaObject::invokeMethod(
      this,
      [this]() {
        auto& tool = lightVolumeTool();
        if (tool.active() && tool.mode() == LightVolumeTool::Mode::Handles && !dragging())
        {
          deactivateTool(tool);
        }
      },
      Qt::QueuedConnection);
  }
}

void MapViewToolBox::updateToolPage()
{
  if (rotateToolActive())
  {
    m_bookCtrl->setCurrentWidget(m_rotateToolPage);
  }
  else if (scaleToolActive())
  {
    m_bookCtrl->setCurrentWidget(m_scaleToolPage);
  }
  else if (controlPointToolActive())
  {
    m_bookCtrl->setCurrentWidget(m_controlPointToolPage);
  }
  else if (
    assembleBrushToolActive() || assemblePatchToolActive() || curveShapeToolActive()
    || shearToolActive() || sweepToolActive() || bevelToolActive() || twistToolActive()
    || bendToolActive() || anyBooleanToolActive() || modalExtrudeToolActive()
    || sculptPaintToolActive() || vertexToolActive() || edgeToolActive()
    || faceToolActive() || clipToolActive() || lightVolumeToolActive()
    || aasEdgePickToolActive() || aasAreaPickToolActive())
  {
    m_bookCtrl->setCurrentWidget(m_emptyToolPage);
  }
  else
  {
    m_bookCtrl->setCurrentWidget(
      m_defaultToolMode == DefaultToolMode::Select ? m_selectToolPage
                                                   : m_drawShapeToolPage);
  }
}

namespace
{

vm::vec3d shapeVolumeDraftTopCorner(const ShapeVolumeDraft& draft)
{
  const auto axis = draft.extrusionAxis;
  auto topCorner = draft.extrusionAnchor;
  const double distToMax = std::abs(draft.currentBounds.max[axis] - draft.baseCoord);
  const double distToMin = std::abs(draft.currentBounds.min[axis] - draft.baseCoord);
  topCorner[axis] =
    distToMax >= distToMin ? draft.currentBounds.max[axis] : draft.currentBounds.min[axis];
  return topCorner;
}

} // namespace

std::optional<vm::vec3d> MapViewToolBox::active3DCursorOverride() const
{
  if (const auto dragPt = activeDragPoint())
  {
    return dragPt;
  }
  if (const auto dropPt = activeDropPoint())
  {
    return dropPt;
  }
  if (const auto& draft = m_drawShapeTool->pendingShapeVolume())
  {
    return shapeVolumeDraftTopCorner(*draft);
  }
  if (const auto& draft = m_assembleBrushTool->pendingShapeVolume())
  {
    return shapeVolumeDraftTopCorner(*draft);
  }
  return std::nullopt;
}

} // namespace tb::ui
