/*
 Copyright (C) 2026 NecroGame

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

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QSpinBox;

namespace tb::mdl
{
class Map;
}

namespace tb::ui
{
class SliderWithLabel;
class TerrainSculptTool;

/**
 * The terrain sculpt tool's page (Phase 2C, WP3.6/3.7): mode, radius, amount, falloff,
 * stamp, material. LF3: in the path mode the path's preset, sliders (3.1 ruling 9), Apply
 * and Clear instead of the dab's controls.
 */
class TerrainSculptToolPage : public QWidget
{
  Q_OBJECT
private:
  TerrainSculptTool& m_tool;
  QComboBox* m_mode = nullptr;
  QSpinBox* m_radius = nullptr;
  QSpinBox* m_amount = nullptr;
  QComboBox* m_falloff = nullptr;
  QSpinBox* m_stampHeight = nullptr;
  QCheckBox* m_stampBox = nullptr;
  QLineEdit* m_material = nullptr;

  // LF3
  QWidget* m_sculptControls = nullptr;
  QWidget* m_pathControls = nullptr;
  QLabel* m_pathNote = nullptr; // fix round 2: why Depth changes nothing
  QComboBox* m_pathPreset = nullptr;
  SliderWithLabel* m_pathWidth = nullptr;
  SliderWithLabel* m_pathDepth = nullptr;
  SliderWithLabel* m_pathRoof = nullptr;
  SliderWithLabel* m_pathTalus = nullptr;
  SliderWithLabel* m_pathWander = nullptr;
  SliderWithLabel* m_pathMinRoof = nullptr;
  SliderWithLabel* m_pathVary = nullptr;
  QCheckBox* m_pathArch = nullptr;
  QCheckBox* m_pathEnds = nullptr;
  QCheckBox* m_pathLevel = nullptr; // fix round 2: a canyon's level floor
  QWidget* m_pathDepthBox = nullptr;
  QWidget* m_pathRoofBox = nullptr;
  QWidget* m_pathMinRoofBox = nullptr;
  QWidget* m_pathVaryBox = nullptr;
  bool m_updatingPath = false;
  NotifierConnection m_notifierConnection;

public:
  explicit TerrainSculptToolPage(TerrainSculptTool& tool, QWidget* parent = nullptr);

private:
  void createGui();
  void createPathControls();
  void showModeControls();
  void pathDidChange();
  void pathControlChanged();
};

} // namespace tb::ui
