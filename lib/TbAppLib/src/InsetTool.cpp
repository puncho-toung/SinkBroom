/*
 Copyright (C) 2026 Kristian Duske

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

#include "ui/InsetTool.h"

#include "base/Logger.h"
#include "base/PreferenceManager.h"
#include "gl/Camera.h"
#include "mdl/BrushBuilder.h"
#include "mdl/BrushFace.h"
#include "mdl/BrushGeometry.h"
#include "mdl/BrushNode.h"
#include "mdl/EditorContext.h"
#include "mdl/GameConfig.h"
#include "mdl/GameInfo.h"
#include "mdl/Grid.h"
#include "mdl/Hit.h"
#include "mdl/HitFilter.h"
#include "mdl/Map.h"
#include "mdl/Map_Nodes.h"
#include "mdl/Map_Selection.h"
#include "mdl/ModelUtils.h"
#include "mdl/Node.h"
#include "mdl/NodeContents.h"
#include "mdl/NodeTree.h"
#include "mdl/PatchGeometryOps.h"
#include "mdl/PatchNode.h"
#include "mdl/PickResult.h"
#include "mdl/Selection.h"
#include "mdl/SelectionChange.h"
#include "mdl/Transaction.h"
#include "mdl/UvCoordSystem.h"
#include "mdl/WorldNode.h"
#include "prefs/Preferences.h"
#include "render/BrushRenderer.h"
#include "render/RenderBatch.h"
#include "render/RenderContext.h"
#include "render/RenderService.h"
#include "render/SelectionBoundsRenderer.h"
#include "ui/MapDocument.h"

#include "kd/flat_map.h"
#include "kd/ranges/to.h"
#include "kd/result.h"

#include "vm/distance.h"
#include "vm/mat_ext.h"
#include "vm/scalar.h"
#include "vm/vec.h"

#include <fmt/format.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <ranges>
#include <unordered_set>

namespace tb::ui
{
namespace
{

struct AutoTrimGeometry
{
  vm::vec3d normal;
  vm::vec3d origin;
  vm::vec3d uAxis;
  vm::vec3d vAxis;
  std::vector<vm::vec2d> outer2D;
  std::vector<vm::vec3d> outer3D;
  std::vector<vm::vec2d> inner2D;
  std::vector<vm::vec3d> inner3D;
  std::vector<vm::vec3d> innerEdgeInwardNormals;
  double innerArea = 0.0;

  bool valid() const { return inner2D.size() >= 3u && innerArea >= 0.25; }
};

double signedArea2D(const std::vector<vm::vec2d>& poly)
{
  if (poly.size() < 3u)
  {
    return 0.0;
  }
  double sum = 0.0;
  const size_t n = poly.size();
  for (size_t i = 0u; i < n; ++i)
  {
    const auto& a = poly[i];
    const auto& b = poly[(i + 1u) % n];
    sum += a.x() * b.y() - b.x() * a.y();
  }
  return sum * 0.5;
}

std::vector<vm::vec2d> clipPolygonByHalfPlane2D(
  const std::vector<vm::vec2d>& poly, const vm::vec2d& linePt, const vm::vec2d& inwardNormal)
{
  if (poly.size() < 3u)
  {
    return {};
  }

  constexpr double Eps = 1e-6;
  std::vector<vm::vec2d> out;
  out.reserve(poly.size() + 2u);

  const size_t n = poly.size();
  for (size_t i = 0u; i < n; ++i)
  {
    const auto& s = poly[i];
    const auto& e = poly[(i + 1u) % n];
    const double ds = vm::dot(s - linePt, inwardNormal);
    const double de = vm::dot(e - linePt, inwardNormal);
    const bool sIn = ds >= -Eps;
    const bool eIn = de >= -Eps;

    if (sIn && eIn)
    {
      out.push_back(e);
    }
    else if (sIn && !eIn)
    {
      const double denom = ds - de;
      if (std::abs(denom) > 1e-12)
      {
        const double t = std::clamp(ds / denom, 0.0, 1.0);
        out.push_back(s + (e - s) * t);
      }
    }
    else if (!sIn && eIn)
    {
      const double denom = ds - de;
      if (std::abs(denom) > 1e-12)
      {
        const double t = std::clamp(ds / denom, 0.0, 1.0);
        out.push_back(s + (e - s) * t);
      }
      out.push_back(e);
    }
  }

  // Deduplicate near-coincident consecutive vertices
  std::vector<vm::vec2d> cleaned;
  cleaned.reserve(out.size());
  for (const auto& p : out)
  {
    if (cleaned.empty() || vm::distance(cleaned.back(), p) > 1e-4)
    {
      cleaned.push_back(p);
    }
  }
  while (cleaned.size() > 1u && vm::distance(cleaned.front(), cleaned.back()) <= 1e-4)
  {
    cleaned.pop_back();
  }
  return cleaned;
}

AutoTrimGeometry computeAutoTrimGeometry(const mdl::BrushFace& face, const double trimWidth)
{
  AutoTrimGeometry geom;
  if (trimWidth <= 0.0)
  {
    return geom;
  }

  geom.normal = vm::normalize(face.boundary().normal);
  const vm::vec3d ref =
    std::abs(geom.normal.z()) < 0.9 ? vm::vec3d{0, 0, 1} : vm::vec3d{1, 0, 0};
  geom.uAxis = vm::normalize(vm::cross(ref, geom.normal));
  geom.vAxis = vm::normalize(vm::cross(geom.normal, geom.uAxis));
  geom.origin = face.center();

  const auto positions = face.vertexPositions();
  geom.outer3D.assign(positions.begin(), positions.end());
  if (geom.outer3D.size() < 3u)
  {
    return geom;
  }

  geom.outer2D.reserve(geom.outer3D.size());
  for (const auto& p : geom.outer3D)
  {
    const auto rel = p - geom.origin;
    geom.outer2D.emplace_back(vm::dot(rel, geom.uAxis), vm::dot(rel, geom.vAxis));
  }

  if (signedArea2D(geom.outer2D) < 0.0)
  {
    std::ranges::reverse(geom.outer2D);
    std::ranges::reverse(geom.outer3D);
  }

  auto inner = geom.outer2D;
  const size_t k = geom.outer2D.size();
  for (size_t i = 0u; i < k; ++i)
  {
    const auto& a = geom.outer2D[i];
    const auto& b = geom.outer2D[(i + 1u) % k];
    const auto edge = b - a;
    if (vm::length(edge) < 1e-6)
    {
      continue;
    }
    const auto in2D = vm::normalize(vm::vec2d{-edge.y(), edge.x()});
    const auto shiftedPt = a + in2D * trimWidth;
    inner = clipPolygonByHalfPlane2D(inner, shiftedPt, in2D);
    if (inner.size() < 3u)
    {
      inner.clear();
      break;
    }
  }

  geom.inner2D = std::move(inner);
  geom.innerArea = std::abs(signedArea2D(geom.inner2D));
  if (!geom.valid())
  {
    return geom;
  }

  geom.inner3D.reserve(geom.inner2D.size());
  for (const auto& q : geom.inner2D)
  {
    geom.inner3D.push_back(geom.origin + geom.uAxis * q.x() + geom.vAxis * q.y());
  }

  const size_t m = geom.inner3D.size();
  geom.innerEdgeInwardNormals.reserve(m);
  for (size_t s = 0u; s < m; ++s)
  {
    const auto edgeVec = geom.inner3D[(s + 1u) % m] - geom.inner3D[s];
    const auto crossVec = vm::cross(geom.normal, edgeVec);
    geom.innerEdgeInwardNormals.push_back(
      vm::length(crossVec) > 1e-9 ? vm::normalize(crossVec) : geom.uAxis);
  }

  return geom;
}

std::optional<vm::vec2d> intersectRayWithConvexPolygon2D(
  const vm::vec2d& origin, const vm::vec2d& dir, const std::vector<vm::vec2d>& poly)
{
  const auto cross2 = [](const vm::vec2d& a, const vm::vec2d& b) {
    return a.x() * b.y() - a.y() * b.x();
  };

  double bestT = std::numeric_limits<double>::max();
  const size_t n = poly.size();
  for (size_t i = 0u; i < n; ++i)
  {
    const auto& a = poly[i];
    const auto& b = poly[(i + 1u) % n];
    const auto e = b - a;
    const double denom = cross2(dir, e);
    if (std::abs(denom) <= 1e-9)
    {
      continue;
    }
    const auto diff = a - origin;
    const double t = cross2(diff, e) / denom;
    const double u = cross2(diff, dir) / denom;
    if (t > 1e-6 && u >= -1e-4 && u <= 1.0 + 1e-4)
    {
      bestT = std::min(bestT, t);
    }
  }

  if (bestT < std::numeric_limits<double>::max())
  {
    return origin + dir * bestT;
  }
  return std::nullopt;
}

void preserveBrushAttributesAndScale(
  mdl::Brush& fragBrush,
  const mdl::Brush& origBrush,
  const mdl::BrushFace* primaryRefFace)
{
  fragBrush.cloneFaceAttributesFrom(origBrush);
  if (origBrush.faceCount() == 0u)
  {
    return;
  }

  for (size_t i = 0u; i < fragBrush.faceCount(); ++i)
  {
    auto& fragFace = fragBrush.face(i);

    if (const auto exactIdx = origBrush.findFace(fragFace.boundary()))
    {
      const auto& origFace = origBrush.face(*exactIdx);
      fragFace.copyAttributes(origFace);
      if (const auto snapshot = origFace.takeUvCoordSystemSnapshot())
      {
        fragFace.restoreUvCoordSystemSnapshot(*snapshot);
      }
      if (origFace.material() != nullptr)
      {
        fragFace.setMaterial(const_cast<gl::Material*>(origFace.material()));
      }
      continue;
    }

    const mdl::BrushFace* sameNormalFace = nullptr;
    for (const auto& origFace : origBrush.faces())
    {
      if (vm::is_equal(
            origFace.boundary().normal,
            fragFace.boundary().normal,
            vm::Cd::almost_zero()))
      {
        sameNormalFace = &origFace;
        break;
      }
    }

    if (sameNormalFace != nullptr)
    {
      fragFace.copyAttributes(*sameNormalFace);
      if (const auto snapshot = sameNormalFace->takeUvCoordSystemSnapshot())
      {
        fragFace.restoreUvCoordSystemSnapshot(*snapshot);
      }
      if (sameNormalFace->material() != nullptr)
      {
        fragFace.setMaterial(const_cast<gl::Material*>(sameNormalFace->material()));
      }
      continue;
    }

    const mdl::BrushFace* refFace = primaryRefFace;
    if (refFace == nullptr)
    {
      double bestDot = -std::numeric_limits<double>::max();
      for (const auto& origFace : origBrush.faces())
      {
        const double d = vm::dot(origFace.boundary().normal, fragFace.boundary().normal);
        if (d > bestDot)
        {
          bestDot = d;
          refFace = &origFace;
        }
      }
      if (refFace == nullptr)
      {
        refFace = &origBrush.face(0u);
      }
    }

    fragFace.setMaterialName(refFace->materialName());
    fragFace.setSurfaceAttributes(refFace->surfaceAttributes());
    fragFace.resetUvAxes();
    if (const auto snapshot = refFace->takeUvCoordSystemSnapshot())
    {
      fragFace.copyAttributes(*refFace);
      fragFace.copyUvCoordSystemFromFace(
        *snapshot, refFace->uvAttributes(), refFace->boundary(), mdl::WrapStyle::Projection);
    }
    else if (fragFace.setUvAttributes(refFace->uvAttributes()).is_error())
    {
      fragFace.copyAttributes(*refFace);
    }
    if (refFace->material() != nullptr)
    {
      fragFace.setMaterial(const_cast<gl::Material*>(refFace->material()));
    }
  }
}

} // namespace

const mdl::HitType::Type InsetTool::VolumeVertexHitType = mdl::HitType::freeType();
const mdl::HitType::Type InsetTool::VolumeEdgeHitType = mdl::HitType::freeType();
const mdl::HitType::Type InsetTool::VolumeFaceHitType = mdl::HitType::freeType();

InsetTool::InsetTool(MapDocument& document)
  : Tool{false}
  , m_document{document}
  , m_polyhedron{std::make_unique<mdl::Polyhedron3>()}
  , m_brushRenderer{std::make_unique<render::BrushRenderer>()}
{
}

InsetTool::~InsetTool()
{
  clearVolume();
}

bool InsetTool::doActivate()
{
  connectObservers();
  m_dragging = false;
  clearVolume();
  refreshViews();
  return true;
}

bool InsetTool::doDeactivate()
{
  m_notifierConnection.disconnect();
  m_dragging = false;
  clearVolume();
  refreshViews();
  return true;
}

const mdl::Grid& InsetTool::grid() const
{
  return m_document.map().grid();
}

double InsetTool::gridStep() const
{
  return mdl::Grid::actualSize(m_document.map().grid().size());
}

const vm::bbox3d& InsetTool::worldBounds() const
{
  return m_document.map().worldBounds();
}

bool InsetTool::snapToGrid() const
{
  return m_snapToGrid;
}

void InsetTool::setSnapToGrid(const bool snapToGrid)
{
  if (m_snapToGrid != snapToGrid)
  {
    m_snapToGrid = snapToGrid;
    parametersDidChangeNotifier();
    refreshViews();
  }
}

bool InsetTool::dragging() const
{
  return m_dragging;
}

void InsetTool::setDragging(const bool dragging)
{
  m_dragging = dragging;
}

const mdl::Polyhedron3& InsetTool::polyhedron() const
{
  return *m_polyhedron;
}

bool InsetTool::hasDrawingShape() const
{
  return !m_polyhedron->empty();
}

std::optional<mdl::Brush> InsetTool::buildBrushFromPolyhedron(
  const mdl::Polyhedron3& polyhedron) const
{
  if (!polyhedron.closed())
  {
    return std::nullopt;
  }

  const auto& map = m_document.map();
  const auto builder = mdl::BrushBuilder{
    map.worldNode().mapFormat(),
    map.worldBounds(),
    map.gameInfo().gameConfig.faceAttribsConfig.defaultUvAttributes,
    map.gameInfo().gameConfig.faceAttribsConfig.defaultSurfaceAttributes};

  auto res = builder.createBrush(polyhedron, map.currentMaterialName());
  if (!res.is_success())
  {
    return std::nullopt;
  }
  return std::move(res.value());
}

void InsetTool::updatePolyhedron(const mdl::Polyhedron3& polyhedron)
{
  *m_polyhedron = polyhedron;
  if (!m_volumeBrush)
  {
    if (m_polyhedron->closed())
    {
      if (auto brush = buildBrushFromPolyhedron(*m_polyhedron))
      {
        m_brushRenderer->clear();
        m_volumePreviewNode = std::make_unique<mdl::BrushNode>(std::move(*brush));
        m_brushRenderer->addBrush(*m_volumePreviewNode);
      }
      else
      {
        rebuildPreviewNode();
      }
    }
    else
    {
      rebuildPreviewNode();
    }
  }
  refreshViews();
}

void InsetTool::commitPolyhedronChange(
  const mdl::Polyhedron3& previousPolyhedron,
  const mdl::Polyhedron3& newPolyhedron,
  std::string actionName)
{
  if (previousPolyhedron == newPolyhedron)
  {
    updatePolyhedron(newPolyhedron);
    return;
  }

  m_undoStack.push_back(
    HistoryEntry{std::move(actionName), StateSnapshot{previousPolyhedron, std::nullopt}});
  m_redoStack.clear();

  if (newPolyhedron.closed())
  {
    if (auto brush = buildBrushFromPolyhedron(newPolyhedron))
    {
      *m_polyhedron = mdl::Polyhedron3{};
      m_volumeBrush = std::move(*brush);
      rebuildPreviewNode();
      volumeDidChangeNotifier();
      undoStateDidChangeNotifier();
      refreshViews();
      return;
    }
  }

  updatePolyhedron(newPolyhedron);
  volumeDidChangeNotifier();
  undoStateDidChangeNotifier();
  refreshViews();
}

bool InsetTool::promotePolyhedronToVolume(
  const mdl::Polyhedron3& previousPolyhedron, std::string actionName)
{
  if (!m_polyhedron->closed())
  {
    updatePolyhedron(previousPolyhedron);
    volumeDidChangeNotifier();
    return false;
  }

  auto brush = buildBrushFromPolyhedron(*m_polyhedron);
  if (!brush)
  {
    updatePolyhedron(previousPolyhedron);
    volumeDidChangeNotifier();
    return false;
  }

  m_undoStack.push_back(
    HistoryEntry{std::move(actionName), StateSnapshot{previousPolyhedron, std::nullopt}});
  m_redoStack.clear();

  *m_polyhedron = mdl::Polyhedron3{};
  m_volumeBrush = std::move(*brush);
  rebuildPreviewNode();
  volumeDidChangeNotifier();
  undoStateDidChangeNotifier();
  refreshViews();
  return true;
}

void InsetTool::recordVolumeEdit(const mdl::Brush& previousBrush, std::string actionName)
{
  if (!m_volumeBrush || *m_volumeBrush == previousBrush)
  {
    return;
  }

  m_undoStack.push_back(
    HistoryEntry{std::move(actionName), StateSnapshot{mdl::Polyhedron3{}, previousBrush}});
  m_redoStack.clear();
  undoStateDidChangeNotifier();
}

bool InsetTool::canUndo() const
{
  return !m_undoStack.empty();
}

bool InsetTool::canRedo() const
{
  return !m_redoStack.empty();
}

const std::string* InsetTool::undoName() const
{
  return m_undoStack.empty() ? nullptr : &m_undoStack.back().name;
}

const std::string* InsetTool::redoName() const
{
  return m_redoStack.empty() ? nullptr : &m_redoStack.back().name;
}

bool InsetTool::undo()
{
  if (m_undoStack.empty())
  {
    return false;
  }

  auto entry = std::move(m_undoStack.back());
  m_undoStack.pop_back();
  m_redoStack.push_back(
    HistoryEntry{entry.name, StateSnapshot{*m_polyhedron, m_volumeBrush}});

  *m_polyhedron = std::move(entry.state.polyhedron);
  m_volumeBrush = std::move(entry.state.volumeBrush);
  if (m_volumeBrush)
  {
    rebuildPreviewNode();
  }
  else
  {
    updatePolyhedron(*m_polyhedron);
  }
  volumeDidChangeNotifier();
  undoStateDidChangeNotifier();
  refreshViews();
  return true;
}

bool InsetTool::redo()
{
  if (m_redoStack.empty())
  {
    return false;
  }

  auto entry = std::move(m_redoStack.back());
  m_redoStack.pop_back();
  m_undoStack.push_back(
    HistoryEntry{entry.name, StateSnapshot{*m_polyhedron, m_volumeBrush}});

  *m_polyhedron = std::move(entry.state.polyhedron);
  m_volumeBrush = std::move(entry.state.volumeBrush);
  if (m_volumeBrush)
  {
    rebuildPreviewNode();
  }
  else
  {
    updatePolyhedron(*m_polyhedron);
  }
  volumeDidChangeNotifier();
  undoStateDidChangeNotifier();
  refreshViews();
  return true;
}

void InsetTool::clearHistory()
{
  const bool hadHistory = !m_undoStack.empty() || !m_redoStack.empty();
  m_undoStack.clear();
  m_redoStack.clear();
  if (hadHistory)
  {
    undoStateDidChangeNotifier();
  }
}

void InsetTool::clearRedoHistory()
{
  if (!m_redoStack.empty())
  {
    m_redoStack.clear();
    undoStateDidChangeNotifier();
  }
}

bool InsetTool::hasVolume() const
{
  return m_volumeBrush.has_value();
}

const std::optional<mdl::Brush>& InsetTool::volumeBrush() const
{
  return m_volumeBrush;
}

void InsetTool::setVolumeBrush(mdl::Brush brush)
{
  for (auto& face : brush.faces())
  {
    face.unsetMaterial();
  }
  *m_polyhedron = mdl::Polyhedron3{};
  m_volumeBrush = std::move(brush);
  rebuildPreviewNode();
  volumeDidChangeNotifier();
  refreshViews();
}

bool InsetTool::setVolumeFromBounds(const vm::bbox3d& bounds)
{
  if (bounds.is_empty())
  {
    return false;
  }

  const auto& map = m_document.map();
  const auto builder = mdl::BrushBuilder{
    map.worldNode().mapFormat(),
    map.worldBounds(),
    map.gameInfo().gameConfig.faceAttribsConfig.defaultUvAttributes,
    map.gameInfo().gameConfig.faceAttribsConfig.defaultSurfaceAttributes};

  auto res = builder.createCuboid(bounds, map.currentMaterialName());
  if (!res.is_success())
  {
    return false;
  }

  setVolumeBrush(std::move(res.value()));
  return true;
}

void InsetTool::clearVolume()
{
  if (
    !m_volumeBrush && !m_volumePreviewNode && m_polyhedron->empty()
    && m_undoStack.empty() && m_redoStack.empty() && !m_trimFaceHandle)
  {
    return;
  }
  const bool hadTrimFace = m_trimFaceHandle.has_value();
  m_brushRenderer->clear();
  m_volumeBrush = std::nullopt;
  m_volumePreviewNode.reset();
  m_trimFaceHandle = std::nullopt;
  *m_polyhedron = mdl::Polyhedron3{};
  clearHistory();
  volumeDidChangeNotifier();
  if (hadTrimFace)
  {
    parametersDidChangeNotifier();
  }
  refreshViews();
}

bool InsetTool::moveVolumeVertex(
  const vm::vec3d& oldPos, const vm::vec3d& delta, mdl::Brush& base)
{
  mdl::Brush candidate = base;
  const auto res = candidate.transformVertices(
    worldBounds(), {oldPos}, vm::translation_matrix(delta), false);
  if (!res.is_success())
  {
    return false;
  }
  setVolumeBrush(std::move(candidate));
  return true;
}

bool InsetTool::moveVolumeEdge(
  const vm::segment3d& oldSeg, const vm::vec3d& delta, mdl::Brush& base)
{
  mdl::Brush candidate = base;
  const auto res = candidate.transformEdges(
    worldBounds(), {oldSeg}, vm::translation_matrix(delta), false);
  if (!res.is_success())
  {
    return false;
  }
  setVolumeBrush(std::move(candidate));
  return true;
}

bool InsetTool::extrudeVolumeFace(
  const size_t faceIndex, const vm::vec3d& normalDelta, mdl::Brush& base)
{
  if (faceIndex >= base.faceCount())
  {
    return false;
  }
  mdl::Brush candidate = base;
  const auto res = candidate.moveBoundary(worldBounds(), faceIndex, normalDelta, false);
  if (!res.is_success())
  {
    return false;
  }
  setVolumeBrush(std::move(candidate));
  return true;
}

bool InsetTool::moveVolume(const vm::vec3d& delta)
{
  if (!m_volumeBrush)
  {
    return false;
  }
  mdl::Brush candidate = *m_volumeBrush;
  const auto res =
    candidate.transform(worldBounds(), vm::translation_matrix(delta), false);
  if (!res.is_success())
  {
    return false;
  }
  setVolumeBrush(std::move(candidate));
  return true;
}

std::optional<mdl::Hit> InsetTool::pickVolume(
  const vm::ray3d& pickRay, const gl::Camera& camera, const double handleRadius) const
{
  if (!m_volumeBrush)
  {
    return std::nullopt;
  }

  // 1. Vertex handles (highest priority)
  std::optional<mdl::Hit> bestVertexHit;
  double bestVertexDist = std::numeric_limits<double>::max();
  for (const auto* v : m_volumeBrush->vertices())
  {
    const vm::vec3d pos = v->position();
    if (const auto rayDist = camera.pickPointHandle(pickRay, pos, handleRadius * 1.4))
    {
      if (*rayDist < bestVertexDist)
      {
        bestVertexDist = *rayDist;
        bestVertexHit = mdl::Hit{
          VolumeVertexHitType, *rayDist, vm::point_at_distance(pickRay, *rayDist), pos};
      }
    }
  }
  if (bestVertexHit)
  {
    return bestVertexHit;
  }

  // 2. Edge handles
  std::optional<mdl::Hit> bestEdgeHit;
  double bestEdgeDist = std::numeric_limits<double>::max();
  for (const auto* edge : m_volumeBrush->edges())
  {
    const vm::segment3d seg = edge->segment();
    if (const auto rayDist = camera.pickLineSegmentHandle(pickRay, seg, handleRadius))
    {
      if (*rayDist < bestEdgeDist)
      {
        bestEdgeDist = *rayDist;
        bestEdgeHit = mdl::Hit{
          VolumeEdgeHitType, *rayDist, vm::point_at_distance(pickRay, *rayDist), seg};
      }
    }
  }
  if (bestEdgeHit)
  {
    return bestEdgeHit;
  }

  // 3. Volume faces
  std::optional<mdl::Hit> bestFaceHit;
  double bestFaceDist = std::numeric_limits<double>::max();
  for (size_t i = 0u; i < m_volumeBrush->faceCount(); ++i)
  {
    const auto& face = m_volumeBrush->face(i);
    if (const auto rayDist = face.intersectWithRay(pickRay))
    {
      if (*rayDist < bestFaceDist)
      {
        bestFaceDist = *rayDist;
        bestFaceHit = mdl::Hit{
          VolumeFaceHitType,
          *rayDist,
          vm::point_at_distance(pickRay, *rayDist),
          InsetVolumeFaceHit{
            i, vm::normalize(face.boundary().normal), face.boundsCenter()}};
      }
    }
  }
  return bestFaceHit;
}

bool InsetTool::canPerformInset() const
{
  return hasVolume() && !m_dragging;
}

bool InsetTool::performInset()
{
  if (!m_volumeBrush)
  {
    if (canPerformAutoTrim())
    {
      return performAutoTrim();
    }
    return false;
  }

  auto& map = m_document.map();
  const auto& selection = map.selection();
  const auto& editorContext = map.editorContext();
  const auto volBounds = m_volumeBrush->bounds();
  const auto mapFormat = map.worldNode().mapFormat();
  const auto& worldBounds = map.worldBounds();
  const auto defaultMaterial = map.currentMaterialName();
  const double step = gridStep();

  std::vector<mdl::BrushNode*> targetBrushes;
  std::vector<mdl::PatchNode*> targetPatches;

  if (selection.hasBrushes() || selection.hasPatches())
  {
    for (auto* b : selection.brushes)
    {
      if (b && !b->locked() && editorContext.visible(*b)
          && b->logicalBounds().intersects(volBounds))
      {
        targetBrushes.push_back(b);
      }
    }
    for (auto* p : selection.patches)
    {
      if (p && !p->locked() && editorContext.visible(*p)
          && p->logicalBounds().intersects(volBounds))
      {
        targetPatches.push_back(p);
      }
    }
  }
  else
  {
    for (auto* node : map.worldNode().nodeTree().find_intersectors(volBounds))
    {
      if (
        !node || node->locked() || !editorContext.visible(*node)
        || mdl::findOutermostClosedGroup(node) != nullptr)
      {
        continue;
      }
      if (auto* b = dynamic_cast<mdl::BrushNode*>(node))
      {
        targetBrushes.push_back(b);
      }
      else if (auto* p = dynamic_cast<mdl::PatchNode*>(node))
      {
        targetPatches.push_back(p);
      }
    }
  }

  if (targetBrushes.empty() && targetPatches.empty())
  {
    return false;
  }

  std::vector<std::pair<mdl::Node*, std::vector<std::unique_ptr<mdl::BrushNode>>>>
    pendingFragmentsByParent;
  std::vector<mdl::Node*> nodesToRemove;
  std::vector<std::pair<mdl::Node*, mdl::NodeContents>> patchUpdates;
  std::vector<mdl::Node*> nodesToSelect;

  const bool hadSelection = selection.hasBrushes() || selection.hasPatches();

  for (auto* origBrush : targetBrushes)
  {
    if (!origBrush->brush().intersects(*m_volumeBrush))
    {
      continue;
    }

    auto results =
      origBrush->brush().subtract(mapFormat, worldBounds, defaultMaterial, *m_volumeBrush);

    const mdl::BrushFace* primaryRefFace = nullptr;
    for (const auto& volFace : m_volumeBrush->faces())
    {
      if (const auto idx = origBrush->brush().findFace(volFace.boundary()))
      {
        primaryRefFace = &origBrush->brush().face(*idx);
        break;
      }
    }

    std::vector<std::unique_ptr<mdl::BrushNode>> fragments;
    bool partialFailure = false;
    for (auto& res : results)
    {
      if (res.is_success())
      {
        auto fragBrush = std::move(res.value());
        preserveBrushAttributesAndScale(fragBrush, origBrush->brush(), primaryRefFace);
        fragments.push_back(std::make_unique<mdl::BrushNode>(std::move(fragBrush)));
      }
      else
      {
        partialFailure = true;
        break;
      }
    }

    if (partialFailure)
    {
      map.logger().warn()
        << "Inset: skipped brush whose CSG subtraction produced invalid geometry.";
      continue;
    }

    auto* parent = origBrush->parent() ? origBrush->parent() : &mdl::parentForNodes(map);
    pendingFragmentsByParent.emplace_back(parent, std::move(fragments));
    nodesToRemove.push_back(origBrush);
  }

  for (auto* origPatch : targetPatches)
  {
    auto res = mdl::insetPatchWithVolume(
      origPatch->patch(), *m_volumeBrush, m_snapToGrid, step, worldBounds);
    if (res.is_success())
    {
      patchUpdates.emplace_back(origPatch, mdl::NodeContents{std::move(res.value())});
      nodesToSelect.push_back(origPatch);
    }
  }

  if (nodesToRemove.empty() && patchUpdates.empty())
  {
    return false;
  }

  auto transaction = mdl::Transaction{map, "Inset/Subtract"};
  bool ok = true;
  if (!patchUpdates.empty())
  {
    ok = mdl::updateNodeContents(map, "Inset/Subtract", std::move(patchUpdates)) && ok;
  }
  if (ok && !nodesToRemove.empty())
  {
    kdl::flat_map<mdl::Node*, std::vector<mdl::Node*>> nodesToAdd;
    for (auto& [parent, fragVec] : pendingFragmentsByParent)
    {
      auto& dest = nodesToAdd[parent];
      for (auto& fragPtr : fragVec)
      {
        dest.push_back(fragPtr.release());
      }
    }
    if (hadSelection)
    {
      mdl::deselectNodes(map, nodesToRemove);
    }
    const auto added = mdl::addNodes(map, nodesToAdd);
    mdl::removeNodes(map, nodesToRemove);
    if (hadSelection)
    {
      for (auto* n : added)
      {
        nodesToSelect.push_back(n);
      }
    }
  }
  if (ok && hadSelection && !nodesToSelect.empty())
  {
    mdl::selectNodes(map, nodesToSelect);
  }

  if (ok)
  {
    transaction.commit();
    clearVolume();
  }
  else
  {
    transaction.cancel();
  }

  refreshViews();
  return ok;
}

bool InsetTool::cancel()
{
  if (hasVolume() || hasDrawingShape() || hasTrimFace())
  {
    clearVolume();
    return true;
  }
  return false;
}

bool InsetTool::hasTrimFace() const
{
  return isTrimFaceValid();
}

const std::optional<mdl::BrushFaceHandle>& InsetTool::trimFaceHandle() const
{
  return m_trimFaceHandle;
}

void InsetTool::setTrimFace(std::optional<mdl::BrushFaceHandle> faceHandle)
{
  if (m_trimFaceHandle == faceHandle)
  {
    return;
  }
  m_trimFaceHandle = std::move(faceHandle);
  parametersDidChangeNotifier();
  volumeDidChangeNotifier();
  refreshViews();
}

double InsetTool::trimWidth() const
{
  return m_trimWidth;
}

void InsetTool::setTrimWidth(const double width)
{
  const double clamped = std::clamp(width, 1.0, 1024.0);
  if (!vm::is_equal(m_trimWidth, clamped, 1e-6))
  {
    m_trimWidth = clamped;
    parametersDidChangeNotifier();
    if (m_trimFaceHandle)
    {
      volumeDidChangeNotifier();
    }
    refreshViews();
  }
}

bool InsetTool::trimFullDepth() const
{
  return m_trimFullDepth;
}

void InsetTool::setTrimFullDepth(const bool fullDepth)
{
  if (m_trimFullDepth != fullDepth)
  {
    m_trimFullDepth = fullDepth;
    parametersDidChangeNotifier();
    refreshViews();
  }
}

double InsetTool::trimDepth() const
{
  return m_trimDepth;
}

void InsetTool::setTrimDepth(const double depth)
{
  const double clamped = std::clamp(depth, 1.0, 1024.0);
  if (!vm::is_equal(m_trimDepth, clamped, 1e-6))
  {
    m_trimDepth = clamped;
    parametersDidChangeNotifier();
    refreshViews();
  }
}

bool InsetTool::canPerformAutoTrim() const
{
  if (m_dragging || !isTrimFaceValid() || m_trimWidth <= 0.0)
  {
    return false;
  }
  const auto geom = computeAutoTrimGeometry(m_trimFaceHandle->face(), m_trimWidth);
  return geom.valid();
}

bool InsetTool::performAutoTrim()
{
  if (!canPerformAutoTrim())
  {
    return false;
  }

  auto& map = m_document.map();
  auto* origBrushNode = m_trimFaceHandle->node();
  const mdl::Brush origBrush = origBrushNode->brush();
  const mdl::BrushFace& face = origBrush.face(m_trimFaceHandle->faceIndex());
  const auto mapFormat = map.worldNode().mapFormat();
  const auto& bounds = map.worldBounds();

  const auto geom = computeAutoTrimGeometry(face, m_trimWidth);
  if (!geom.valid())
  {
    return false;
  }

  const vm::vec3d N = geom.normal;
  const size_t m = geom.inner3D.size();

  auto makeClipFace = [&](const vm::vec3d& origin, const vm::vec3d& outwardNormal)
    -> Result<mdl::BrushFace> {
    const vm::vec3d n = vm::normalize(outwardNormal);
    const vm::vec3d ref =
      std::abs(n.z()) < 0.9 ? vm::vec3d{0, 0, 1} : vm::vec3d{1, 0, 0};
    const vm::vec3d t1 = vm::normalize(vm::cross(ref, n));
    const vm::vec3d t2 = vm::normalize(vm::cross(n, t1));
    const vm::vec3d p0 = origin;
    const vm::vec3d p1 = origin + t2 * 64.0;
    const vm::vec3d p2 = origin + t1 * 64.0;
    return mdl::BrushFace::create(
      p0,
      p1,
      p2,
      face.materialName(),
      face.uvAttributes(),
      face.surfaceAttributes(),
      mapFormat);
  };

  auto clipBrushByPlane = [&](mdl::Brush& target, const vm::vec3d& origin, const vm::vec3d& outwardNormal)
    -> bool {
    auto clipFaceRes = makeClipFace(origin, outwardNormal);
    if (!clipFaceRes.is_success())
    {
      return false;
    }
    return target.clip(bounds, std::move(clipFaceRes.value())).is_success();
  };

  mdl::Brush frontSlab = origBrush;
  std::optional<mdl::Brush> rearBrush;

  if (!m_trimFullDepth && m_trimDepth > 0.5)
  {
    double maxDepth = 0.0;
    const vm::vec3d faceAnchor = face.boundary().anchor();
    for (const auto* v : origBrush.vertices())
    {
      maxDepth = std::max(maxDepth, vm::dot(faceAnchor - v->position(), N));
    }
    if (m_trimDepth < maxDepth - 0.5)
    {
      const vm::vec3d backOrigin = faceAnchor - N * m_trimDepth;
      mdl::Brush rearCandidate = origBrush;
      if (!clipBrushByPlane(rearCandidate, backOrigin, N))
      {
        return false;
      }
      if (!clipBrushByPlane(frontSlab, backOrigin, -N))
      {
        return false;
      }
      preserveBrushAttributesAndScale(rearCandidate, origBrush, &face);
      rearBrush = std::move(rearCandidate);
    }
  }

  // Center brush: inside every inner half-plane
  mdl::Brush centerBrush = frontSlab;
  for (size_t s = 0u; s < m; ++s)
  {
    if (!clipBrushByPlane(centerBrush, geom.inner3D[s], -geom.innerEdgeInwardNormals[s]))
    {
      return false;
    }
  }
  preserveBrushAttributesAndScale(centerBrush, origBrush, &face);

  // Mitered trim brushes: one per surviving edge of F_inner
  std::vector<mdl::Brush> trimBrushes;
  trimBrushes.reserve(m);
  for (size_t s = 0u; s < m; ++s)
  {
    const size_t prevS = (s + m - 1u) % m;
    const size_t nextS = (s + 1u) % m;
    const vm::vec3d& uStart = geom.inner3D[s];
    const vm::vec3d& uEnd = geom.inner3D[nextS];
    const vm::vec3d& inPrev = geom.innerEdgeInwardNormals[prevS];
    const vm::vec3d& inCur = geom.innerEdgeInwardNormals[s];
    const vm::vec3d& inNext = geom.innerEdgeInwardNormals[nextS];

    const vm::vec3d sumStart = (-inPrev) + (-inCur);
    const vm::vec3d dirStart =
      vm::length(sumStart) > 1e-6 ? vm::normalize(sumStart) : (-inCur);
    const vm::vec3d sumEnd = (-inCur) + (-inNext);
    const vm::vec3d dirEnd =
      vm::length(sumEnd) > 1e-6 ? vm::normalize(sumEnd) : (-inCur);

    const vm::vec3d stripMid =
      0.5 * (uStart + uEnd) - inCur * std::max(0.5, m_trimWidth * 0.5);

    vm::vec3d nStart = vm::cross(dirStart, N);
    if (vm::length(nStart) <= 1e-9)
    {
      return false;
    }
    nStart = vm::normalize(nStart);
    if (vm::dot(stripMid - uStart, nStart) > 0.0)
    {
      nStart = -nStart;
    }

    vm::vec3d nEnd = vm::cross(dirEnd, N);
    if (vm::length(nEnd) <= 1e-9)
    {
      return false;
    }
    nEnd = vm::normalize(nEnd);
    if (vm::dot(stripMid - uEnd, nEnd) > 0.0)
    {
      nEnd = -nEnd;
    }

    vm::vec3d nInner = inCur;
    if (vm::dot(stripMid - uStart, nInner) > 0.0)
    {
      nInner = -nInner;
    }

    mdl::Brush trimPiece = frontSlab;
    if (
      !clipBrushByPlane(trimPiece, uStart, nInner)
      || !clipBrushByPlane(trimPiece, uStart, nStart)
      || !clipBrushByPlane(trimPiece, uEnd, nEnd))
    {
      return false;
    }
    preserveBrushAttributesAndScale(trimPiece, origBrush, &face);
    trimBrushes.push_back(std::move(trimPiece));
  }

  auto* parent =
    origBrushNode->parent() ? origBrushNode->parent() : &mdl::parentForNodes(map);

  std::vector<mdl::Node*> newNodes;
  std::vector<mdl::Node*> trimNodes;
  newNodes.reserve(trimBrushes.size() + 1u + (rearBrush ? 1u : 0u));
  trimNodes.reserve(trimBrushes.size());

  for (auto& tb : trimBrushes)
  {
    auto* trimNode = new mdl::BrushNode{std::move(tb)};
    newNodes.push_back(trimNode);
    trimNodes.push_back(trimNode);
  }
  newNodes.push_back(new mdl::BrushNode{std::move(centerBrush)});
  if (rearBrush)
  {
    newNodes.push_back(new mdl::BrushNode{std::move(*rearBrush)});
  }

  const auto savedTrimFaceHandle = m_trimFaceHandle;
  auto transaction = mdl::Transaction{map, "Auto-Trim Face"};
  m_trimFaceHandle = std::nullopt;
  mdl::deselectAll(map);
  const auto addedNodes = mdl::addNodes(map, {{parent, newNodes}});
  if (addedNodes.empty())
  {
    transaction.cancel();
    m_trimFaceHandle = savedTrimFaceHandle;
    return false;
  }
  mdl::removeNodes(map, {origBrushNode});
  mdl::selectNodes(map, trimNodes);
  transaction.commit();

  parametersDidChangeNotifier();
  volumeDidChangeNotifier();
  refreshViews();
  return true;
}

void InsetTool::render(
  render::RenderContext& renderContext,
  render::RenderBatch& renderBatch,
  const mdl::PickResult& pickResult,
  const std::optional<vm::ray3d>& pickRay,
  const bool shiftDown) const
{
  if (m_volumePreviewNode && m_volumeBrush)
  {
    m_brushRenderer->setFaceColor(pref(Preferences::ClipFaceColor));
    m_brushRenderer->setEdgeColor(pref(Preferences::ClipHandleColor));
    m_brushRenderer->setShowEdges(true);
    m_brushRenderer->setShowOccludedEdges(true);
    m_brushRenderer->setOccludedEdgeColor(RgbaF{
      pref(Preferences::ClipHandleColor).to<RgbF>(),
      pref(Preferences::OccludedSelectedEdgeAlpha)});
    m_brushRenderer->setTint(true);
    m_brushRenderer->setTintColor(RgbaF{0.95f, 0.35f, 0.15f, 0.38f});
    m_brushRenderer->setForceTransparent(true);
    m_brushRenderer->setTransparencyAlpha(0.38f);
    m_brushRenderer->render(renderContext, renderBatch);

    auto boundsRenderer = render::SelectionBoundsRenderer{m_volumeBrush->bounds()};
    boundsRenderer.render(renderContext, renderBatch);

    auto renderService = render::RenderService{renderContext, renderBatch};
    renderService.setShowOccludedObjectsTransparent();

    std::vector<vm::vec3f> vertexHandles;
    vertexHandles.reserve(m_volumeBrush->vertexCount());
    for (const auto* v : m_volumeBrush->vertices())
    {
      vertexHandles.emplace_back(v->position());
    }
    renderService.setForegroundColor(pref(Preferences::ClipHandleColor));
    renderService.renderHandles(vertexHandles);

    // Highlight active hover target (vertex, edge, or face)
    using namespace mdl::HitFilters;
    if (const auto& hit = pickResult.first(
          type(VolumeVertexHitType | VolumeEdgeHitType | VolumeFaceHitType));
        hit.isMatch())
    {
      renderService.setForegroundColor(pref(Preferences::SelectedHandleColor));
      if (hit.hasType(VolumeVertexHitType))
      {
        renderService.renderHandleHighlight(vm::vec3f{hit.target<vm::vec3d>()});
      }
      else if (hit.hasType(VolumeEdgeHitType))
      {
        const auto& seg = hit.target<vm::segment3d>();
        renderService.setLineWidth(3.0f);
        renderService.renderLine(vm::vec3f{seg.start()}, vm::vec3f{seg.end()});
      }
      else if (hit.hasType(VolumeFaceHitType))
      {
        const auto& faceHit = hit.target<InsetVolumeFaceHit>();
        if (faceHit.faceIndex < m_volumeBrush->faceCount())
        {
          const auto poly = m_volumeBrush->face(faceHit.faceIndex).polygon();
          std::vector<vm::vec3f> verts;
          verts.reserve(poly.vertices().size());
          for (const auto& v : poly.vertices())
          {
            verts.emplace_back(v);
          }
          renderService.setLineWidth(2.5f);
          renderService.renderPolygonOutline(verts);
          renderService.renderHandleHighlight(vm::vec3f{faceHit.center});
        }
      }
    }

    const auto size = m_volumeBrush->bounds().size();
    renderService.setForegroundColor(pref(Preferences::InfoOverlayTextColor));
    renderService.setBackgroundColor(pref(Preferences::InfoOverlayBackgroundColor));
    renderService.renderHeadsUp(fmt::format(
      "Inset/Subtract Volume: {:.0f} x {:.0f} x {:.0f}{} | Drag faces/edges/verts (Alt = Move), "
      "Enter = Subtract, Esc = Clear",
      size.x(),
      size.y(),
      size.z(),
      m_snapToGrid ? " [Grid]" : ""));
    return;
  }

  if (isTrimFaceValid())
  {
    const auto& face = m_trimFaceHandle->face();
    const auto geom = computeAutoTrimGeometry(face, m_trimWidth);
    const vm::vec3d lift = geom.normal * 0.25;

    auto renderService = render::RenderService{renderContext, renderBatch};
    renderService.setShowOccludedObjectsTransparent();

    if (geom.outer3D.size() >= 3u)
    {
      std::vector<vm::vec3f> outerVerts;
      outerVerts.reserve(geom.outer3D.size());
      for (const auto& p : geom.outer3D)
      {
        outerVerts.emplace_back(p + lift);
      }
      renderService.setForegroundColor(pref(Preferences::SelectedHandleColor));
      renderService.setLineWidth(2.5f);
      renderService.renderPolygonOutline(outerVerts);
    }

    if (geom.valid())
    {
      std::vector<vm::vec3f> innerVerts;
      innerVerts.reserve(geom.inner3D.size());
      for (const auto& p : geom.inner3D)
      {
        innerVerts.emplace_back(p + lift);
      }
      renderService.setForegroundColor(pref(Preferences::ClipHandleColor));
      renderService.setLineWidth(2.0f);
      renderService.renderPolygonOutline(innerVerts);

      const size_t m = geom.inner2D.size();
      for (size_t s = 0u; s < m; ++s)
      {
        const size_t prevS = (s + m - 1u) % m;
        const vm::vec3d bis3 =
          (-geom.innerEdgeInwardNormals[prevS]) + (-geom.innerEdgeInwardNormals[s]);
        const vm::vec3d dir3 = vm::length(bis3) > 1e-6
                                 ? vm::normalize(bis3)
                                 : (-geom.innerEdgeInwardNormals[s]);
        const vm::vec2d dir2{vm::dot(dir3, geom.uAxis), vm::dot(dir3, geom.vAxis)};
        if (const auto hit2 =
              intersectRayWithConvexPolygon2D(geom.inner2D[s], dir2, geom.outer2D))
        {
          const vm::vec3d hit3 =
            geom.origin + geom.uAxis * hit2->x() + geom.vAxis * hit2->y() + lift;
          renderService.renderLine(vm::vec3f{geom.inner3D[s] + lift}, vm::vec3f{hit3});
        }
      }

      renderService.setForegroundColor(pref(Preferences::InfoOverlayTextColor));
      renderService.setBackgroundColor(pref(Preferences::InfoOverlayBackgroundColor));
      renderService.renderHeadsUp(fmt::format(
        "Auto-Trim: Width {:.0f} u{} \u2014 Click Auto-Trim or Enter, Esc to clear",
        m_trimWidth,
        m_trimFullDepth ? " (Full Depth)"
                        : fmt::format(" (Depth {:.0f} u)", m_trimDepth)));
    }
    else
    {
      renderService.setForegroundColor(pref(Preferences::InfoOverlayTextColor));
      renderService.setBackgroundColor(pref(Preferences::InfoOverlayBackgroundColor));
      renderService.renderHeadsUp(fmt::format(
        "Auto-Trim: Width {:.0f} u too wide for face \u2014 Reduce Trim Width or Esc to clear",
        m_trimWidth));
    }
    return;
  }

  if (m_polyhedron->empty())
  {
    return;
  }

  if (m_volumePreviewNode)
  {
    m_brushRenderer->setFaceColor(pref(Preferences::ClipFaceColor));
    m_brushRenderer->setEdgeColor(pref(Preferences::ClipHandleColor));
    m_brushRenderer->setShowEdges(true);
    m_brushRenderer->setShowOccludedEdges(true);
    m_brushRenderer->setOccludedEdgeColor(RgbaF{
      pref(Preferences::ClipHandleColor).to<RgbF>(),
      pref(Preferences::OccludedSelectedEdgeAlpha)});
    m_brushRenderer->setTint(true);
    m_brushRenderer->setTintColor(RgbaF{0.95f, 0.35f, 0.15f, 0.38f});
    m_brushRenderer->setForceTransparent(true);
    m_brushRenderer->setTransparencyAlpha(0.38f);
    m_brushRenderer->render(renderContext, renderBatch);

    auto boundsRenderer =
      render::SelectionBoundsRenderer{m_volumePreviewNode->logicalBounds()};
    boundsRenderer.render(renderContext, renderBatch);
  }

  auto renderService = render::RenderService{renderContext, renderBatch};
  renderService.setForegroundColor(pref(Preferences::ClipHandleColor));
  renderService.setLineWidth(2.0f);

  for (const auto* edge : m_polyhedron->edges())
  {
    renderService.renderLine(
      vm::vec3f{edge->firstVertex()->position()},
      vm::vec3f{edge->secondVertex()->position()});
  }

  for (const auto* vertex : m_polyhedron->vertices())
  {
    renderService.renderHandle(vm::vec3f{vertex->position()});
  }

  if (m_polyhedron->polygon() && shiftDown && pickRay)
  {
    if (m_polyhedron->pickFace(*pickRay))
    {
      const auto* face = m_polyhedron->faces().front();
      const auto pos3 = face->vertexPositions();
      auto pos3f = pos3 | std::views::transform([](const auto& pos) {
                     return vm::vec3f{pos};
                   })
                   | kdl::ranges::to<std::vector>();

      renderService.setForegroundColor(
        RgbaF{pref(Preferences::ClipHandleColor).to<RgbF>(), 0.45f});
      renderService.renderFilledPolygon(pos3f);

      std::ranges::reverse(pos3f);
      renderService.renderFilledPolygon(pos3f);
    }
  }

  renderService.setForegroundColor(pref(Preferences::InfoOverlayTextColor));
  renderService.setBackgroundColor(pref(Preferences::InfoOverlayBackgroundColor));
  if (m_polyhedron->polygon())
  {
    renderService.renderHeadsUp(fmt::format(
      "Inset/Subtract Shape: {} vertices{} | Shift+Drag face to extrude volume, Esc = Clear",
      m_polyhedron->vertexCount(),
      m_snapToGrid ? " [Grid]" : ""));
  }
  else
  {
    renderService.renderHeadsUp(fmt::format(
      "Inset/Subtract Shape: {} vertices{} | Click to add vertices (3+ for polygon), Esc = Clear",
      m_polyhedron->vertexCount(),
      m_snapToGrid ? " [Grid]" : ""));
  }
}

void InsetTool::rebuildPreviewNode()
{
  m_brushRenderer->clear();
  if (!m_volumeBrush)
  {
    m_volumePreviewNode.reset();
    return;
  }

  m_volumePreviewNode = std::make_unique<mdl::BrushNode>(*m_volumeBrush);
  m_brushRenderer->addBrush(*m_volumePreviewNode);
}

bool InsetTool::isTrimFaceValid() const
{
  if (!m_trimFaceHandle)
  {
    return false;
  }
  const auto* node = m_trimFaceHandle->node();
  if (!node)
  {
    return false;
  }
  const auto& map = m_document.map();
  if (!node->isDescendantOf(map.worldNode()))
  {
    return false;
  }
  if (m_trimFaceHandle->faceIndex() >= node->brush().faceCount())
  {
    return false;
  }
  const auto& editorContext = map.editorContext();
  return editorContext.selectable(*node)
         && editorContext.selectable(*node, m_trimFaceHandle->face())
         && mdl::findOutermostClosedGroup(node) == nullptr;
}

void InsetTool::connectObservers()
{
  m_notifierConnection += m_document.documentWasLoadedNotifier.connect(
    this, &InsetTool::documentWasLoaded);
  m_notifierConnection += m_document.selectionDidChangeNotifier.connect(
    this, &InsetTool::selectionDidChange);
  m_notifierConnection += m_document.nodesWillBeRemovedNotifier.connect(
    this, &InsetTool::nodesWillBeRemoved);
  m_notifierConnection += m_document.nodesWereRemovedNotifier.connect(
    this, &InsetTool::nodesWereRemoved);
  m_notifierConnection +=
    m_document.nodesDidChangeNotifier.connect(this, &InsetTool::nodesDidChange);
  m_notifierConnection += m_document.nodeVisibilityDidChangeNotifier.connect(
    this, &InsetTool::nodeStateDidChange);
  m_notifierConnection += m_document.nodeLockingDidChangeNotifier.connect(
    this, &InsetTool::nodeStateDidChange);
  m_notifierConnection += m_document.editorContextDidChangeNotifier.connect([this]() {
    if (m_trimFaceHandle)
    {
      parametersDidChangeNotifier();
      volumeDidChangeNotifier();
      refreshViews();
    }
  });
}

void InsetTool::documentWasLoaded()
{
  clearVolume();
}

void InsetTool::selectionDidChange(const mdl::SelectionChange& selectionChange)
{
  if (m_dragging || hasVolume() || !hasDrawingShape())
  {
    return;
  }

  const auto& sel = m_document.map().selection();
  std::unordered_set<const mdl::Node*> newlySelected{
    selectionChange.selectedNodes.begin(), selectionChange.selectedNodes.end()};
  const bool hasSurvivingGeometry =
    std::ranges::any_of(
      sel.brushes, [&](const auto* b) { return b != nullptr && !newlySelected.contains(b); })
    || std::ranges::any_of(
      sel.patches, [&](const auto* p) { return p != nullptr && !newlySelected.contains(p); });

  if (!hasSurvivingGeometry)
  {
    *m_polyhedron = mdl::Polyhedron3{};
    rebuildPreviewNode();
    clearHistory();
    volumeDidChangeNotifier();
    refreshViews();
  }
}

void InsetTool::nodesWillBeRemoved(const std::vector<mdl::Node*>& nodes)
{
  if (!m_trimFaceHandle)
  {
    return;
  }
  const auto* target = m_trimFaceHandle->node();
  for (const auto* node : nodes)
  {
    if (node != nullptr && (node == target || (target != nullptr && node->isAncestorOf(*target))))
    {
      m_trimFaceHandle = std::nullopt;
      parametersDidChangeNotifier();
      volumeDidChangeNotifier();
      refreshViews();
      return;
    }
  }
}

void InsetTool::nodesWereRemoved(const std::vector<mdl::Node*>& nodes)
{
  nodesWillBeRemoved(nodes);
}

void InsetTool::nodesDidChange(const std::vector<mdl::Node*>& nodes)
{
  if (!m_trimFaceHandle)
  {
    return;
  }
  const auto* target = m_trimFaceHandle->node();
  for (const auto* node : nodes)
  {
    if (node == target)
    {
      m_trimFaceHandle = std::nullopt;
      parametersDidChangeNotifier();
      volumeDidChangeNotifier();
      refreshViews();
      return;
    }
  }
}

void InsetTool::nodeStateDidChange(const std::vector<mdl::Node*>& nodes)
{
  if (!m_trimFaceHandle)
  {
    return;
  }
  const auto* target = m_trimFaceHandle->node();
  for (const auto* node : nodes)
  {
    if (node != nullptr && (node == target || (target != nullptr && node->isAncestorOf(*target))))
    {
      parametersDidChangeNotifier();
      volumeDidChangeNotifier();
      refreshViews();
      return;
    }
  }
}

} // namespace tb::ui
