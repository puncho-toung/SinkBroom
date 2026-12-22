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

#pragma once

#include "base/Notifier.h"
#include "base/NotifierConnection.h"
#include "ui/ToolBox.h"

#include "vm/vec.h"

#include <memory>
#include <optional>

class QStackedLayout;
class QWidget;

namespace tb
{
namespace mdl
{
struct SelectionChange;
} // namespace mdl

namespace ui
{
class ClipTool;
class AssembleBrushTool;
class AssemblePatchTool;
class BendTool;
class BevelTool;
class BooleanTool;
class CreateEntityTool;
class CreatePrefabTool;
class CurveShapeTool;
class DrawShapeTool;
class MapDocument;
class ModalAasAreaPickTool;
class ModalAasEdgePickTool;
class ModalExtrudeTool;
class MoveObjectsTool;
class ExtrudeTool;
class RotateTool;
class SweepTool;
class ScaleTool;
class SculptPaintTool;
class ShearTool;
class TwistTool;
class VertexTool;
class EdgeTool;
class FaceTool;
class ControlPointTool;
class LightVolumeTool;
class MarqueeSelectTool;

enum class DefaultToolMode
{
  Select,
  DrawShape
};

class MapViewToolBox : public ToolBox
{
private:
  MapDocument& m_document;
  QStackedLayout* m_bookCtrl = nullptr;

  std::unique_ptr<ClipTool> m_clipTool;
  std::unique_ptr<AssembleBrushTool> m_assembleBrushTool;
  std::unique_ptr<AssemblePatchTool> m_assemblePatchTool;
  std::unique_ptr<CurveShapeTool> m_curveShapeTool;
  std::unique_ptr<CreateEntityTool> m_createEntityTool;
  std::unique_ptr<CreatePrefabTool> m_createPrefabTool;
  std::unique_ptr<DrawShapeTool> m_drawShapeTool;
  std::unique_ptr<MoveObjectsTool> m_moveObjectsTool;
  std::unique_ptr<ExtrudeTool> m_extrudeTool;
  std::unique_ptr<RotateTool> m_rotateTool;
  std::unique_ptr<SweepTool> m_sweepTool;
  std::unique_ptr<ScaleTool> m_scaleTool;
  std::unique_ptr<ShearTool> m_shearTool;
  std::unique_ptr<BevelTool> m_bevelTool;
  std::unique_ptr<TwistTool> m_twistTool;
  std::unique_ptr<BendTool> m_bendTool;
  std::unique_ptr<BooleanTool> m_booleanSubtractTool;
  std::unique_ptr<BooleanTool> m_booleanUnionTool;
  std::unique_ptr<BooleanTool> m_booleanIntersectTool;
  std::unique_ptr<ModalExtrudeTool> m_modalExtrudeTool;
  std::unique_ptr<ModalAasEdgePickTool> m_aasEdgePickTool;
  std::unique_ptr<ModalAasAreaPickTool> m_aasAreaPickTool;
  std::unique_ptr<VertexTool> m_vertexTool;
  std::unique_ptr<EdgeTool> m_edgeTool;
  std::unique_ptr<FaceTool> m_faceTool;
  std::unique_ptr<SculptPaintTool> m_sculptPaintTool;
  std::unique_ptr<ControlPointTool> m_controlPointTool;
  std::unique_ptr<LightVolumeTool> m_lightVolumeTool;
  std::unique_ptr<MarqueeSelectTool> m_marqueeSelectTool;

  QWidget* m_emptyToolPage = nullptr;
  QWidget* m_rotateToolPage = nullptr;
  QWidget* m_scaleToolPage = nullptr;
  QWidget* m_controlPointToolPage = nullptr;
  QWidget* m_selectToolPage = nullptr;
  QWidget* m_drawShapeToolPage = nullptr;

