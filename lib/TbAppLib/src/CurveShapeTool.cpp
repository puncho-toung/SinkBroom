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

#include "ui/CurveShapeTool.h"

#include "base/Error.h" // IWYU pragma: keep
#include "base/PreferenceManager.h"
#include "gl/MaterialManager.h"
#include "mdl/Brush.h"
#include "mdl/BrushBuilder.h"
#include "mdl/BrushFace.h"
#include "mdl/BrushNode.h"
#include "mdl/GameConfig.h"
#include "mdl/GameInfo.h"
#include "mdl/Grid.h"
#include "mdl/Map.h"
#include "mdl/WorldNode.h"
#include "prefs/Preferences.h"
#include "ui/MapDocument.h"

#include "kd/result.h"

#include "vm/intersection.h"
#include "vm/vec.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <memory>
#include <utility>

namespace tb::ui
{
namespace
{

constexpr double EpsDistance = 1e-6;
constexpr double EpsHeight = 1e-4;
constexpr double MinExtrudeHeight = 0.25;
constexpr double MinWidth = 1.0;
constexpr double MaxWidth = 4096.0;
constexpr size_t MinFacesPer90 = 1u;
constexpr size_t MaxFacesPer90 = 16u;

bool convexCcwContains(const std::vector<vm::vec2d>& poly, const vm::vec2d& pt)
{
  const size_t n = poly.size();
  if (n < 3u)
  {
    return false;
  }

  for (size_t i = 0u; i < n; ++i)
  {
    const auto& a = poly[i];
    const auto& b = poly[(i + 1u) % n];
    const auto edge = b - a;
    const auto rel = pt - a;
    if (edge.x() * rel.y() - edge.y() * rel.x() < -1e-4)
    {
      return false;
    }
  }
  return true;
}

} // namespace

CurveShapeTool::CurveShapeTool(MapDocument& document)
  : CreateBrushesToolBase{false, document}
{
  m_notifierConnection += m_document.gridDidChangeNotifier.connect([this]() {
    if (!m_points.empty())
    {
      rebuildGeometryAndPreview();
      refreshViews();
    }
  });
  m_notifierConnection +=
    m_document.currentMaterialNameDidChangeNotifier.connect([this]() {
      if (hasBrushes() || isExtruded())
      {
        rebuildPreviewBrushesOnly();
        refreshViews();
      }
    });
  m_notifierConnection += m_document.materialCollectionsWillChangeNotifier.connect(
    [this]() { clearBrushes(); });
  m_notifierConnection += m_document.materialCollectionsDidChangeNotifier.connect([this]() {
    if (isExtruded())
    {
      rebuildPreviewBrushesOnly();
      refreshViews();
    }
  });
}

CurveShapeTool::~CurveShapeTool()
{
  toolWillBeDestroyedNotifier();
}

MapDocument& CurveShapeTool::document()
{
  return m_document;
}

const MapDocument& CurveShapeTool::document() const
{
  return m_document;
}

const CurveShapeParameters& CurveShapeTool::parameters() const
{
  return m_params;
}

void CurveShapeTool::setWidth(const double width)
{
  const double clamped = std::clamp(width, MinWidth, MaxWidth);
  if (std::abs(m_params.width - clamped) <= 1e-6)
  {
    return;
  }

  m_params.width = clamped;
  rebuildGeometryAndPreview();
  parametersDidChangeNotifier();
  refreshViews();
}

void CurveShapeTool::setCornerStyle(const CurveCornerStyle style)
{
  if (m_params.cornerStyle == style)
  {
    return;
  }

  m_params.cornerStyle = style;
  rebuildGeometryAndPreview();
  parametersDidChangeNotifier();
  refreshViews();
}

void CurveShapeTool::setFacesPer90(const size_t facesPer90)
{
  const size_t clamped = std::clamp(facesPer90, MinFacesPer90, MaxFacesPer90);
  if (m_params.facesPer90 == clamped)
  {
    return;
  }

  m_params.facesPer90 = clamped;
  rebuildGeometryAndPreview();
  parametersDidChangeNotifier();
  refreshViews();
}

const std::vector<vm::vec3d>& CurveShapeTool::points() const
{
  return m_points;
}

bool CurveShapeTool::closed() const
{
  return m_closed;
}

const std::optional<vm::plane3d>& CurveShapeTool::plane() const
{
  return m_plane;
}

double CurveShapeTool::extrudeHeight() const
{
  return m_extrudeHeight;
}

bool CurveShapeTool::isExtruded() const
{
  return std::abs(m_extrudeHeight) >= MinExtrudeHeight;
}

const CurveBandGeometry& CurveShapeTool::bandGeometry() const
{
  return m_band;
}

size_t CurveShapeTool::builtBrushCount() const
{
  return m_builtBrushCount;
}

size_t CurveShapeTool::skippedBrushCount() const
{
  return m_skippedBrushCount;
}

bool CurveShapeTool::needsExtrudeHint() const
{
  return m_needsExtrudeHint;
}

bool CurveShapeTool::farClickHint() const
{
  return m_farClickHint;
}

void CurveShapeTool::setFarClickHint(const bool hint)
{
  if (m_farClickHint == hint)
  {
    return;
  }

  m_farClickHint = hint;
  refreshViews();
}

bool CurveShapeTool::addPoint(const vm::vec3d& point, const vm::plane3d& plane)
{
  if (m_closed)
  {
    return false;
  }

  if (
    !m_points.empty()
    && vm::squared_distance(m_points.back(), point) < EpsDistance * EpsDistance)
  {
    return false;
  }

  auto prev = currentSnapshot();
  if (!m_plane)
  {
    m_plane = plane;
  }
  const auto coplanarPoint = m_plane->project_point(point);
  m_points.push_back(coplanarPoint);
  m_needsExtrudeHint = false;
  m_farClickHint = false;

  pushUndoState(std::move(prev), "Add Curve Point");
  rebuildGeometryAndPreview();
  refreshViews();
  return true;
}

bool CurveShapeTool::closeCurve()
{
  if (m_closed || m_points.size() < 3u)
  {
    return false;
  }

  auto prev = currentSnapshot();
  m_closed = true;
  m_needsExtrudeHint = false;
  m_farClickHint = false;

  pushUndoState(std::move(prev), "Close Curve");
  rebuildGeometryAndPreview();
  refreshViews();
  return true;
}

bool CurveShapeTool::resetExtrudeHeight()
{
  if (!isExtruded() && !hasBrushes())
  {
    return false;
  }

  auto prev = currentSnapshot();
  m_extrudeHeight = 0.0;
  m_needsExtrudeHint = false;
  m_farClickHint = false;

  pushUndoState(std::move(prev), "Reset Curve Extrusion");
  rebuildPreviewBrushesOnly();
  refreshViews();
  return true;
}

bool CurveShapeTool::removeLastPoint()
{
  if (m_closed)
  {
    auto prev = currentSnapshot();
    m_closed = false;
    m_needsExtrudeHint = false;
    m_farClickHint = false;

    pushUndoState(std::move(prev), "Open Curve");
    rebuildGeometryAndPreview();
    refreshViews();
    return true;
  }

  if (m_points.empty())
  {
    return false;
  }

  auto prev = currentSnapshot();
  m_points.pop_back();
  if (m_points.empty())
  {
    m_plane.reset();
    m_extrudeHeight = 0.0;
  }
  m_needsExtrudeHint = false;
  m_farClickHint = false;

  pushUndoState(std::move(prev), "Remove Curve Point");
  rebuildGeometryAndPreview();
  refreshViews();
  return true;
}

void CurveShapeTool::clearCurve()
{
  if (
    m_points.empty() && !m_closed && !m_plane && std::abs(m_extrudeHeight) <= EpsHeight
    && !hasBrushes() && !m_farClickHint)
  {
    return;
  }

  auto prev = currentSnapshot();
  m_points.clear();
  m_closed = false;
  m_plane.reset();
  m_extrudeHeight = 0.0;
  m_band = CurveBandGeometry{};
  m_builtBrushCount = 0u;
  m_skippedBrushCount = 0u;
  m_needsExtrudeHint = false;
  m_farClickHint = false;
  clearBrushes();

  pushUndoState(std::move(prev), "Clear Curve");
  refreshViews();
}

void CurveShapeTool::setExtrudeHeightPreview(const double height)
{
  if (std::abs(m_extrudeHeight - height) <= 1e-6)
  {
    return;
  }

  m_extrudeHeight = height;
  if (isExtruded())
  {
    m_needsExtrudeHint = false;
  }
  rebuildPreviewBrushesOnly();
  refreshViews();
}

void CurveShapeTool::commitExtrudeHeight(
  const double previousHeight, const double newHeight)
{
  const double effectiveHeight =
    (std::abs(newHeight) >= MinExtrudeHeight) ? newHeight : 0.0;
  const double effectivePrev =
    (std::abs(previousHeight) >= MinExtrudeHeight) ? previousHeight : 0.0;

  m_extrudeHeight = effectiveHeight;
  if (isExtruded())
  {
    m_needsExtrudeHint = false;
  }
  rebuildPreviewBrushesOnly();

  if (std::abs(effectivePrev - effectiveHeight) > 1e-6)
  {
    auto prev = currentSnapshot();
    prev.extrudeHeight = effectivePrev;
    pushUndoState(std::move(prev), "Extrude Curve");
  }
  refreshViews();
}

std::optional<vm::vec3d> CurveShapeTool::pickFlatBand(const vm::ray3d& ray) const
{
  if (!m_plane || m_band.polygons2D.empty())
  {
    return std::nullopt;
  }

  double bestDist = std::numeric_limits<double>::max();
  std::optional<vm::vec3d> bestHit;

  const auto testPlane = [&](const vm::plane3d& testPl) {
    if (const auto t = vm::intersect_ray_plane(ray, testPl))
    {
      if (*t < bestDist)
      {
        const auto hitPt = vm::point_at_distance(ray, *t);
        const auto hit2D = m_band.frame.to2D(hitPt);
        for (const auto& poly : m_band.polygons2D)
        {
          if (convexCcwContains(poly, hit2D))
          {
            bestDist = *t;
            bestHit = hitPt;
            break;
          }
        }
      }
    }
  };

  testPlane(m_band.frame.plane);
  if (isExtruded())
  {
    const auto capOrigin = m_band.frame.origin + m_extrudeHeight * m_band.frame.normal;
    testPlane(vm::plane3d{capOrigin, m_band.frame.normal});

    const double hMin = std::min(0.0, m_extrudeHeight);
    const double hMax = std::max(0.0, m_extrudeHeight);
    const auto testTriangle =
      [&](const vm::vec3d& p0, const vm::vec3d& p1, const vm::vec3d& p2) {
        if (const auto t = vm::intersect_ray_triangle(ray, p0, p1, p2))
        {
          const double dist = std::max(0.0, *t);
          if (dist < bestDist)
          {
            bestDist = dist;
            bestHit = vm::point_at_distance(ray, dist);
          }
        }
      };

    for (const auto& poly : m_band.polygons2D)
    {
      const size_t n = poly.size();
      if (n < 3u)
      {
        continue;
      }
      for (size_t i = 0u; i < n; ++i)
      {
        const auto& pA = poly[i];
        const auto& pB = poly[(i + 1u) % n];
        const auto a0 = m_band.frame.to3D(pA, hMin);
        const auto b0 = m_band.frame.to3D(pB, hMin);
        const auto b1 = m_band.frame.to3D(pB, hMax);
        const auto a1 = m_band.frame.to3D(pA, hMax);
        testTriangle(a0, b0, b1);
        testTriangle(a0, b1, a1);
      }
    }
  }

  return bestHit;
}

std::optional<std::string> CurveShapeTool::groupNameForCreatedBrushes() const
{
  return pref(Preferences::GroupBrushesCreatedByShapeTool)
           ? std::optional<std::string>{"Curve"}
           : std::nullopt;
}

bool CurveShapeTool::commitBrushes()
{
  if (!hasBrushes())
  {
    if (m_points.size() >= 2u && !isExtruded())
    {
      m_needsExtrudeHint = true;
      refreshViews();
    }
    return false;
  }

  createBrushes(groupNameForCreatedBrushes());
  return true;
}

bool CurveShapeTool::canUndo() const
{
  return !m_undoStack.empty();
}

bool CurveShapeTool::canRedo() const
{
  return !m_redoStack.empty();
}

const std::string* CurveShapeTool::undoName() const
{
  return m_undoStack.empty() ? nullptr : &m_undoStack.back().name;
}

const std::string* CurveShapeTool::redoName() const
{
  return m_redoStack.empty() ? nullptr : &m_redoStack.back().name;
}

bool CurveShapeTool::undo()
{
  if (m_undoStack.empty())
  {
    return false;
  }

  auto entry = std::move(m_undoStack.back());
  m_undoStack.pop_back();
  m_redoStack.push_back(HistoryEntry{entry.name, currentSnapshot()});

  applySnapshot(entry.state);
  refreshViews();
  undoStateDidChangeNotifier();
  return true;
}

bool CurveShapeTool::redo()
{
  if (m_redoStack.empty())
  {
    return false;
  }

  auto entry = std::move(m_redoStack.back());
  m_redoStack.pop_back();
  m_undoStack.push_back(HistoryEntry{entry.name, currentSnapshot()});

  applySnapshot(entry.state);
  refreshViews();
  undoStateDidChangeNotifier();
  return true;
}

void CurveShapeTool::clearHistory()
{
  const bool hadHistory = !m_undoStack.empty() || !m_redoStack.empty();
  m_undoStack.clear();
  m_redoStack.clear();
  if (hadHistory)
  {
    undoStateDidChangeNotifier();
  }
}

void CurveShapeTool::clearRedoHistory()
{
  if (!m_redoStack.empty())
  {
    m_redoStack.clear();
    undoStateDidChangeNotifier();
  }
}

CurveShapeTool::StateSnapshot CurveShapeTool::currentSnapshot() const
{
  return StateSnapshot{m_points, m_closed, m_plane, m_extrudeHeight};
}

void CurveShapeTool::applySnapshot(const StateSnapshot& snapshot)
{
  m_points = snapshot.points;
  m_closed = snapshot.closed;
  m_plane = snapshot.plane;
  m_extrudeHeight = snapshot.extrudeHeight;
  m_needsExtrudeHint = false;
  m_farClickHint = false;
  rebuildGeometryAndPreview();
}

void CurveShapeTool::pushUndoState(StateSnapshot previousState, std::string actionName)
{
  m_undoStack.push_back(HistoryEntry{std::move(actionName), std::move(previousState)});
  m_redoStack.clear();
  undoStateDidChangeNotifier();
}

void CurveShapeTool::rebuildGeometryAndPreview()
{
  if (!m_plane || m_points.size() < 2u)
  {
    m_band = CurveBandGeometry{};
    m_builtBrushCount = 0u;
    m_skippedBrushCount = 0u;
    clearBrushes();
    return;
  }

  m_band = buildCurveBandGeometry(m_points, m_closed, *m_plane, m_params, grid());
  rebuildPreviewBrushesOnly();
}

void CurveShapeTool::rebuildPreviewBrushesOnly()
{
  m_builtBrushCount = 0u;
  m_skippedBrushCount = 0u;

  if (!m_plane || m_band.polygons2D.empty() || !isExtruded())
  {
    clearBrushes();
    return;
  }

  auto& map = m_document.map();
  const auto builder = mdl::BrushBuilder{
    map.worldNode().mapFormat(),
    map.worldBounds(),
    map.gameInfo().gameConfig.faceAttribsConfig.defaultUvAttributes,
    map.gameInfo().gameConfig.faceAttribsConfig.defaultSurfaceAttributes};

  const double hMin = std::min(0.0, m_extrudeHeight);
  const double hMax = std::max(0.0, m_extrudeHeight);
  const auto& materialName = map.currentMaterialName();
  auto* material = map.materialManager().material(materialName);

  auto brushNodes = std::vector<std::unique_ptr<mdl::BrushNode>>{};
  brushNodes.reserve(m_band.polygons2D.size());

  for (const auto& poly2D : m_band.polygons2D)
  {
    if (!isConvexCcwPolygon(poly2D))
    {
      ++m_skippedBrushCount;
      continue;
    }

    auto pts = std::vector<vm::vec3d>{};
    pts.reserve(poly2D.size() * 2u);
    for (const auto& p2 : poly2D)
    {
      pts.push_back(m_band.frame.to3D(p2, hMin));
      pts.push_back(m_band.frame.to3D(p2, hMax));
    }

    builder.createBrush(pts, materialName)
      | kdl::transform([&](auto brush) {
          if (material != nullptr)
          {
            for (auto& face : brush.faces())
            {
              face.setMaterial(material);
            }
          }
          brushNodes.push_back(std::make_unique<mdl::BrushNode>(std::move(brush)));
        })
      | kdl::transform_error([&](const auto&) { ++m_skippedBrushCount; });
  }

  m_builtBrushCount = brushNodes.size();
  if (brushNodes.empty())
  {
    clearBrushes();
  }
  else
  {
    updateBrushes(std::move(brushNodes));
  }
}

void CurveShapeTool::resetAllState()
{
  m_points.clear();
  m_closed = false;
  m_plane.reset();
  m_extrudeHeight = 0.0;
  m_band = CurveBandGeometry{};
  m_builtBrushCount = 0u;
  m_skippedBrushCount = 0u;
  m_needsExtrudeHint = false;
  m_farClickHint = false;
  clearBrushes();
  clearHistory();
  refreshViews();
}

bool CurveShapeTool::doActivate()
{
  resetAllState();
  return true;
}

bool CurveShapeTool::doDeactivate()
{
  resetAllState();
  return true;
}

void CurveShapeTool::doBrushesWereCreated()
{
  resetAllState();
}

} // namespace tb::ui
