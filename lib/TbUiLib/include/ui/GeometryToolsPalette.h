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

#include <array>

class QCheckBox;
class QCloseEvent;
class QComboBox;
class QDoubleSpinBox;
class QLabel;
class QPushButton;
class QShowEvent;
class QSpinBox;
class QStackedWidget;
class QToolButton;

namespace tb::ui
{
class MapDocument;
class MapViewToolBox;

/**
 * Floating/dockable palette housing advanced geometry, patch deformation, and boolean
 * tools: Shear, Sweep, Bevel, Twist, Bend, Clip / Subtract, Subtract, Union, and
 * Intersect.
 */
class GeometryToolsPalette : public QWidget
{
  Q_OBJECT
public:
  enum class ToolSlot
  {
    Shear = 0,
    Sweep = 1,
    Bevel = 2,
    Twist = 3,
    Bend = 4,
    Clip = 5,
    Subtract = 6,
    Union = 7,
    Intersect = 8
  };

private:
  MapDocument& m_document;
  MapViewToolBox& m_toolBox;

  std::array<QToolButton*, 9> m_toolButtons{};
  QStackedWidget* m_paramStack = nullptr;

  // Sweep controls
  QSpinBox* m_sweepStepsSpin = nullptr;
  QSpinBox* m_sweepElbowSpin = nullptr;
  QDoubleSpinBox* m_sweepArcTurnAngleSpin = nullptr;
  QDoubleSpinBox* m_sweepPitchAngleSpin = nullptr;
  QCheckBox* m_sweepSnapCheck = nullptr;

  // Bevel controls
  QSpinBox* m_bevelSegmentsSpin = nullptr;
  QDoubleSpinBox* m_bevelRadiusSpin = nullptr;
  QCheckBox* m_bevelSnapCheck = nullptr;
  QPushButton* m_bevelApplyBtn = nullptr;
  QPushButton* m_bevelClearBtn = nullptr;
  QPushButton* m_bevelAllBtn = nullptr;
  QLabel* m_bevelStatusLabel = nullptr;

  // Twist controls
  std::array<QToolButton*, 3> m_twistAxisButtons{};
  QDoubleSpinBox* m_twistAngleSpin = nullptr;
  QSpinBox* m_twistSlicesSpin = nullptr;
  QCheckBox* m_twistCenteredCheck = nullptr;
  QCheckBox* m_twistSnapCheck = nullptr;
  QPushButton* m_twistApplyBtn = nullptr;
  QPushButton* m_twistResetBtn = nullptr;

  // Bend controls
  QSpinBox* m_bendSlicesSpin = nullptr;
  QCheckBox* m_bendSnapCheck = nullptr;

  // Clip / Subtract controls
  std::array<QToolButton*, 3> m_clipSideButtons{};
  QLabel* m_clipStatusLabel = nullptr;
  QPushButton* m_clipApplyBtn = nullptr;
  QPushButton* m_clipClearBtn = nullptr;
  QCheckBox* m_clipSnapCheck = nullptr;
  QComboBox* m_trimWidthPresetCombo = nullptr;
  QDoubleSpinBox* m_trimWidthSpin = nullptr;
  QCheckBox* m_trimFullDepthCheck = nullptr;
  QDoubleSpinBox* m_trimDepthSpin = nullptr;
  QPushButton* m_autoTrimBtn = nullptr;

  // Boolean Subtract controls
  QCheckBox* m_booleanSubtractKeepSourceCheck = nullptr;
  QPushButton* m_booleanSubtractApplyBtn = nullptr;
  QLabel* m_booleanSubtractStatusLabel = nullptr;

  // Boolean Union controls
  QCheckBox* m_booleanUnionConvexHullCheck = nullptr;
  QPushButton* m_booleanUnionApplyBtn = nullptr;
  QLabel* m_booleanUnionStatusLabel = nullptr;

  // Boolean Intersect controls
  QCheckBox* m_booleanIntersectKeepSourceCheck = nullptr;
  QPushButton* m_booleanIntersectApplyBtn = nullptr;
  QLabel* m_booleanIntersectStatusLabel = nullptr;

  bool m_syncPending = false;
  NotifierConnection m_notifierConnection;

public:
  GeometryToolsPalette(
    MapDocument& document, MapViewToolBox& toolBox, QWidget* parent = nullptr);

  QToolButton* toolButton(ToolSlot slot) const;
  int currentPageIndex() const;

signals:
  void requestMapViewFocus();

protected:
  void showEvent(QShowEvent* event) override;

private:
  void createGui();
  void connectObservers();
  void requestSyncFromTools();
  void syncFromTools();
  void toggleToolSlot(ToolSlot slot);
};

class GeometryToolsDockWidget : public QDockWidget
{
  Q_OBJECT
private:
  bool m_suppressCloseSignal = false;
  bool m_openedManuallyByUser = false;

public:
  explicit GeometryToolsDockWidget(QWidget* parent = nullptr);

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