  DefaultToolMode m_defaultToolMode = DefaultToolMode::Select;
  bool m_syncingAasPickMode = false;
  NotifierConnection m_notifierConnection;

public:
  Notifier<DefaultToolMode> defaultToolModeDidChangeNotifier;

public:
  MapViewToolBox(MapDocument& map, QStackedLayout* bookCtrl);
  ~MapViewToolBox() override;

public: // tools
  const ClipTool& clipTool() const;
  ClipTool& clipTool();

  const AssembleBrushTool& assembleBrushTool() const;
  AssembleBrushTool& assembleBrushTool();

  const AssemblePatchTool& assemblePatchTool() const;
  AssemblePatchTool& assemblePatchTool();

  const CurveShapeTool& curveShapeTool() const;
  CurveShapeTool& curveShapeTool();

  const CreateEntityTool& createEntityTool() const;
  CreateEntityTool& createEntityTool();

  const CreatePrefabTool& createPrefabTool() const;
  CreatePrefabTool& createPrefabTool();

  const DrawShapeTool& drawShapeTool() const;
  DrawShapeTool& drawShapeTool();

  const MoveObjectsTool& moveObjectsTool() const;
  MoveObjectsTool& moveObjectsTool();

  const ExtrudeTool& extrudeTool() const;
  ExtrudeTool& extrudeTool();

  const RotateTool& rotateTool() const;
  RotateTool& rotateTool();

  const SweepTool& sweepTool() const;
  SweepTool& sweepTool();

  const ScaleTool& scaleTool() const;
  ScaleTool& scaleTool();

  const ShearTool& shearTool() const;
  ShearTool& shearTool();

  const BevelTool& bevelTool() const;
  BevelTool& bevelTool();

  const TwistTool& twistTool() const;
  TwistTool& twistTool();

  const BendTool& bendTool() const;
  BendTool& bendTool();

  const BooleanTool& booleanSubtractTool() const;
  BooleanTool& booleanSubtractTool();

  const BooleanTool& booleanUnionTool() const;
  BooleanTool& booleanUnionTool();

  const BooleanTool& booleanIntersectTool() const;
  BooleanTool& booleanIntersectTool();

  const ModalExtrudeTool& modalExtrudeTool() const;
  ModalExtrudeTool& modalExtrudeTool();

  const VertexTool& vertexTool() const;
  VertexTool& vertexTool();

  const EdgeTool& edgeTool() const;
  EdgeTool& edgeTool();

  const FaceTool& faceTool() const;
  FaceTool& faceTool();

  const SculptPaintTool& sculptPaintTool() const;
  SculptPaintTool& sculptPaintTool();

  const ControlPointTool& controlPointTool() const;
  ControlPointTool& controlPointTool();

  const LightVolumeTool& lightVolumeTool() const;
  LightVolumeTool& lightVolumeTool();

  const MarqueeSelectTool& marqueeSelectTool() const;
  MarqueeSelectTool& marqueeSelectTool();
  bool marqueeSelectToolActive() const;

  DefaultToolMode defaultToolMode() const;
  void setDefaultToolMode(DefaultToolMode mode);
  void toggleDefaultToolMode();

  bool canToggleAssembleBrushTool() const;
  void toggleAssembleBrushTool();
  void activateAssembleBrushTool();
  bool assembleBrushToolActive() const;
  void performAssembleBrush();

  bool canToggleAssemblePatchTool() const;
  void toggleAssemblePatchTool();
  bool assemblePatchToolActive() const;
  void performAssemblePatch();

  bool canToggleCurveShapeTool() const;
  void toggleCurveShapeTool();
  bool curveShapeToolActive() const;
  void performCurveShape();
  void performDrawShape();

  bool canToggleClipTool() const;
  void toggleClipTool();
  bool clipToolActive() const;
  void toggleClipSide();
  void performClip();
  void removeLastClipPoint();
  void moveClipVolume(const vm::vec3d& delta);

  bool canToggleRotateTool() const;
  void toggleRotateTool();
  bool rotateToolActive() const;
  double rotateToolAngle() const;
  vm::vec3d rotateToolCenter() const;
  void moveRotationCenter(const vm::vec3d& delta);

