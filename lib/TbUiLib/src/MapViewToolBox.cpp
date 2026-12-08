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

#include <QStackedLayout>
#include <QWidget>

#include "mdl/EditorContext.h"
#include "mdl/Map.h"
#include "mdl/Selection.h"
#include "ui/AssembleBrushTool.h"
#include "ui/ClipTool.h"
#include "ui/ControlPointTool.h"
#include "ui/ControlPointToolPage.h"
#include "ui/CreateEntityTool.h"
#include "ui/CreatePrefabTool.h"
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
#include "ui/SelectToolPage.h"
#include "ui/ShearTool.h"
#include "ui/SweepTool.h"
#include "ui/SweepToolPage.h"
#include "ui/VertexTool.h"

#include "kd/contracts.h"

#include <optional>

namespace tb::ui
{

MapViewToolBox::MapViewToolBox(MapDocument& document, QStackedLayout* bookCtrl)
  : m_document{document}
{
  createTools(bookCtrl);
  connectObservers();
}

MapViewToolBox::~MapViewToolBox() = default;

ClipTool& MapViewToolBox::clipTool()
{
  return *m_clipTool;
}

const AssembleBrushTool& MapViewToolBox::assembleBrushTool() const
{
  return *m_assembleBrushTool;
}

AssembleBrushTool& MapViewToolBox::assembleBrushTool()
{
  return KDL_CONST_OVERLOAD(assembleBrushTool());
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
    toggleTool(assembleBrushTool());
  }
}

bool MapViewToolBox::assembleBrushToolActive() const
{
  return m_assembleBrushTool->active();
}

void MapViewToolBox::performAssembleBrush()
{
  contract_pre(assembleBrushToolActive());

  // AssembleBrushTool only ever creates a single brush, so it is never grouped.
  m_assembleBrushTool->createBrushes(std::nullopt);
}

