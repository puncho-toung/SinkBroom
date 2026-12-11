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

#include "ui/HotspotUiUtils.h"

#include <cstring>

namespace tb::ui
{

QImage hotspotImgToQImage(const img::Image& img)
{
  if (
    img.width == 0u || img.height == 0u
    || img.pixels.size() != img.width * img.height * 4u)
  {
    return {};
  }
  auto qimg = QImage{
    static_cast<int>(img.width),
    static_cast<int>(img.height),
    QImage::Format_RGBA8888};
  for (size_t y = 0u; y < img.height; ++y)
  {
    std::memcpy(
      qimg.scanLine(static_cast<int>(y)),
      &img.pixels[y * img.width * 4u],
      img.width * 4u);
  }
  return qimg;
}

QPolygonF hotspotIslandToQPolygonF(
  const mdl::HotspotIsland& island,
  const std::function<QPointF(const QPointF&)>& toWidget)
{
  QPolygonF poly;
  const auto verts = island.effectivePolygon();
  poly.reserve(static_cast<int>(verts.size()));
  for (const auto& v : verts)
  {
    poly.append(toWidget(QPointF{static_cast<double>(v.x()), static_cast<double>(v.y())}));
  }
  return poly;
}

QPointF hotspotIslandVisualCenterTexel(const mdl::HotspotIsland& island)
{
  if (island.isPolygon())
  {
    const auto c = mdl::hotspotPolygonVisualCenter(island.vertices);
    return QPointF{c.x(), c.y()};
  }
  return QPointF{
    static_cast<double>(island.x) + static_cast<double>(island.width) * 0.5,
    static_cast<double>(island.y) + static_cast<double>(island.height) * 0.5};
}

void translateHotspotIsland(mdl::HotspotIsland& island, const int newX, const int newY)
{
  const int dx = newX - island.x;
  const int dy = newY - island.y;
  island.x = newX;
  island.y = newY;
  if (island.isPolygon())
  {
    for (auto& v : island.vertices)
    {
      v = vm::vec2i{v.x() + dx, v.y() + dy};
    }
    island.syncBoundsFromVertices();
  }
}

} // namespace tb::ui
