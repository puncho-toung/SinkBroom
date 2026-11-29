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

class QCheckBox;
class QComboBox;
class QLineEdit;
class QSpinBox;

namespace tb::mdl
{
class Map;
}

namespace tb::ui
{
class TerrainSculptTool;

/** The terrain sculpt tool's page (Phase 2C, WP3.6/3.7): mode, radius, amount, falloff, stamp, material. */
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

public:
  explicit TerrainSculptToolPage(TerrainSculptTool& tool, QWidget* parent = nullptr);

private:
  void createGui();
};

/**
 * WP3.8: the terrain generator dialog (RB's settings over M3.2a Generate on world-lattice
 * integers): a rectangle of world tiles, flat or noise; empty positions only, one undo step.
 */
void showTerrainGeneratorDialog(QWidget* parent, mdl::Map& map);

} // namespace tb::ui
