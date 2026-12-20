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
#include "mdl/BrushSculpt.h"

#include <array>

class QButtonGroup;
class QCheckBox;
class QCloseEvent;
class QComboBox;
class QDoubleSpinBox;
class QKeyEvent;
class QLabel;
class QSlider;
class QToolButton;

namespace tb::ui
{
class ElidedLabel;
class MapDocument;
class SculptPaintTool;

class SculptPaintPalette : public QWidget
{
  Q_OBJECT
private:
  MapDocument& m_document;
  SculptPaintTool& m_tool;

  QButtonGroup* m_opGroup = nullptr;
  std::array<QToolButton*, 8> m_opButtons{};
  QCheckBox* m_alsoPaintCheck = nullptr;

  QLabel* m_materialSwatch = nullptr;
  ElidedLabel* m_materialLabel = nullptr;

  QSlider* m_sizeSlider = nullptr;
  QDoubleSpinBox* m_sizeSpin = nullptr;
  QLabel* m_falloffLabel = nullptr;

  QSlider* m_intensitySlider = nullptr;
  QDoubleSpinBox* m_intensitySpin = nullptr;

  QSlider* m_shapeSlider = nullptr;
  QComboBox* m_shapeCombo = nullptr;
  QToolButton* m_snapToGridButton = nullptr;
  QToolButton* m_snapNowButton = nullptr;

  NotifierConnection m_notifierConnection;

public:
  SculptPaintPalette(
    MapDocument& document, SculptPaintTool& tool, QWidget* parent = nullptr);

  mdl::SculptOperation selectedOperation() const;
  mdl::SculptShape selectedShape() const;
  double selectedSize() const;
  double selectedIntensity() const;
  bool snapToGridChecked() const;
  bool alsoPaintChecked() const;

  bool handleShortcutKey(int key);

signals:
  void requestMapViewFocus();

private:
  void createGui();
  void connectObservers();
  void syncFromTool();
  void updateMaterialIndicator();
};

class SculptPaintDockWidget : public QDockWidget
{
  Q_OBJECT
private:
  bool m_suppressCloseSignal = false;
  bool m_openedManuallyByUser = false;

public:
  explicit SculptPaintDockWidget(QWidget* parent = nullptr);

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