  bool canToggleSweepTool() const;
  void toggleSweepTool();
  bool sweepToolActive() const;

  bool canToggleScaleTool() const;
  void toggleScaleTool();
  bool scaleToolActive() const;

  bool canToggleShearTool() const;
  void toggleShearTool();
  bool shearToolActive() const;

  bool canToggleBevelTool() const;
  void toggleBevelTool();
  bool bevelToolActive() const;

  bool canToggleTwistTool() const;
  void toggleTwistTool();
  bool twistToolActive() const;
  void performTwist();

  bool canToggleBendTool() const;
  void toggleBendTool();
  bool bendToolActive() const;
  void moveBendHandle(const vm::vec3d& delta);

  bool canToggleBooleanSubtractTool() const;
  void toggleBooleanSubtractTool();
  bool booleanSubtractToolActive() const;

  bool canToggleBooleanUnionTool() const;
  void toggleBooleanUnionTool();
  bool booleanUnionToolActive() const;

  bool canToggleBooleanIntersectTool() const;
  void toggleBooleanIntersectTool();
  bool booleanIntersectToolActive() const;

  BooleanTool* activeBooleanTool();
  const BooleanTool* activeBooleanTool() const;
  bool anyBooleanToolActive() const;
  void performBoolean();

  bool canUndoTool() const;
  bool canRedoTool() const;
  const std::string* toolUndoCommandName() const;
  const std::string* toolRedoCommandName() const;
  bool undoTool();
  bool redoTool();
  void clearToolRedoHistory();

  bool canToggleModalExtrudeTool() const;
  void toggleModalExtrudeTool();
  bool modalExtrudeToolActive() const;

  bool anyGeometryToolActive() const;
  void deactivateGeometryTools();

  bool canToggleAnyVertexTool() const;
  bool anyVertexToolActive() const;
  bool anyNodeHandleToolActive() const;

  void toggleVertexTool();
  bool vertexToolActive() const;

  void toggleEdgeTool();
  bool edgeToolActive() const;

  void toggleFaceTool();
  bool faceToolActive() const;

  bool canToggleSculptPaintTool() const;
  void toggleSculptPaintTool();
  bool sculptPaintToolActive() const;

  bool canToggleControlPointTool() const;
  void toggleControlPointTool();
  bool controlPointToolActive() const;

  /**
   * The light volume tool has no toggle of its own: the light editor panel activates it
   * for its draw mode. Its handles and surfaces work without it (D56).
   */
  bool lightVolumeToolActive() const;
  bool aasEdgePickToolActive() const;
  bool aasAreaPickToolActive() const;

  /**
   * Whether a tool is active that blocks the actions which edit the selection as a
   * whole. The light volume tool is not one of them.
   */
  bool anyModalToolActive() const;

  void moveNodeHandles(const vm::vec3d& delta);

  /**
   * Offers one step of the keys that move objects to the clicked element of the selected
   * light's volume (D68): a spot light's clicked base is sheared by the given world
   * delta. Returns false if the step is not the volume's, so that the keys move the
   * selection.
   */
  bool cancel(ToolChain& chain) override;
  bool deactivateCurrentTool() override;
  ToolInteractionPolicy activeInteractionPolicy() const override;

  bool nudgeLightVolumeElement(const vm::vec3d& delta);

  std::optional<vm::vec3d> active3DCursorOverride() const;

private: // Tool related methods
  void createTools(QStackedLayout* bookCtrl);
  void updateDefaultTools();

private: // notification
  void connectObservers();
  void toolActivated(Tool& tool);
  void toolDeactivated(Tool& tool);
  void updateEditorContext();
  void updateRotateToolComponentMode();
  void documentWasLoaded();
  void selectionDidChange(const mdl::SelectionChange& selectionChange);
  void lightVolumeToolModeDidChange();

  void updateToolPage();
};

} // namespace ui
} // namespace tb
