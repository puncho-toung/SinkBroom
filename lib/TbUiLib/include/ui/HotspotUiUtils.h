/*
 Copyright (C) 2026 TrenchBroom contributors

 This file is part of TrenchBroom.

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

#include <QImage>
#include <QPointF>
#include <QPolygonF>

#include "img/Image.h"
#include "mdl/HotspotSheet.h"

#include <functional>

namespace tb::ui
{

/**
 * Converts an RGBA8888 `img::Image` into an owning `QImage`.
 */
QImage hotspotImgToQImage(const img::Image& img);

/**
 * Maps an island's boundary (polygonal or rectangular) into widget space via `toWidget`.
 */
QPolygonF hotspotIslandToQPolygonF(
  const mdl::HotspotIsland& island,
  const std::function<QPointF(const QPointF&)>& toWidget);

/**
 * Returns the visual anchor point of an island in sheet texel coordinates (guaranteed
 * inside the island even for concave polygons).
 */
QPointF hotspotIslandVisualCenterTexel(const mdl::HotspotIsland& island);

/**
 * Translates an island to `(newX, newY)`, shifting all polygon vertices in lockstep.
 */
void translateHotspotIsland(mdl::HotspotIsland& island, int newX, int newY);

} // namespace tb::ui
