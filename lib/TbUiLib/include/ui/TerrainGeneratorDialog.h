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

class QWidget;

namespace tb::mdl
{
class Map;
}

namespace tb::ui
{

/**
 * WP3.8: the terrain generator dialog (M3.2a Generate and LF1/LF2's GenerateField on
 * world-lattice integers): a rectangle of world tiles, RB's flat and noise or a landform
 * preset with its sliders, the readout and a shaded preview of exactly what OK adds;
 * empty positions only, one undo step.
 */
void showTerrainGeneratorDialog(QWidget* parent, mdl::Map& map);

} // namespace tb::ui
