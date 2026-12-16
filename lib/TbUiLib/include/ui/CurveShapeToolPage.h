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

#pragma once

#include <QWidget>

#include "base/NotifierConnection.h"

#include <filesystem>

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QPushButton;
class QSpinBox;

namespace tb::ui
{
class CurveShapeTool;

class CurveShapeToolPage : public QWidget
{
  Q_OBJECT
private:
  CurveShapeTool* m_tool = nullptr;

  QDoubleSpinBox* m_widthSpin = nullptr;
  QComboBox* m_cornerStyleCombo = nullptr;
  QSpinBox* m_facesPer90Spin = nullptr;
  QComboBox* m_extrudeOrientationCombo = nullptr;
  QCheckBox* m_groupCheck = nullptr;
  QPushButton* m_clearButton = nullptr;

  NotifierConnection m_notifierConnection;

public:
  explicit CurveShapeToolPage(CurveShapeTool& tool, QWidget* parent = nullptr);

private:
  void createGui();
  void syncFromTool();
  void preferenceDidChange(const std::filesystem::path& path);
  void returnFocusToMapView();

  void widthChanged(double value);
  void cornerStyleChanged(int index);
  void facesPer90Changed(int value);
  void extrudeOrientationChanged(int index);
  void groupChanged(bool checked);
  void clearClicked();
};

} // namespace tb::ui
