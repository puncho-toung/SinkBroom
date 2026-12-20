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
#include "ui/AssemblePatchTool.h"

#include <array>

class QCheckBox;
class QCloseEvent;
class QComboBox;
class QDoubleSpinBox;
class QPushButton;
class QSpinBox;
class QStackedWidget;
class QToolButton;

namespace tb::ui
{
class MapDocument;

/**
 * Floating/dockable widget for the Bezier Patch Tool:
 * Supports switching between Freeform drawing, curved Sheet, and native Bezier patch
 * primitives, configuring patch control-point grid dimensions & shape parameters, and
 * converting/reshaping selected brushes into separable Bezier patch faces.
 */
class PatchToolPalette : public QWidget
{
  Q_OBJECT
private:
  MapDocument& m_document;
  AssemblePatchTool& m_tool;

  std::array<QToolButton*, 10> m_shapeButtons{};
  QSpinBox* m_rowsSpin = nullptr;
  QSpinBox* m_colsSpin = nullptr;
  QStackedWidget* m_paramStack = nullptr;
  QPushButton* m_createFlatBtn = nullptr;

  QComboBox* m_sheetAxisCombo = nullptr;
  QComboBox* m_cylAxisCombo = nullptr;
  QCheckBox* m_cylHollowCheck = nullptr;
  QDoubleSpinBox* m_cylThicknessSpin = nullptr;
  QComboBox* m_coneAxisCombo = nullptr;
  QComboBox* m_archAxisCombo = nullptr;
  QDoubleSpinBox* m_archThicknessSpin = nullptr;
  QCheckBox* m_archSpandrelCheck = nullptr;
  QDoubleSpinBox* m_stairStepHeightSpin = nullptr;
  QComboBox* m_stairDirCombo = nullptr;
  QComboBox* m_stairStyleCombo = nullptr;
  QComboBox* m_uvSphereAxisCombo = nullptr;
  QSpinBox* m_icoAccuracySpin = nullptr;

  QCheckBox* m_groupCheck = nullptr;
  QPushButton* m_applyButton = nullptr;
  QPushButton* m_convertMergeButton = nullptr;

  NotifierConnection m_notifierConnection;

public:
  PatchToolPalette(
    MapDocument& document, AssemblePatchTool& tool, QWidget* parent = nullptr);

  QToolButton* shapeButton(PatchShapeKind kind) const;
  QPushButton* applyButton() const;
  QPushButton* createFlatButton() const;
  QCheckBox* groupCheckBox() const;
  int currentPageIndex() const;

signals:
  void requestMapViewFocus();

private:
  void createGui();
  void connectObservers();
  void syncFromTool();
};

class PatchToolDockWidget : public QDockWidget
{
  Q_OBJECT
private:
  bool m_suppressCloseSignal = false;
  bool m_openedManuallyByUser = false;

public:
  explicit PatchToolDockWidget(QWidget* parent = nullptr);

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
