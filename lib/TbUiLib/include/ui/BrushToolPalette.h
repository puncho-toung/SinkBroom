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

#include <QDockWidget>
#include <QWidget>

#include "base/NotifierConnection.h"
#include "mdl/ArchShapes.h"
#include "ui/DrawShapeToolExtensionKind.h"

#include <array>
#include <filesystem>
#include <optional>

class QCheckBox;
class QCloseEvent;
class QComboBox;
class QDoubleSpinBox;
class QFormLayout;
class QPushButton;
class QSpinBox;
class QStackedWidget;
class QToolButton;

namespace tb::ui
{
class AssembleBrushTool;
class CurveShapeTool;
class MapDocument;
class MapViewToolBox;

/**
 * Floating/dockable widget for the Brush Tool:
 * Lets the user switch between Freeform assembly and native drawable brush primitives,
 * configure shape parameters, and apply the selected shape to the current selection.
 */
class BrushToolPalette : public QWidget
{
  Q_OBJECT
private:
  MapDocument& m_document;
  AssembleBrushTool& m_tool;
  MapViewToolBox* m_toolBox = nullptr;
  CurveShapeTool* m_curveTool = nullptr;

  std::array<QToolButton*, 10> m_shapeButtons{};
  QStackedWidget* m_paramStack = nullptr;
  QCheckBox* m_groupCheck = nullptr;
  QPushButton* m_applyButton = nullptr;

  // Per-shape parameter widgets synced with AssembleBrushTool::extensionManager()
  QFormLayout* m_archForm = nullptr;
  QComboBox* m_archAxisCombo = nullptr;
  QSpinBox* m_archSidesSpin = nullptr;
  QComboBox* m_archCircleModeCombo = nullptr;
  QComboBox* m_archPresetCombo = nullptr;
  QDoubleSpinBox* m_archThicknessSpin = nullptr;
  int m_archThicknessRow = -1;
  QCheckBox* m_archSpandrelCheck = nullptr;
  int m_archSpandrelRow = -1;

  // Arch modifiers & fine-tuning
  QCheckBox* m_archKeystoneCheck = nullptr;
  QDoubleSpinBox* m_archKeystoneSizeSpin = nullptr;
  int m_archKeystoneRow = -1;
  QSpinBox* m_archLobesSpin = nullptr;
  QDoubleSpinBox* m_archLobeDepthSpin = nullptr;
  int m_archLobesRow = -1;
  QDoubleSpinBox* m_archShouldersSpin = nullptr;
  int m_archShouldersRow = -1;
  QDoubleSpinBox* m_archDrapingSpin = nullptr;
  QSpinBox* m_archDrapeStepsSpin = nullptr;
  int m_archDrapingRow = -1;
  QDoubleSpinBox* m_archKeelSpin = nullptr;
  int m_archKeelRow = -1;
  QDoubleSpinBox* m_archOgeeSpin = nullptr;
  int m_archOgeeRow = -1;
  QDoubleSpinBox* m_archClosingSpin = nullptr;
  QCheckBox* m_archBatteredJambsCheck = nullptr;
  int m_archClosingRow = -1;
  QDoubleSpinBox* m_archSharpnessSpin = nullptr;
  int m_archSharpnessRow = -1;
  QDoubleSpinBox* m_archFlatnessSpin = nullptr;
  int m_archFlatnessRow = -1;
  QDoubleSpinBox* m_archRampantSpin = nullptr;
  int m_archRampantRow = -1;
  QDoubleSpinBox* m_archFlorentineSpin = nullptr;
  int m_archFlorentineRow = -1;
  QDoubleSpinBox* m_archSillHeightSpin = nullptr;
  int m_archSillHeightRow = -1;
  QDoubleSpinBox* m_archFlareHeightSpin = nullptr;
  int m_archFlareHeightRow = -1;
  QDoubleSpinBox* m_archFlareLengthSpin = nullptr;
  int m_archFlareLengthRow = -1;

