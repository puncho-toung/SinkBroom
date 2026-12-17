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
#include "mdl/Selection.h"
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

std::optional<vm::vec3d> normalizeOptionalNormal(const std::optional<vm::vec3d>& normal)
{
  if (!normal)
  {
    return std::nullopt;
  }
  const double len = vm::length(*normal);
  if (len <= EpsDistance)
  {
    return std::nullopt;
  }
  return *normal / len;
}

bool snapshotsEqual(
  const CurveShapeTool::StateSnapshot& a, const CurveShapeTool::StateSnapshot& b)
{
  if (
    a.closed != b.closed || std::abs(a.extrudeHeight - b.extrudeHeight) > EpsDistance
    || a.plane.has_value() != b.plane.has_value() || a.points.size() != b.points.size()
    || a.pointNormals.size() != b.pointNormals.size()
    || a.pointSeamNormals.size() != b.pointSeamNormals.size())
  {
    return false;
  }

  if (a.plane && b.plane)
  {
    if (
      vm::squared_distance(a.plane->normal, b.plane->normal) > EpsDistance * EpsDistance
      || std::abs(a.plane->distance - b.plane->distance) > EpsDistance)
    {
      return false;
    }
  }

  for (size_t i = 0u; i < a.points.size(); ++i)
  {
    if (vm::squared_distance(a.points[i], b.points[i]) > EpsDistance * EpsDistance)
    {
      return false;
    }
  }
  for (size_t i = 0u; i < a.pointNormals.size(); ++i)
  {
    if (
      vm::squared_distance(a.pointNormals[i], b.pointNormals[i])
      > EpsDistance * EpsDistance)
    {
      return false;
    }
  }
  for (size_t i = 0u; i < a.pointSeamNormals.size(); ++i)
  {
    if (a.pointSeamNormals[i].has_value() != b.pointSeamNormals[i].has_value())
    {
      return false;
    }
    if (
      a.pointSeamNormals[i]
      && vm::squared_distance(*a.pointSeamNormals[i], *b.pointSeamNormals[i])
           > EpsDistance * EpsDistance)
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
  m_notifierConnection += m_document.selectionDidChangeNotifier.connect(
    [this](const mdl::SelectionChange&) {
      if (active())
      {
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

void CurveShapeTool::setExtrudeOrientation(const CurveExtrudeOrientation orientation)
{
  if (m_params.extrudeOrientation == orientation)
  {
    return;
  }

  m_params.extrudeOrientation = orientation;
  rebuildPreviewBrushesOnly();
  parametersDidChangeNotifier();
  refreshViews();
}

void CurveShapeTool::cycleExtrudeOrientation(const int delta)
{
  if (delta == 0)
  {
    return;
  }

  constexpr int Count = 4;
  const int current = static_cast<int>(m_params.extrudeOrientation);
  const int next = ((current + delta) % Count + Count) % Count;
  setExtrudeOrientation(static_cast<CurveExtrudeOrientation>(next));
}

const std::vector<vm::vec3d>& CurveShapeTool::points() const
{
  return m_points;
}

const std::vector<vm::vec3d>& CurveShapeTool::pointNormals() const
{
  return m_pointNormals;
}

const std::vector<std::optional<vm::vec3d>>& CurveShapeTool::pointSeamNormals() const
{
  return m_pointSeamNormals;
}

vm::vec3d CurveShapeTool::pointNormalAt(const size_t index) const
{
  if (index < m_pointNormals.size())
  {
    const double len = vm::length(m_pointNormals[index]);
    if (len > EpsDistance)
    {
      return m_pointNormals[index] / len;
    }
  }
  if (m_plane && vm::length(m_plane->normal) > EpsDistance)
  {
    return vm::normalize(m_plane->normal);
  }
  return vm::vec3d{0.0, 0.0, 1.0};
}

std::optional<vm::vec3d> CurveShapeTool::pointSeamNormalAt(const size_t index) const
{
  if (index < m_pointSeamNormals.size())
  {
    return normalizeOptionalNormal(m_pointSeamNormals[index]);
  }
  return std::nullopt;
}

bool CurveShapeTool::isCoplanar() const
{
  return m_isCoplanar;
}

bool CurveShapeTool::isBrushTrackingActive() const
{
  return m_document.map().selection().hasBrushes();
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

const std::vector<CurveSurfacePiece>& CurveShapeTool::surfacePieces() const
{
  return m_surfacePieces;
}

vm::vec3d CurveShapeTool::activeExtrudeDirection(
  const std::optional<vm::vec3d>& nearPoint) const
{
  if (m_params.extrudeOrientation != CurveExtrudeOrientation::Orthogonal)
  {
    return curveExtrudeDirection(m_params.extrudeOrientation, vm::vec3d{0.0, 0.0, 1.0});
  }

  if (m_isCoplanar && m_plane)
  {
    const auto& orthoNormal =
      vm::length(m_band.frame.normal) > EpsDistance ? m_band.frame.normal : m_plane->normal;
    return curveExtrudeDirection(CurveExtrudeOrientation::Orthogonal, orthoNormal);
  }

  if (nearPoint && !m_points.empty())
  {
    size_t bestIdx = 0u;
    double bestDistSq = std::numeric_limits<double>::max();
    for (size_t i = 0u; i < m_points.size(); ++i)
    {
      const double dSq = vm::squared_distance(m_points[i], *nearPoint);
      if (dSq < bestDistSq)
      {
        bestDistSq = dSq;
        bestIdx = i;
      }
    }
    return pointNormalAt(bestIdx);
  }

  if (!m_pointNormals.empty())
  {
    auto sum = vm::vec3d::zero();
    for (const auto& n : m_pointNormals)
    {
      sum = sum + n;
    }
    if (vm::length(sum) > EpsDistance)
    {
      return vm::normalize(sum);
    }
    return pointNormalAt(0u);
  }

  if (m_plane)
  {
    return curveExtrudeDirection(CurveExtrudeOrientation::Orthogonal, m_plane->normal);
  }
  return vm::vec3d{0.0, 0.0, 1.0};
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

bool CurveShapeTool::addPoint(
  const vm::vec3d& point,
  const vm::plane3d& plane,
  const std::optional<vm::vec3d> surfaceNormal,
  const std::optional<vm::vec3d> seamNormal)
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

  if (surfaceNormal)
  {
    const double nLen = vm::length(*surfaceNormal);
    const auto unitNormal = nLen > EpsDistance
                              ? (*surfaceNormal / nLen)
                              : (vm::length(plane.normal) > EpsDistance
                                   ? vm::normalize(plane.normal)
                                   : vm::vec3d{0.0, 0.0, 1.0});
    m_points.push_back(point);
    m_pointNormals.push_back(unitNormal);
    m_pointSeamNormals.push_back(normalizeOptionalNormal(seamNormal));
  }
  else
  {
    const auto coplanarPoint = m_plane->project_point(point);
    const auto unitNormal = vm::length(m_plane->normal) > EpsDistance
                              ? vm::normalize(m_plane->normal)
                              : vm::vec3d{0.0, 0.0, 1.0};
    m_points.push_back(coplanarPoint);
    m_pointNormals.push_back(unitNormal);
    m_pointSeamNormals.push_back(std::nullopt);
  }

  m_needsExtrudeHint = false;
  m_farClickHint = false;

  pushUndoState(std::move(prev), "Add Curve Point");
  rebuildGeometryAndPreview();
  refreshViews();
  return true;
}

bool CurveShapeTool::movePointPreview(
  const size_t index,
  const vm::vec3d& point,
  const vm::plane3d& plane,
  const std::optional<vm::vec3d> surfaceNormal,
  const std::optional<vm::vec3d> seamNormal)
{
  if (index >= m_points.size() || isExtruded())
  {
    return false;
  }

  if (m_pointNormals.size() < m_points.size())
  {
    m_pointNormals.resize(m_points.size(), vm::vec3d{0.0, 0.0, 1.0});
  }
  if (m_pointSeamNormals.size() < m_points.size())
  {
    m_pointSeamNormals.resize(m_points.size(), std::nullopt);
  }

  if (surfaceNormal)
  {
    const double nLen = vm::length(*surfaceNormal);
    const auto unitNormal = nLen > EpsDistance
                              ? (*surfaceNormal / nLen)
                              : (vm::length(plane.normal) > EpsDistance
                                   ? vm::normalize(plane.normal)
                                   : vm::vec3d{0.0, 0.0, 1.0});
    m_points[index] = point;
    m_pointNormals[index] = unitNormal;
    m_pointSeamNormals[index] = normalizeOptionalNormal(seamNormal);
    if (index == 0u && vm::length(plane.normal) > EpsDistance)
    {
      m_plane = plane;
    }
  }
  else
  {
    if (!m_plane)
    {
      m_plane = plane;
    }
    const auto coplanarPoint = m_plane->project_point(point);
    const auto unitNormal = vm::length(m_plane->normal) > EpsDistance
                              ? vm::normalize(m_plane->normal)
                              : vm::vec3d{0.0, 0.0, 1.0};
    m_points[index] = coplanarPoint;
    m_pointNormals[index] = unitNormal;
    m_pointSeamNormals[index] = std::nullopt;
  }

  m_needsExtrudeHint = false;
  m_farClickHint = false;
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
  if (!m_pointNormals.empty())
  {
    m_pointNormals.pop_back();
  }
  if (!m_pointSeamNormals.empty())
  {
    m_pointSeamNormals.pop_back();
  }
  if (m_points.empty())
  {
    m_pointNormals.clear();
    m_pointSeamNormals.clear();
    m_surfacePieces.clear();
    m_isCoplanar = true;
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

bool CurveShapeTool::cancelStep()
{
  const auto sanitizeUndoHistoryAfterCancel =
    [&](const auto& clampSnapshot) {
      m_redoStack.clear();

      // Restrict sanitization to the current curve editing segment (after the most recent
      // "Clear Curve" entry, if any) so an earlier cleared curve can still be restored.
      size_t segmentStart = 0u;
      for (size_t i = m_undoStack.size(); i > 0u; --i)
      {
        if (m_undoStack[i - 1u].name == "Clear Curve")
        {
          segmentStart = i;
          break;
        }
      }

      auto sanitized = std::vector<HistoryEntry>{};
      sanitized.reserve(m_undoStack.size());
      for (size_t i = 0u; i < segmentStart; ++i)
      {
        sanitized.push_back(std::move(m_undoStack[i]));
      }

      for (size_t i = segmentStart; i < m_undoStack.size(); ++i)
      {
        auto entry = std::move(m_undoStack[i]);
        clampSnapshot(entry.state);
        if (
          sanitized.size() > segmentStart
          && snapshotsEqual(sanitized.back().state, entry.state))
        {
          continue;
        }
        sanitized.push_back(std::move(entry));
      }

      const auto current = currentSnapshot();
      while (
        sanitized.size() > segmentStart && snapshotsEqual(sanitized.back().state, current))
      {
        sanitized.pop_back();
      }

      m_undoStack = std::move(sanitized);
      undoStateDidChangeNotifier();
    };

  if (isExtruded() || hasBrushes())
  {
    m_extrudeHeight = 0.0;
    m_needsExtrudeHint = false;
    m_farClickHint = false;

    rebuildPreviewBrushesOnly();
    sanitizeUndoHistoryAfterCancel(
      [](StateSnapshot& snapshot) { snapshot.extrudeHeight = 0.0; });
    refreshViews();
    return true;
  }

  if (m_closed)
  {
    m_closed = false;
    m_extrudeHeight = 0.0;
    m_needsExtrudeHint = false;
    m_farClickHint = false;

    rebuildGeometryAndPreview();
    sanitizeUndoHistoryAfterCancel([](StateSnapshot& snapshot) {
      snapshot.closed = false;
      snapshot.extrudeHeight = 0.0;
    });
    refreshViews();
    return true;
  }

  if (!m_points.empty())
  {
    m_points.pop_back();
    if (!m_pointNormals.empty())
    {
      m_pointNormals.pop_back();
    }
    if (!m_pointSeamNormals.empty())
    {
      m_pointSeamNormals.pop_back();
    }
    m_needsExtrudeHint = false;
    m_farClickHint = false;

    const size_t remainingCount = m_points.size();
    if (remainingCount == 0u)
    {
      m_pointNormals.clear();
      m_pointSeamNormals.clear();
      m_plane.reset();
      m_surfacePieces.clear();
      m_band = CurveBandGeometry{};
      m_isCoplanar = true;
      m_extrudeHeight = 0.0;
      m_builtBrushCount = 0u;
      m_skippedBrushCount = 0u;
      clearBrushes();
    }
    else
    {
      rebuildGeometryAndPreview();
    }

    sanitizeUndoHistoryAfterCancel([remainingCount](StateSnapshot& snapshot) {
      snapshot.closed = false;
      snapshot.extrudeHeight = 0.0;
      if (snapshot.points.size() > remainingCount)
      {
        snapshot.points.resize(remainingCount);
      }
      if (snapshot.pointNormals.size() > snapshot.points.size())
      {
        snapshot.pointNormals.resize(snapshot.points.size());
      }
      if (snapshot.pointSeamNormals.size() > snapshot.points.size())
      {
        snapshot.pointSeamNormals.resize(snapshot.points.size());
      }
      if (snapshot.points.empty())
      {
        snapshot.plane.reset();
      }
    });
    refreshViews();
    return true;
  }

  return false;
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
  m_pointNormals.clear();
  m_pointSeamNormals.clear();
  m_closed = false;
  m_plane.reset();
  m_extrudeHeight = 0.0;
  m_band = CurveBandGeometry{};
  m_surfacePieces.clear();
  m_isCoplanar = true;
  m_builtBrushCount = 0u;
  m_skippedBrushCount = 0u;
  m_needsExtrudeHint = false;
  m_farClickHint = false;
  clearBrushes();

  pushUndoState(std::move(prev), "Clear Curve");
  refreshViews();
}

CurveShapeTool::StateSnapshot CurveShapeTool::captureSnapshot() const
{
  return currentSnapshot();
}

void CurveShapeTool::restoreSnapshot(const StateSnapshot& snapshot)
{
  applySnapshot(snapshot);
  refreshViews();
}

void CurveShapeTool::commitSnapshotChange(
  StateSnapshot previousState, std::string actionName)
{
  if (!snapshotsEqual(previousState, currentSnapshot()))
  {
    pushUndoState(std::move(previousState), std::move(actionName));
    refreshViews();
  }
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
  if (!m_plane)
  {
    return std::nullopt;
  }

  double bestDist = std::numeric_limits<double>::max();
  std::optional<vm::vec3d> bestHit;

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

  if (!m_isCoplanar)
  {
    if (m_surfacePieces.empty())
    {
      return std::nullopt;
    }

    for (const auto& piece : m_surfacePieces)
    {
      const size_t n = piece.baseVertices.size();
      if (n < 3u || piece.vertexNormals.size() != n)
      {
        continue;
      }

      for (size_t j = 1u; j + 1u < n; ++j)
      {
        testTriangle(
          piece.baseVertices[0], piece.baseVertices[j], piece.baseVertices[j + 1u]);
      }

      if (isExtruded())
      {
        auto top = std::vector<vm::vec3d>{};
        top.reserve(n);
        for (size_t i = 0u; i < n; ++i)
        {
          const auto dir =
            curveExtrudeDirection(m_params.extrudeOrientation, piece.vertexNormals[i]);
          top.push_back(piece.baseVertices[i] + m_extrudeHeight * dir);
        }

        for (size_t j = 1u; j + 1u < n; ++j)
        {
          testTriangle(top[0], top[j], top[j + 1u]);
        }

        for (size_t i = 0u; i < n; ++i)
        {
          const size_t next = (i + 1u) % n;
          testTriangle(piece.baseVertices[i], piece.baseVertices[next], top[next]);
          testTriangle(piece.baseVertices[i], top[next], top[i]);
        }
      }
    }

    return bestHit;
  }

  if (m_band.polygons2D.empty())
  {
    return std::nullopt;
  }

  const auto testPlane = [&](const vm::plane3d& testPl, const vm::vec3d& offset) {
    if (const auto t = vm::intersect_ray_plane(ray, testPl))
    {
      if (*t < bestDist)
      {
        const auto hitPt = vm::point_at_distance(ray, *t);
        const auto hit2D = m_band.frame.to2D(hitPt - offset);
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

  testPlane(m_band.frame.plane, vm::vec3d::zero());
  if (isExtruded())
  {
    const auto extrudeDir =
      curveExtrudeDirection(m_params.extrudeOrientation, m_band.frame.normal);
    if (std::abs(vm::dot(m_band.frame.normal, extrudeDir)) >= 1e-4)
    {
      const auto extrudeOffset = m_extrudeHeight * extrudeDir;
      const auto capOrigin = m_band.frame.origin + extrudeOffset;
      testPlane(vm::plane3d{capOrigin, m_band.frame.normal}, extrudeOffset);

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
          const auto a0 = m_band.frame.to3D(pA, 0.0);
          const auto b0 = m_band.frame.to3D(pB, 0.0);
          const auto b1 = b0 + extrudeOffset;
          const auto a1 = a0 + extrudeOffset;
          testTriangle(a0, b0, b1);
          testTriangle(a0, b1, a1);
        }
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
  return StateSnapshot{
    m_points, m_pointNormals, m_pointSeamNormals, m_closed, m_plane, m_extrudeHeight};
}

void CurveShapeTool::applySnapshot(const StateSnapshot& snapshot)
{
  m_points = snapshot.points;
  m_pointNormals = snapshot.pointNormals;
  m_pointSeamNormals = snapshot.pointSeamNormals;
  m_closed = snapshot.closed;
  m_plane = snapshot.plane;
  const auto fallbackNormal =
    m_plane && vm::length(m_plane->normal) > EpsDistance
      ? vm::normalize(m_plane->normal)
      : vm::vec3d{0.0, 0.0, 1.0};
  m_pointNormals.resize(m_points.size(), fallbackNormal);
  m_pointSeamNormals.resize(m_points.size(), std::nullopt);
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
    m_surfacePieces.clear();
    m_isCoplanar = true;
    m_builtBrushCount = 0u;
    m_skippedBrushCount = 0u;
    clearBrushes();
    return;
  }

  const auto commonPlane =
    findCoplanarCurvePlane(m_points, m_pointNormals, m_pointSeamNormals, *m_plane);
  m_isCoplanar = commonPlane.has_value();
  if (m_isCoplanar)
  {
    m_surfacePieces.clear();
    m_band = buildCurveBandGeometry(m_points, m_closed, *commonPlane, m_params, grid());
  }
  else
  {
    const size_t n = m_points.size();
    auto resolvedNormals = std::vector<vm::vec3d>{};
    resolvedNormals.reserve(n);
    for (size_t i = 0u; i < n; ++i)
    {
      const auto baseN = pointNormalAt(i);
      const auto seamN = pointSeamNormalAt(i);
      bool useSeam = false;
      if (seamN)
      {
        const auto checkNeighbor = [&](const size_t nbIdx) {
          const auto delta = m_points[nbIdx] - m_points[i];
          const double len = vm::length(delta);
          if (len > EpsDistance && std::abs(vm::dot(delta / len, baseN)) > 0.05)
          {
            useSeam = true;
          }
          if (vm::dot(pointNormalAt(nbIdx), baseN) < 0.999)
          {
            useSeam = true;
          }
        };
        if (i > 0u || m_closed)
        {
          checkNeighbor((i + n - 1u) % n);
        }
        if (i + 1u < n || m_closed)
        {
          checkNeighbor((i + 1u) % n);
        }
      }
      resolvedNormals.push_back(useSeam ? *seamN : baseN);
    }

    m_surfacePieces =
      buildSurfaceTrackedCurveRibbon(m_points, resolvedNormals, m_closed, m_params);
    m_band = CurveBandGeometry{};
    m_band.frame = makeCurvePlaneFrame(*m_plane, m_points.front());
    m_band.polygons3D.reserve(m_surfacePieces.size());
    for (const auto& piece : m_surfacePieces)
    {
      m_band.polygons3D.push_back(piece.baseVertices);
    }
  }
  rebuildPreviewBrushesOnly();
}

void CurveShapeTool::rebuildPreviewBrushesOnly()
{
  m_builtBrushCount = 0u;
  m_skippedBrushCount = 0u;

  if (!m_plane || !isExtruded())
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

  const auto& materialName = map.currentMaterialName();
  auto* material = map.materialManager().material(materialName);

  if (!m_isCoplanar)
  {
    if (m_surfacePieces.empty())
    {
      clearBrushes();
      return;
    }

    auto built = buildSurfaceTrackedCurveBrushes(
      m_surfacePieces, m_params, m_extrudeHeight, builder, materialName);
    m_skippedBrushCount = built.skippedCount;

    auto brushNodes = std::vector<std::unique_ptr<mdl::BrushNode>>{};
    brushNodes.reserve(built.brushes.size());
    for (auto& brush : built.brushes)
    {
      if (material != nullptr)
      {
        for (auto& face : brush.faces())
        {
          face.setMaterial(material);
        }
      }
      brushNodes.push_back(std::make_unique<mdl::BrushNode>(std::move(brush)));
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
    return;
  }

  if (m_band.polygons2D.empty())
  {
    clearBrushes();
    return;
  }

  const auto extrudeDir =
    curveExtrudeDirection(m_params.extrudeOrientation, m_band.frame.normal);
  if (std::abs(vm::dot(m_band.frame.normal, extrudeDir)) < 1e-4)
  {
    m_skippedBrushCount = m_band.polygons2D.size();
    clearBrushes();
    return;
  }

  const auto extrudeOffset = m_extrudeHeight * extrudeDir;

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
      const auto basePt = m_band.frame.to3D(p2, 0.0);
      pts.push_back(basePt);
      pts.push_back(basePt + extrudeOffset);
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
  m_pointNormals.clear();
  m_pointSeamNormals.clear();
  m_closed = false;
  m_plane.reset();
  m_extrudeHeight = 0.0;
  m_band = CurveBandGeometry{};
  m_surfacePieces.clear();
  m_isCoplanar = true;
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
