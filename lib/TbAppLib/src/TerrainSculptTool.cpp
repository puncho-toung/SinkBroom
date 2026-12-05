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
#include "mdl/TerrainStrokeCommand.h"
#include "ui/MapDocument.h"

#include "vm/vec.h"

#include <algorithm>
#include <limits>

namespace tb::ui
{

TerrainSculptTool::TerrainSculptTool(MapDocument& document)
  : Tool{false}
  , m_document{document}
{
  // LF3: each preset starts at its own sliders (the tunnel's radius and height at 240 /
  // 160)
  for (uint8_t preset = 0; preset < terrainedit::PATH_PRESETS; ++preset)
  {
    m_pathSettings[preset] = terrainedit::PathDefaults(preset);
  }
  m_notifierConnection += m_document.documentDidChangeNotifier.connect(
    this, &TerrainSculptTool::documentChanged);
  m_notifierConnection += m_document.documentWasLoadedNotifier.connect(
    this, &TerrainSculptTool::documentLoaded);
  m_notifierConnection +=
    m_document.commandDoneNotifier.connect(this, &TerrainSculptTool::commandDone);
  m_notifierConnection +=
    m_document.commandUndoneNotifier.connect(this, &TerrainSculptTool::commandUndone);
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

const std::vector<vm::vec3d>& TerrainSculptTool::pathPoints() const
{
  return m_pathPoints;
}

void TerrainSculptTool::addPathPoint(const vm::vec3d& point)
{
  if (m_pathPoints.size() >= terrainedit::PATH_MAX_POINTS)
  {
    m_document.logger().info() << "Terrain path: at most " << terrainedit::PATH_MAX_POINTS
                               << " points";
    return;
  }
  m_pathPoints.push_back(point);
  m_restoredStroke.reset();
  pathChanged();
}

void TerrainSculptTool::insertPathPoint(const vm::vec3d& point)
{
  if (m_pathPoints.size() < 2 || m_pathPoints.size() >= terrainedit::PATH_MAX_POINTS)
  {
    addPathPoint(point);
    return;
  }
  // the segment nearest the point in plan
  auto best = size_t(0);
  auto bestDistance = std::numeric_limits<double>::max();
  for (size_t i = 0; i + 1 < m_pathPoints.size(); ++i)
  {
    const auto a = vm::vec2d{m_pathPoints[i].x(), m_pathPoints[i].y()};
    const auto b = vm::vec2d{m_pathPoints[i + 1].x(), m_pathPoints[i + 1].y()};
    const auto p = vm::vec2d{point.x(), point.y()};
    const auto length2 = vm::squared_length(b - a);
    const auto t =
      length2 > 0.0 ? std::clamp(vm::dot(p - a, b - a) / length2, 0.0, 1.0) : 0.0;
    const auto distance = vm::squared_length(a + (b - a) * t - p);
    if (distance < bestDistance)
    {
      bestDistance = distance;
      best = i;
    }
  }
  m_pathPoints.insert(m_pathPoints.begin() + std::ptrdiff_t(best + 1), point);
  m_restoredStroke.reset();
  pathChanged();
}

void TerrainSculptTool::movePathPoint(const size_t index, const vm::vec3d& point)
{
  if (index < m_pathPoints.size())
  {
    m_pathPoints[index] = point;
    m_restoredStroke.reset();
    pathChanged();
  }
}

void TerrainSculptTool::removeLastPathPoint()
{
  if (!m_pathPoints.empty())
  {
    m_pathPoints.pop_back();
    m_restoredStroke.reset();
    pathChanged();
  }
}

void TerrainSculptTool::clearPath()
{
  if (!m_pathPoints.empty())
  {
    m_pathPoints.clear();
    m_restoredStroke.reset();
    pathChanged();
  }
}

uint8_t TerrainSculptTool::pathPreset() const
{
  return m_pathPreset;
}

void TerrainSculptTool::setPathPreset(const uint8_t preset)
{
  if (preset < terrainedit::PATH_PRESETS && preset != m_pathPreset)
  {
    m_pathPreset = preset;
    m_restoredStroke.reset();
    pathChanged();
  }
}

const terrainedit::PathSettings& TerrainSculptTool::pathSettings() const
{
  return m_pathSettings[m_pathPreset];
}

void TerrainSculptTool::setPathSettings(const terrainedit::PathSettings& settings)
{
  auto clamped = settings;
  clamped.preset = m_pathPreset;
  terrainedit::ClampPathSettings(&clamped);
  m_pathSettings[m_pathPreset] = clamped;
  m_restoredStroke.reset();
  pathChanged();
}

const terrainedit::PathReadout& TerrainSculptTool::pathReadout() const
{
  if (!m_pathReadout)
  {
    if (m_pathPoints.size() < 2)
    {
      m_pathReadout = terrainedit::PathReadout{};
      m_pathReadout->why = "click two points or more on the terrain";
    }
    else
    {
      m_pathReadout = mdl::terrainPathReadout(
        m_document.map(), mdl::TerrainPathDab{m_pathPoints, pathSettings(), m_material});
    }
  }
  return *m_pathReadout;
}

bool TerrainSculptTool::applyPath()
{
  if (m_stroke || m_pathPoints.size() < 2)
  {
    if (!m_stroke)
    {
      m_document.logger().info()
        << "Terrain path: click two points or more on the terrain";
    }
    return false;
  }
  // one stroke, one undo step; no AutoFit at its commit: the fit would move the floor and
  // the roof by up to tau after the readout promised them (measured: plan-B/check,
  // autofit row)
  auto stroke = mdl::TerrainStroke{m_document.map(), "Terrain Path"};
  auto readout = terrainedit::PathReadout{};
  const auto result =
    stroke.path(mdl::TerrainPathDab{m_pathPoints, pathSettings(), m_material}, &readout);
  m_pathReadout = readout;
  if (result.outcome == terrainedit::REFUSED)
  {
    stroke.cancel();
    m_document.logger().info() << "Terrain path refused: " << result.message;
    pathDidChangeNotifier();
    refreshViews();
    return false;
  }
  stroke.commit(false);
  const auto& stats = stroke.dabStats();
  m_document.logger().info() << "Terrain path: "
                             << terrainedit::PathPresetWord(m_pathPreset) << " applied, "
                             << result.tilesChanged << " of " << stats.tiles
                             << " tiles changed"
                             << (result.outcome == terrainedit::APPROXIMATED
                                   ? "; where the cut crosses the terrain's top or "
                                     "bottom inside a triangle, it follows the "
                                     "triangle's corners there ("
                                       + result.message + ")"
                                   : std::string{});
  m_document.logger().debug() << "Terrain path: kernels " << stats.kernel << " ms, gate "
                              << stats.gate << " ms, pack " << stats.pack << " ms";
  m_appliedPaths.push_back(AppliedPath{stroke.strokeId(), m_pathPoints, pathSettings()});
  if (m_appliedPaths.size() > 64)
  {
    m_appliedPaths.erase(m_appliedPaths.begin());
  }
  m_pathPoints.clear();
  m_restoredStroke.reset();
  pathChanged();
  return true;
}

void TerrainSculptTool::pathChanged()
{
  m_pathReadout.reset();
  pathDidChangeNotifier();
  refreshViews();
}

void TerrainSculptTool::documentChanged()
{
  // the terrain under the path may have changed: the readout is built again on its next
  // use
  m_pathReadout.reset();
}

void TerrainSculptTool::documentLoaded()
{
  // a new or reloaded document: the points and the applied paths belonged to the old one
  m_pathPoints.clear();
  m_appliedPaths.clear();
  m_restoredStroke.reset();
  pathChanged();
}

void TerrainSculptTool::commandDone(mdl::Command& command)
{
  // a redo of an applied path that an undo had brought back: it is applied again, so it
  // leaves the tool (unless it was edited since)
  const auto* stroke = dynamic_cast<const mdl::TerrainStrokeCommand*>(&command);
  if (stroke && m_restoredStroke && *m_restoredStroke == stroke->strokeId())
  {
    m_pathPoints.clear();
    m_restoredStroke.reset();
    pathChanged();
  }
}

void TerrainSculptTool::commandUndone(mdl::UndoableCommand& command)
{
  // an undo of an applied path brings its points and sliders back for editing, when no
  // other path is being edited
  const auto* stroke = dynamic_cast<const mdl::TerrainStrokeCommand*>(&command);
  if (!stroke)
  {
    return;
  }
  const auto applied = std::ranges::find_if(m_appliedPaths, [&](const auto& path) {
    return path.strokeId == stroke->strokeId();
  });
  if (applied == m_appliedPaths.end())
  {
    return;
  }
  if (!m_pathPoints.empty())
  {
    m_document.logger().info() << "Terrain path: the undone path is not brought back "
                                  "while another is being edited";
    return;
  }
  m_pathPoints = applied->points;
  m_pathPreset = applied->settings.preset;
  m_pathSettings[m_pathPreset] = applied->settings;
  m_restoredStroke = applied->strokeId;
  pathChanged();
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