  QComboBox* m_cylAxisCombo = nullptr;
  QSpinBox* m_cylSidesSpin = nullptr;
  QComboBox* m_cylCircleModeCombo = nullptr;
  QCheckBox* m_cylHollowCheck = nullptr;
  QDoubleSpinBox* m_cylThicknessSpin = nullptr;

  QComboBox* m_coneAxisCombo = nullptr;
  QSpinBox* m_coneSidesSpin = nullptr;
  QComboBox* m_coneCircleModeCombo = nullptr;

  QComboBox* m_uvSphereAxisCombo = nullptr;
  QSpinBox* m_uvSphereSidesSpin = nullptr;
  QComboBox* m_uvSphereCircleModeCombo = nullptr;
  QSpinBox* m_uvSphereRingsSpin = nullptr;

  QFormLayout* m_stairForm = nullptr;
  QComboBox* m_stairStyleCombo = nullptr;
  QDoubleSpinBox* m_stairStepHeightSpin = nullptr;
  QComboBox* m_stairDirCombo = nullptr;
  QComboBox* m_stairStepLayoutCombo = nullptr;
  QCheckBox* m_stairFloatingCheck = nullptr;
  QCheckBox* m_stairEnclosedCheck = nullptr;
  QDoubleSpinBox* m_stairThicknessSpin = nullptr;
  int m_stairThicknessRow = -1;
  QDoubleSpinBox* m_spiralTurnSpin = nullptr;
  int m_spiralTurnRow = -1;
  QComboBox* m_spiralTurnDirCombo = nullptr;
  int m_spiralTurnDirRow = -1;
  QComboBox* m_spiralStepShapeCombo = nullptr;
  int m_spiralStepShapeRow = -1;
  QDoubleSpinBox* m_spiralInnerRadiusSpin = nullptr;
  int m_spiralInnerRadiusRow = -1;
  QDoubleSpinBox* m_alienDepthSpin = nullptr;
  int m_alienDepthRow = -1;
  QSpinBox* m_alienSegmentsSpin = nullptr;
  int m_alienSegmentsRow = -1;

  QSpinBox* m_icoAccuracySpin = nullptr;
  QSpinBox* m_quadSphereSubdivisionsSpin = nullptr;

  // Curve Shape Tool controls
  QDoubleSpinBox* m_curveWidthSpin = nullptr;
  QComboBox* m_curveCornerStyleCombo = nullptr;
  QSpinBox* m_curveFacesPer90Spin = nullptr;
  QComboBox* m_curveExtrudeOrientationCombo = nullptr;
  QPushButton* m_curveClearButton = nullptr;

  bool m_showingCurveSlot = false;
  NotifierConnection m_notifierConnection;

public:
  BrushToolPalette(
    MapDocument& document, AssembleBrushTool& tool, QWidget* parent = nullptr);
  BrushToolPalette(
    MapDocument& document, MapViewToolBox& toolBox, QWidget* parent = nullptr);

  QToolButton* shapeButton(std::optional<DrawShapeToolExtensionKind> kind) const;
  QToolButton* curveButton() const;
  QPushButton* applyButton() const;
  int currentPageIndex() const;

signals:
  void requestMapViewFocus();

private:
  bool canApplyShapeToSelection() const;
  void createGui();
  void connectObservers();
  void syncFromTool();
  void preferenceDidChange(const std::filesystem::path& path);
};

class BrushToolDockWidget : public QDockWidget
{
  Q_OBJECT
private:
  bool m_suppressCloseSignal = false;
  bool m_openedManuallyByUser = false;

public:
  explicit BrushToolDockWidget(QWidget* parent = nullptr);

  void showManually();
  void showFromTool();
  void hideFromTool();
  bool openedManuallyByUser() const;

signals:
  void closedByUser();

protected:
  void closeEvent(QCloseEvent* event) override;
};

} // namespace tb::ui