bool MapViewToolBox::canToggleClipTool() const
{
  const auto& map = m_document.map();
  return !dragging() && (clipToolActive() || map.selection().hasOnlyBrushes());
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

bool MapViewToolBox::canToggleRotateTool() const
{
  const auto& map = m_document.map();
  return !dragging() && (rotateToolActive() || map.selection().hasNodes());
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
  const auto& map = m_document.map();
  return !dragging() && (sweepToolActive() || map.selection().hasBrushFaces());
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

void MapViewToolBox::moveSweepCenter(const vm::vec3d& delta)
{
  contract_pre(sweepToolActive());

  const auto center = m_sweepTool->destinationCenter();
  m_sweepTool->setDestinationCenter(center + delta);
}

void MapViewToolBox::rotateSweepCap(const vm::vec3d& axis, const double angle)
{
  contract_pre(sweepToolActive());

  m_sweepTool->rotateDestinationCap(axis, angle);
}

void MapViewToolBox::scaleSweepCap(const double distance)
{
  contract_pre(sweepToolActive());

  m_sweepTool->moveScaleHandle(distance);
}

void MapViewToolBox::performSweep()
{
  contract_pre(sweepToolActive());

  m_sweepTool->commitSweep();
  deactivateCurrentTool();
}

bool MapViewToolBox::canToggleScaleTool() const
{
  const auto& map = m_document.map();
  return !dragging() && (scaleToolActive() || map.selection().hasNodes());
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
  const auto& map = m_document.map();
  return !dragging() && (shearToolActive() || map.selection().hasNodes());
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

bool MapViewToolBox::canToggleAnyVertexTool() const
{
  const auto& map = m_document.map();
  return !dragging()
         && (vertexToolActive() || edgeToolActive() || faceToolActive()
             || map.selection().hasOnlyBrushes());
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

bool MapViewToolBox::canToggleControlPointTool() const
{
  const auto& map = m_document.map();
  return !dragging() && (controlPointToolActive() || map.selection().hasOnlyPatches());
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

bool MapViewToolBox::anyModalToolActive() const
{
  return rotateToolActive() || sweepToolActive() || scaleToolActive() || shearToolActive()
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

bool MapViewToolBox::nudgeLightVolumeElement(const vm::vec3d& delta)
{
  return m_lightVolumeTool->nudgeClickedElement(delta);
}

void MapViewToolBox::createTools(QStackedLayout* bookCtrl)
{
  m_bookCtrl = bookCtrl;

  m_clipTool = std::make_unique<ClipTool>(m_document);
  m_assembleBrushTool = std::make_unique<AssembleBrushTool>(m_document);
  m_createEntityTool = std::make_unique<CreateEntityTool>(m_document);
  m_createPrefabTool = std::make_unique<CreatePrefabTool>(m_document);
  m_drawShapeTool = std::make_unique<DrawShapeTool>(m_document);
  m_moveObjectsTool = std::make_unique<MoveObjectsTool>(m_document);
  m_extrudeTool = std::make_unique<ExtrudeTool>(m_document);
  m_rotateTool = std::make_unique<RotateTool>(m_document);
  m_sweepTool = std::make_unique<SweepTool>(m_document);
  m_scaleTool = std::make_unique<ScaleTool>(m_document);
  m_shearTool = std::make_unique<ShearTool>(m_document);
  m_vertexTool = std::make_unique<VertexTool>(m_document);
  m_edgeTool = std::make_unique<EdgeTool>(m_document);
  m_faceTool = std::make_unique<FaceTool>(m_document);
  m_controlPointTool = std::make_unique<ControlPointTool>(m_document);
  m_lightVolumeTool = std::make_unique<LightVolumeTool>(m_document);
  m_marqueeSelectTool = std::make_unique<MarqueeSelectTool>(m_document);

  // the light volume tool is in both groups: the first lacks the vertex tool
  addExclusiveToolGroup(
    assembleBrushTool(),
    rotateTool(),
    sweepTool(),
    scaleTool(),
    shearTool(),
    controlPointTool(),
    edgeTool(),
    faceTool(),
    clipTool(),
    lightVolumeTool());

  addExclusiveToolGroup(
    assembleBrushTool(),
    vertexTool(),
    edgeTool(),
    faceTool(),
    controlPointTool(),
    clipTool(),
    lightVolumeTool());

  // the light volume handles work whenever the move tool does (D56)
  auto& lightVolumeHandles = lightVolumeTool().handles();
  suppressWhileActive(
    assembleBrushTool(), moveObjectsTool(), extrudeTool(), lightVolumeHandles);
  suppressWhileActive(
    rotateTool(), moveObjectsTool(), extrudeTool(), lightVolumeHandles);
  suppressWhileActive(sweepTool(), moveObjectsTool(), extrudeTool(), lightVolumeHandles);
  suppressWhileActive(scaleTool(), moveObjectsTool(), extrudeTool(), lightVolumeHandles);
  suppressWhileActive(shearTool(), moveObjectsTool(), extrudeTool(), lightVolumeHandles);
  suppressWhileActive(
    vertexTool(), moveObjectsTool(), extrudeTool(), lightVolumeHandles);
  suppressWhileActive(edgeTool(), moveObjectsTool(), extrudeTool(), lightVolumeHandles);
  suppressWhileActive(faceTool(), moveObjectsTool(), extrudeTool(), lightVolumeHandles);
  suppressWhileActive(
    controlPointTool(), moveObjectsTool(), extrudeTool(), lightVolumeHandles);
  suppressWhileActive(clipTool(), moveObjectsTool(), extrudeTool(), lightVolumeHandles);
  // the move tool and the handles stay: a drag that starts on the light's own box moves
  // the light
  suppressWhileActive(lightVolumeTool(), extrudeTool());

  addTool(moveObjectsTool());
  addTool(rotateTool());
  addTool(sweepTool());
  addTool(scaleTool());
  addTool(shearTool());
  addTool(extrudeTool());
  addTool(assembleBrushTool());
  addTool(clipTool());
  addTool(vertexTool());
  addTool(edgeTool());
  addTool(faceTool());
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

  m_sweepToolPage = new SweepToolPage{sweepTool(), parent};
  bookCtrl->addWidget(m_sweepToolPage);

  m_scaleToolPage = new ScaleToolPage{m_document, scaleTool(), parent};
  bookCtrl->addWidget(m_scaleToolPage);

  m_controlPointToolPage = new ControlPointToolPage{m_document, parent};
  bookCtrl->addWidget(m_controlPointToolPage);

  m_selectToolPage = new SelectToolPage{marqueeSelectTool(), parent};
  bookCtrl->addWidget(m_selectToolPage);

  auto* drawShapeToolPage =
    new DrawShapeToolPage{drawShapeTool().extensionManager(), parent};
  m_notifierConnection += drawShapeToolPage->applyParametersNotifier.connect(
    [this]() { drawShapeTool().applyExtensionParameters(); });
  m_drawShapeToolPage = drawShapeToolPage;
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
}

void MapViewToolBox::updateDefaultTools()
{
  const bool modalSuppressed = hasActiveModalTool();
  const bool wantSelect = !modalSuppressed && m_defaultToolMode == DefaultToolMode::Select;
  const bool wantDrawShape =
    !modalSuppressed && m_defaultToolMode == DefaultToolMode::DrawShape;

  if (m_marqueeSelectTool)
  {
    if (wantSelect && !m_marqueeSelectTool->active())
    {
      m_marqueeSelectTool->activate();
    }
    else if (!wantSelect && m_marqueeSelectTool->active())
    {
      m_marqueeSelectTool->deactivate();
    }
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
  updateEditorContext();
  updateToolPage();
}

void MapViewToolBox::toolDeactivated(Tool& tool)
{
  if (&tool != m_marqueeSelectTool.get() && &tool != m_drawShapeTool.get())
  {
    updateDefaultTools();
  }
  updateEditorContext();
  updateToolPage();
}

void MapViewToolBox::updateEditorContext()
{
  auto& editorContext = m_document.map().editorContext();
  editorContext.setBlockSelection(assembleBrushToolActive());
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
  // leaves draw mode, it turns off, once the drag that ended has gone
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
          toggleTool(tool);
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
  else if (sweepToolActive())
  {
    m_bookCtrl->setCurrentWidget(m_sweepToolPage);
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
    shearToolActive() || vertexToolActive() || edgeToolActive() || faceToolActive()
    || clipToolActive() || lightVolumeToolActive())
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

} // namespace tb::ui
