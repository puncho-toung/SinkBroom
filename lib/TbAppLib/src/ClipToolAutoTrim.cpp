/*
 Copyright (C) 2010 Kristian Duske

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

#include "ClipTool_local.h"

#include "base/PreferenceManager.h"
#include "mdl/BrushBooleanOps.h"
#include "mdl/BrushFace.h"
#include "mdl/BrushGeometry.h"
#include "mdl/BrushNode.h"
#include "mdl/EditorContext.h"
#include "mdl/Hit.h"
#include "mdl/HitAdapter.h"
#include "mdl/HitFilter.h"
#include "mdl/Map.h"
#include "mdl/Map_Nodes.h"
#include "mdl/Map_Selection.h"
#include "mdl/ModelUtils.h"
#include "mdl/Node.h"
#include "mdl/PickResult.h"
#include "mdl/Selection.h"
#include "mdl/Transaction.h"
#include "mdl/WorldNode.h"
#include "prefs/Preferences.h"
#include "render/RenderBatch.h"
#include "render/RenderContext.h"
#include "render/RenderService.h"
#include "ui/MapDocument.h"

#include "kd/result.h"
#include "kd/set_temp.h"

#include "vm/distance.h"
#include "vm/scalar.h"

#include <fmt/format.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>

namespace tb::ui
{
using namespace clip_tool_detail;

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
  const std::vector<vm::vec2d>& poly,
  const vm::vec2d& linePt,
  const vm::vec2d& inwardNormal)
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

} // namespace

void ClipTool::renderAutoTrim(
  render::RenderContext& renderContext, render::RenderBatch& renderBatch) const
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
      "Auto-Trim: Width {:.0f} u{} \u2014 Double-click face = Depth, Enter = Trim, Esc = Clear",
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
}

double ClipTool::trimWidth() const
{
  return m_trimWidth;
}

void ClipTool::setTrimWidth(const double width)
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

bool ClipTool::trimFullDepth() const
{
  return m_trimFullDepth;
}

void ClipTool::setTrimFullDepth(const bool fullDepth)
{
  if (m_trimFullDepth != fullDepth)
  {
    m_trimFullDepth = fullDepth;
    parametersDidChangeNotifier();
    refreshViews();
  }
}

double ClipTool::trimDepth() const
{
  return m_trimDepth;
}

void ClipTool::setTrimDepth(const double depth)
{
  const double clamped = std::clamp(depth, 1.0, 1024.0);
  if (!vm::is_equal(m_trimDepth, clamped, 1e-6))
  {
    m_trimDepth = clamped;
    parametersDidChangeNotifier();
    refreshViews();
  }
}

bool ClipTool::hasTrimFace() const
{
  return isTrimFaceValid();
}

const std::optional<mdl::BrushFaceHandle>& ClipTool::trimFaceHandle() const
{
  return m_trimFaceHandle;
}

void ClipTool::setTrimFace(std::optional<mdl::BrushFaceHandle> faceHandle)
{
  cancelPendingSelectionSwap();
  if (m_trimFaceHandle == faceHandle)
  {
    return;
  }
  if (faceHandle)
  {
    m_strategy.reset();
    clearRenderers();
    clearBrushes();
    clearPolygonState();
    m_volumeBrushes.clear();
    m_volumeBaseDecomp = std::nullopt;
    rebuildVolumePreviewNodes();
  }
  m_trimFaceHandle = std::move(faceHandle);
  parametersDidChangeNotifier();
  volumeDidChangeNotifier();
  refreshViews();
}

bool ClipTool::setTrimDepthFromFace(
  const mdl::BrushFaceHandle& faceHandle, const vm::vec3d& hitPoint)
{
  if (!isTrimFaceValid() || !isFaceHandleValid(faceHandle))
  {
    return false;
  }

  const auto& trimFace = m_trimFaceHandle->face();
  const auto* trimNode = m_trimFaceHandle->node();
  const auto trimPlane = trimFace.boundary();
  const vm::vec3d trimNormal = vm::normalize(trimPlane.normal);

  double maxBrushDepth = 0.0;
  for (const auto* v : trimNode->brush().vertices())
  {
    maxBrushDepth = std::max(maxBrushDepth, -trimPlane.point_distance(v->position()));
  }

  auto applyDepth = [&](const double d) {
    if (maxBrushDepth > 0.5 && d >= maxBrushDepth - 0.5)
    {
      m_trimFullDepth = true;
    }
    else
    {
      m_trimFullDepth = false;
      m_trimDepth = std::clamp(d, 1.0, 1024.0);
    }
    parametersDidChangeNotifier();
    volumeDidChangeNotifier();
    refreshViews();
    return true;
  };

  // Case 1: clicked face is on the same brush as the armed trim face
  if (faceHandle.node() == trimNode)
  {
    const vm::vec3d clickedNormal = vm::normalize(faceHandle.face().boundary().normal);
    if (vm::dot(clickedNormal, trimNormal) < -0.85)
    {
      m_trimFullDepth = true;
      parametersDidChangeNotifier();
      volumeDidChangeNotifier();
      refreshViews();
      return true;
    }

    const double d = -trimPlane.point_distance(hitPoint);
    if (d > 0.5)
    {
      m_trimFullDepth = false;
      m_trimDepth = std::clamp(d, 1.0, 1024.0);
      parametersDidChangeNotifier();
      volumeDidChangeNotifier();
      refreshViews();
      return true;
    }
    return false;
  }

  // Case 2: clicked face is on another brush B
  const vm::vec3d clickedNormal = vm::normalize(faceHandle.face().boundary().normal);
  if (std::abs(vm::dot(clickedNormal, trimNormal)) >= 0.85)
  {
    const double d = -trimPlane.point_distance(faceHandle.face().center());
    if (d > 0.5)
    {
      return applyDepth(d);
    }
    // If d <= 0.5 (e.g. clicking the protruding top face of an intersecting brush B
    // above A's top trim face), fall through to compute volumetric overlap depth.
  }

  // Perpendicular/side/angled face of an intersecting brush B whose embedded face may be
  // hidden inside A
  if (
    const auto overlap = mdl::computeBrushOverlap(
      trimNode->brush(), faceHandle.node()->brush(), worldBounds()))
  {
    double maxOverlapDepth = 0.0;
    for (const auto* v : overlap->vertices())
    {
      maxOverlapDepth = std::max(maxOverlapDepth, -trimPlane.point_distance(v->position()));
    }
    if (maxOverlapDepth > 0.5)
    {
      return applyDepth(maxOverlapDepth);
    }
  }

  // Fallback when no volumetric overlap: project hitPoint onto inward normal
  const double d = -trimPlane.point_distance(hitPoint);
  if (d > 0.5)
  {
    m_trimFullDepth = false;
    m_trimDepth = std::clamp(d, 1.0, 1024.0);
    parametersDidChangeNotifier();
    volumeDidChangeNotifier();
    refreshViews();
    return true;
  }

  return false;
}

const std::optional<mdl::BrushFaceHandle>& ClipTool::hoveredTrimFaceHandle() const
{
  return m_hoveredTrimFace;
}

void ClipTool::updateHoveredTrimFace(std::optional<mdl::BrushFaceHandle> faceHandle)
{
  if (m_hoveredTrimFace == faceHandle)
  {
    return;
  }
  m_hoveredTrimFace = std::move(faceHandle);
  refreshViews();
}

std::optional<mdl::BrushFaceHandle> ClipTool::pickAutoTrimFace(
  const mdl::PickResult& pickResult) const
{
  using namespace mdl::HitFilters;
  const auto& map = m_document.map();
  const auto& editorContext = map.editorContext();

  if (map.selection().hasBrushes())
  {
    const mdl::HitFilter isSelectableSelectedBrushFace = [&](const mdl::Hit& hit) {
      if (const auto faceHandle = mdl::hitToFaceHandle(hit))
      {
        const auto* brushNode = faceHandle->node();
        return brushNode != nullptr && brushNode->selected() && !brushNode->locked()
               && editorContext.visible(*brushNode) && editorContext.selectable(*brushNode)
               && editorContext.selectable(*brushNode, faceHandle->face())
               && mdl::findOutermostClosedGroup(brushNode) == nullptr;
      }
      return false;
    };
    const auto& hit =
      pickResult.first(type(mdl::BrushNode::BrushHitType) && isSelectableSelectedBrushFace);
    return mdl::hitToFaceHandle(hit);
  }

  const mdl::HitFilter isSelectableNode = [&](const mdl::Hit& hit) {
    if (const auto faceHandle = mdl::hitToFaceHandle(hit))
    {
      if (!editorContext.selectable(*faceHandle->node(), faceHandle->face()))
      {
        return false;
      }
    }
    if (const auto* node = mdl::hitToNode(hit))
    {
      return editorContext.selectable(*mdl::findOutermostClosedGroupOrNode(node));
    }
    return false;
  };
  const auto& frontHit = pickResult.first(type(mdl::nodeHitType()) && isSelectableNode);
  if (const auto faceHandle = mdl::hitToFaceHandle(frontHit))
  {
    const auto* brushNode = faceHandle->node();
    if (
      brushNode != nullptr && !brushNode->locked() && editorContext.visible(*brushNode)
      && mdl::findOutermostClosedGroup(brushNode) == nullptr)
    {
      return faceHandle;
    }
  }
  return std::nullopt;
}

bool ClipTool::canPerformAutoTrim() const
{
  if (m_dragging || !isTrimFaceValid() || m_trimWidth <= 0.0)
  {
    return false;
  }
  const auto geom = computeAutoTrimGeometry(m_trimFaceHandle->face(), m_trimWidth);
  return geom.valid();
}

bool ClipTool::performAutoTrim()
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

  auto clipBrushByPlane = [&](
                            mdl::Brush& target,
                            const vm::vec3d& origin,
                            const vm::vec3d& outwardNormal) -> bool {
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
      mdl::preserveBrushAttributesAndScale(rearCandidate, origBrush, &face);
      rearBrush = std::move(rearCandidate);
    }
  }

  mdl::Brush centerBrush = frontSlab;
  for (size_t s = 0u; s < m; ++s)
  {
    if (!clipBrushByPlane(centerBrush, geom.inner3D[s], -geom.innerEdgeInwardNormals[s]))
    {
      return false;
    }
  }
  mdl::preserveBrushAttributesAndScale(centerBrush, origBrush, &face);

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
    mdl::preserveBrushAttributesAndScale(trimPiece, origBrush, &face);
    trimBrushes.push_back(std::move(trimPiece));
  }

  auto* parent =
    origBrushNode->parent() ? origBrushNode->parent() : &mdl::parentForNodes(map);

  std::vector<std::unique_ptr<mdl::BrushNode>> ownedNodes;
  std::vector<mdl::Node*> newNodes;
  std::vector<mdl::Node*> trimNodes;
  const size_t totalCount = trimBrushes.size() + 1u + (rearBrush ? 1u : 0u);
  ownedNodes.reserve(totalCount);
  newNodes.reserve(totalCount);
  trimNodes.reserve(trimBrushes.size());

  for (auto& tb : trimBrushes)
  {
    auto node = std::make_unique<mdl::BrushNode>(std::move(tb));
    trimNodes.push_back(node.get());
    ownedNodes.push_back(std::move(node));
  }
  ownedNodes.push_back(std::make_unique<mdl::BrushNode>(std::move(centerBrush)));
  if (rearBrush)
  {
    ownedNodes.push_back(std::make_unique<mdl::BrushNode>(std::move(*rearBrush)));
  }

  const auto ignoreNotifications = kdl::set_temp{m_ignoreNotifications};
  const auto savedTrimFaceHandle = m_trimFaceHandle;
  auto transaction = mdl::Transaction{map, "Auto-Trim Face"};
  m_trimFaceHandle = std::nullopt;
  mdl::deselectAll(map);

  for (auto& ptr : ownedNodes)
  {
    newNodes.push_back(ptr.release());
  }
  // mdl::addNodes transfers unconditional ownership to AddRemoveNodesCommand.
  const auto addedNodes = mdl::addNodes(map, {{parent, newNodes}});
  if (addedNodes.size() != newNodes.size())
  {
    transaction.cancel();
    m_trimFaceHandle = savedTrimFaceHandle;
    return false;
  }

  mdl::removeNodes(map, {origBrushNode});
  mdl::selectNodes(map, trimNodes);
  if (!transaction.commit())
  {
    m_trimFaceHandle = savedTrimFaceHandle;
    return false;
  }

  parametersDidChangeNotifier();
  volumeDidChangeNotifier();
  refreshViews();
  return true;
}

} // namespace tb::ui
