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

#include "ui/TerrainSculptTool.h"

#include "base/Logger.h"
#include "mdl/Map.h"
#include "mdl/Terrain.h"
#include "mdl/TerrainNode.h"
#include "ui/MapDocument.h"

#include "vm/vec.h"

#include <algorithm>

namespace tb::ui
{

TerrainSculptTool::TerrainSculptTool(MapDocument& document)
  : Tool{false}
  , m_document{document}
{
}

TerrainSculptTool::~TerrainSculptTool() = default;

TerrainSculptTool::Mode TerrainSculptTool::mode() const
{
  return m_mode;
}

void TerrainSculptTool::setMode(const Mode mode)
{
  m_mode = mode;
}

int32_t TerrainSculptTool::radius() const
{
  return m_radius;
}

void TerrainSculptTool::setRadius(const int32_t radius)
{
  m_radius = std::clamp(radius, 16, 4096);
}

int32_t TerrainSculptTool::amount() const
{
  return m_amount;
}

void TerrainSculptTool::setAmount(const int32_t amount)
{
  m_amount = std::clamp(amount, 1, 256);
}

uint8_t TerrainSculptTool::falloff() const
{
  return m_falloff;
}

void TerrainSculptTool::setFalloff(const uint8_t falloff)
{
  m_falloff = std::min(falloff, uint8_t(2));
}

int32_t TerrainSculptTool::stampHeight() const
{
  return m_stampHeight;
}

void TerrainSculptTool::setStampHeight(const int32_t height)
{
  m_stampHeight = std::clamp(height, 4, 4096);
}

bool TerrainSculptTool::stampBox() const
{
  return m_stampBox;
}

void TerrainSculptTool::setStampBox(const bool box)
{
  m_stampBox = box;
}

const std::string& TerrainSculptTool::material() const
{
  return m_material;
}

void TerrainSculptTool::setMaterial(std::string material)
{
  m_material = std::move(material);
}

mdl::TerrainDabKind TerrainSculptTool::modeKind() const
{
  switch (m_mode)
  {
  case Mode::Lower:
    return mdl::TerrainDabKind::Lower;
  case Mode::Smooth:
    return mdl::TerrainDabKind::Smooth;
  case Mode::Paint:
    return mdl::TerrainDabKind::Paint;
  case Mode::Fit:
    return mdl::TerrainDabKind::Fit;
  case Mode::Add:
    return mdl::TerrainDabKind::Add;
  case Mode::Carve:
    return mdl::TerrainDabKind::Carve;
  case Mode::Raise:
  default:
    return mdl::TerrainDabKind::Raise;
  }
}

bool TerrainSculptTool::strokeActive() const
{
  return m_stroke != nullptr;
}

void TerrainSculptTool::beginStroke()
{
  if (!m_stroke)
  {
    m_stroke = std::make_unique<mdl::TerrainStroke>(m_document.map());
    m_lastDab = std::nullopt;
    m_lockedReported.clear();
  }
}

void TerrainSculptTool::dab(
  const mdl::TerrainHit& hit, const vm::vec3d& point, const mdl::TerrainDabKind kind)
{
  if (!m_stroke || !hit.node || hit.role > 1)
  {
    return;
  }
  const auto centre = vm::vec2d{point.x(), point.y()};
  if (m_lastDab && vm::distance(*m_lastDab, centre) < double(m_radius) / 4.0)
  {
    return;
  }

  auto dab = mdl::TerrainDab{};
  dab.kind = kind;
  dab.tileId = hit.node->terrain().tileId();
  dab.spanId = hit.spanId;
  dab.role = hit.role;
  dab.center = centre;
  dab.radius = m_radius;
  dab.falloff = m_falloff;
  dab.material = m_material;
  dab.centerZ = point.z();
  dab.height = m_stampHeight;
  dab.box = m_stampBox;
  switch (kind)
  {
  case mdl::TerrainDabKind::Smooth:
    dab.amount = std::min(m_amount * 4096, 65536);
    break;
  case mdl::TerrainDabKind::Paint:
    dab.amount = m_amount * 8;
    dab.roleMask = m_material.empty() ? 0 : 1;
    break;
  case mdl::TerrainDabKind::Fit: {
    const auto fit =
      mdl::parseTerrainFit(hit.node->entity().property(mdl::Terrain::FitKey));
    dab.amount = fit >= 0 ? fit : 8;
    break;
  }
  default:
    dab.amount = m_amount;
    break;
  }

  m_lastResult = m_stroke->dab(dab);
  m_lastDab = centre;
  if (
    m_lastResult.outcome == 2 && m_lastResult.message.starts_with("locked ")
    && m_lastResult.message != m_lockedReported)
  {
    // review F5: said once a stroke, as the user sees the dab do nothing there
    m_lockedReported = m_lastResult.message;
    m_document.logger().info()
      << "Terrain: " << m_lastResult.message.substr(7)
      << " is locked or hidden and is never sculpted: a dab that would change it is refused";
  }
  else if (m_lastResult.outcome == 2 && !m_lastResult.message.empty())
  {
    m_document.logger().debug() << "Terrain dab refused: " << m_lastResult.message;
  }
  else if (
    m_lastResult.outcome == 1
    && (kind == mdl::TerrainDabKind::Add || kind == mdl::TerrainDabKind::Carve))
  {
    // SC3.5 asks before applying an approximated stamp; the prompt is not built yet, so the
    // approximation is applied and logged (undo takes it back)
    m_document.logger().info() << "Terrain stamp approximated: " << m_lastResult.message;
  }
}

void TerrainSculptTool::endStroke(const bool fit)
{
  if (m_stroke)
  {
    m_lastResult = m_stroke->commit(fit);
    const auto& stats = m_stroke->commitStats();
    if (stats.tiles > 0)
    {
      m_document.logger().debug()
        << "Terrain commit: " << stats.tiles << " tiles, AutoFit " << stats.fit << " ms, gate "
        << stats.gate << " ms, pack " << stats.pack << " ms";
    }
    if (!m_lastResult.message.empty())
    {
      m_document.logger().info() << "Terrain stroke: " << m_lastResult.message;
    }
    m_stroke.reset();
  }
}

void TerrainSculptTool::cancelStroke()
{
  if (m_stroke)
  {
    m_stroke->cancel();
    m_stroke.reset();
  }
}

const mdl::TerrainStrokeResult& TerrainSculptTool::lastResult() const
{
  return m_lastResult;
}

bool TerrainSculptTool::doActivate()
{
  return true;
}

bool TerrainSculptTool::doDeactivate()
{
  cancelStroke();
  return true;
}

} // namespace tb::ui
