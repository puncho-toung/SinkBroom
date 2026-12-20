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

#include "ui/TwistTool.h"

#include "base/PreferenceManager.h"
#include "gl/Camera.h"
#include "mdl/Brush.h"
#include "mdl/BrushFace.h"
#include "mdl/BrushGeometry.h"
#include "mdl/BrushNode.h"
#include "mdl/EditorContext.h"
#include "mdl/GeometryDeformOps.h"
#include "mdl/Grid.h"
#include "mdl/Hit.h"
#include "mdl/HitFilter.h"
#include "mdl/Map.h"
#include "mdl/Map_Nodes.h"
#include "mdl/Map_Selection.h"
#include "mdl/Node.h"
#include "mdl/NodeContents.h"
#include "mdl/PatchGeometryOps.h"
#include "mdl/PatchNode.h"
#include "mdl/PickResult.h"
#include "mdl/Selection.h"
#include "mdl/Transaction.h"
#include "mdl/WorldNode.h"
#include "prefs/Preferences.h"
#include "render/BrushRenderer.h"
#include "render/PatchRenderer.h"
#include "render/RenderBatch.h"
#include "render/RenderContext.h"
#include "render/RenderService.h"
#include "ui/MapDocument.h"

#include "kd/flat_map.h"
#include "kd/invoke.h"
#include "kd/result.h"

#include "vm/bbox.h"
#include "vm/intersection.h"
#include "vm/plane.h"
#include "vm/scalar.h"
#include "vm/segment.h"
#include "vm/vec.h"

#include <fmt/format.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <unordered_set>

namespace tb::ui
{
namespace
{

constexpr size_t RingSegmentCount = 64u;
constexpr double CornerMergeEps = 0.5;

vm::vec3d safeNormalize(const vm::vec3d& v, const vm::vec3d& fallback = vm::vec3d{0, 0, 1})
{
  return vm::is_zero(v, 1e-6) ? fallback : vm::normalize(v);
}

std::pair<vm::vec3d, vm::vec3d> makePlaneBasis(const vm::vec3d& axisDir)
{
  const vm::vec3d n = safeNormalize(axisDir);
  const vm::vec3d ref =
    std::abs(n.z()) < 0.9 ? vm::vec3d{0.0, 0.0, 1.0} : vm::vec3d{1.0, 0.0, 0.0};
  const vm::vec3d u = safeNormalize(vm::cross(ref, n), vm::vec3d{1.0, 0.0, 0.0});
  const vm::vec3d v = safeNormalize(vm::cross(n, u), vm::vec3d{0.0, 1.0, 0.0});
  return {u, v};
}

std::vector<vm::vec3f> makeRingVertices(
  const vm::vec3d& center, const vm::vec3d& axisDir, const double radius)
{
  const auto [u, v] = makePlaneBasis(axisDir);
  std::vector<vm::vec3f> pts;
  pts.reserve(RingSegmentCount);
  for (size_t i = 0u; i < RingSegmentCount; ++i)
  {
    const double a =
      vm::Cd::two_pi() * (static_cast<double>(i) / static_cast<double>(RingSegmentCount));
    const vm::vec3d p = center + (u * std::cos(a) + v * std::sin(a)) * radius;
    pts.emplace_back(p);
  }
  return pts;
}

} // namespace

const mdl::HitType::Type TwistTool::AnchorHitType = mdl::HitType::freeType();
const mdl::HitType::Type TwistTool::RingHitType = mdl::HitType::freeType();

TwistTool::TwistTool(MapDocument& document)
  : Tool{false}
  , m_document{document}
  , m_brushRenderer{std::make_unique<render::BrushRenderer>()}
  , m_patchRenderer{std::make_unique<render::PatchRenderer>(document.map().editorContext())}
{
}

TwistTool::~TwistTool()
{
  clearPreview();
}

bool TwistTool::doActivate()
{
  connectObservers();
  m_angle = 0.0;
  m_dragging = false;
  m_selectedAnchor = std::nullopt;
  clearPreview();
  resetPivot();
  refreshAnchors();
  if (applies())
  {
    selectDefaultCardinalAnchor(m_axisIdx);
  }
  m_anchorExplicitlySelected = false;
  return true;
}

bool TwistTool::doDeactivate()
{
  m_notifierConnection.disconnect();
  m_dragging = false;
  m_angle = 0.0;
  m_selectedAnchor = std::nullopt;
  m_anchorExplicitlySelected = false;
  m_anchors.clear();
  clearPreview();
  refreshViews();
  return true;
}

const mdl::Grid& TwistTool::grid() const
{
  return m_document.map().grid();
}

bool TwistTool::applies() const
{
  const auto& selection = m_document.map().selection();
  return selection.hasOnlyGeometryNodes();
}

bool TwistTool::dragging() const
{
  return m_dragging;
}

bool TwistTool::hasPreview() const
{
  return !m_previewBrushes.empty() || !m_previewPatches.empty();
}

const std::vector<TwistAnchor>& TwistTool::anchors() const
{
  return m_anchors;
}

const std::optional<TwistAnchor>& TwistTool::selectedAnchor() const
{
  return m_selectedAnchor;
}

bool TwistTool::hasExplicitlySelectedAnchor() const
{
  return m_anchorExplicitlySelected && m_selectedAnchor.has_value();
}

void TwistTool::selectAnchor(const TwistAnchor& anchor)
{
  m_selectedAnchor = anchor;
  m_anchorExplicitlySelected = true;
  m_axisDir = safeNormalize(anchor.axis);
  m_axisIdx = vm::find_abs_max_component(m_axisDir);
  if (const auto bounds = m_document.map().selectionBounds())
  {
    const vm::vec3d boundsCenter = bounds->center();
    m_pivot =
      boundsCenter + m_axisDir * vm::dot(anchor.position - boundsCenter, m_axisDir);
  }
  else
  {
    m_pivot = anchor.position;
  }
  recomputeWidgetGeometry();
  if (std::abs(m_angle) > 1e-6)
  {
    updatePreview();
  }
  parametersDidChangeNotifier();
  refreshViews();
}

void TwistTool::clearSelectedAnchor()
{
  m_anchorExplicitlySelected = false;
  if (!m_selectedAnchor)
  {
    return;
  }
  m_selectedAnchor = std::nullopt;
  m_angle = 0.0;
  clearPreview();
  resetPivot();
  parametersDidChangeNotifier();
  refreshViews();
}

const vm::vec3d& TwistTool::axisDir() const
{
  return m_axisDir;
}

const vm::vec3d& TwistTool::widgetCenter() const
{
  return m_widgetCenter;
}

double TwistTool::footprintRadius() const
{
  return m_footprintRadius;
}

double TwistTool::ringRadius() const
{
  return m_ringRadius;
}

size_t TwistTool::axis() const
{
  return m_axisIdx;
}

void TwistTool::setAxis(const size_t axisIdx)
{
  const size_t clamped = std::min<size_t>(axisIdx, 2u);
  selectDefaultCardinalAnchor(clamped);
}

double TwistTool::angle() const
{
  return m_angle;
}

void TwistTool::setAngle(const double angleRadians)
{
  if (!m_selectedAnchor)
  {
    selectDefaultCardinalAnchor(m_axisIdx);
  }
  if (std::abs(m_angle - angleRadians) > 1e-6)
  {
    m_angle = angleRadians;
    updatePreview();
    parametersDidChangeNotifier();
    refreshViews();
  }
}

int TwistTool::slices() const
{
  return m_slices;
}

void TwistTool::setSlices(const int slices)
{
  const int clamped = std::clamp(slices, MinSlices, MaxSlices);
  if (m_slices != clamped)
  {
    m_slices = clamped;
    updatePreview();
    parametersDidChangeNotifier();
    refreshViews();
  }
}

bool TwistTool::centered() const
{
  return m_centered;
}

void TwistTool::setCentered(const bool centered)
{
  if (m_centered != centered)
  {
    m_centered = centered;
    updatePreview();
    parametersDidChangeNotifier();
    refreshViews();
  }
}

bool TwistTool::snapToGrid() const
{
  return m_snapToGrid;
}

void TwistTool::setSnapToGrid(const bool snapToGrid)
{
  if (m_snapToGrid != snapToGrid)
  {
    m_snapToGrid = snapToGrid;
    updatePreview();
    parametersDidChangeNotifier();
    refreshViews();
  }
}

vm::vec3d TwistTool::pivot() const
{
  return m_pivot;
}

void TwistTool::setPivot(const vm::vec3d& pivot)
{
  m_pivot = pivot;
  if (m_selectedAnchor)
  {
    m_selectedAnchor->position = pivot;
  }
  recomputeWidgetGeometry();
  updatePreview();
  refreshViews();
}

void TwistTool::resetPivot()
{
  const auto& map = m_document.map();
  if (const auto bounds = map.selectionBounds())
  {
    m_pivot = map.grid().snap(bounds->center());
  }
  else
  {
    m_pivot = vm::vec3d{0.0, 0.0, 0.0};
  }
  recomputeWidgetGeometry();
}

std::optional<mdl::Hit> TwistTool::pick(
  const vm::ray3d& pickRay, const gl::Camera& camera, const double handleRadius) const
{
  // 1. Selected single-axis orthogonal ring has top pick priority
  if (m_selectedAnchor)
  {
    if (const auto t =
          vm::intersect_ray_plane(pickRay, vm::plane3d{m_widgetCenter, m_axisDir}))
    {
      const vm::vec3d hitPt = vm::point_at_distance(pickRay, *t);
      const double radial = vm::distance(hitPt, m_widgetCenter);
      const double worldTol = camera.perspectiveProjection()
                                ? std::max(
                                    handleRadius * 1.5,
                                    vm::distance(hitPt, vm::vec3d{camera.position()}) * 0.025)
                                : std::max(
                                    handleRadius * 1.5,
                                    handleRadius * 1.5 / std::max(0.05, double(camera.zoom())));
      if (std::abs(radial - m_ringRadius) <= worldTol)
      {
        return mdl::Hit{RingHitType, *t, hitPt, *m_selectedAnchor};
      }
    }

    // Grazing / orthographic edge-on fallback: pick ring polyline segments directly
    const auto pts = makeRingVertices(m_widgetCenter, m_axisDir, m_ringRadius);
    std::optional<mdl::Hit> bestRingSeg;
    double bestRingDist = std::numeric_limits<double>::max();
    for (size_t i = 0u; i < pts.size(); ++i)
    {
      const vm::segment3d seg{
        vm::vec3d{pts[i]}, vm::vec3d{pts[(i + 1u) % pts.size()]}};
      if (const auto d = camera.pickLineSegmentHandle(pickRay, seg, handleRadius * 1.35))
      {
        if (*d < bestRingDist)
        {
          bestRingDist = *d;
          bestRingSeg = mdl::Hit{
            RingHitType, *d, vm::point_at_distance(pickRay, *d), *m_selectedAnchor};
        }
      }
    }
    if (bestRingSeg)
    {
      return bestRingSeg;
    }
  }

  // 2. Corner & face vertex anchors
  std::optional<mdl::Hit> bestAnchorHit;
  double bestDist = std::numeric_limits<double>::max();
  for (const auto& anchor : m_anchors)
  {
    if (const auto d = camera.pickPointHandle(pickRay, anchor.position, handleRadius * 1.35))
    {
      if (*d < bestDist)
      {
        bestDist = *d;
        bestAnchorHit =
          mdl::Hit{AnchorHitType, *d, vm::point_at_distance(pickRay, *d), anchor};
      }
    }
  }
  return bestAnchorHit;
}

void TwistTool::beginTwistDrag()
{
  if (!m_selectedAnchor)
  {
    selectDefaultCardinalAnchor(m_axisIdx);
  }
  m_dragging = true;
}

void TwistTool::applyTwistDrag(const double angleRadians)
{
  if (!m_selectedAnchor)
  {
    selectDefaultCardinalAnchor(m_axisIdx);
  }
  m_angle = angleRadians;
  updatePreview();
  parametersDidChangeNotifier();
  refreshViews();
}

void TwistTool::applyTwistDrag(const size_t axisIdx, const double angleRadians)
{
  const size_t clamped = std::min<size_t>(axisIdx, 2u);
  if (!m_selectedAnchor || m_axisIdx != clamped)
  {
    selectDefaultCardinalAnchor(clamped);
  }
  m_angle = angleRadians;
  updatePreview();
  parametersDidChangeNotifier();
  refreshViews();
}

bool TwistTool::commitTwist()
{
  const auto resetDrag = kdl::invoke_later{[this]() { m_dragging = false; }};
  m_dragging = true;
  if (std::abs(m_angle) <= 1e-6)
  {
    clearPreview();
    refreshViews();
    return false;
  }

  if (!hasPreview())
  {
    updatePreview();
  }

  if (!hasPreview())
  {
    m_angle = 0.0;
    parametersDidChangeNotifier();
    refreshViews();
    return false;
  }

  auto& map = m_document.map();

  std::vector<std::pair<mdl::Node*, mdl::NodeContents>> inPlaceUpdates;
  std::vector<std::pair<mdl::Node*, std::vector<std::unique_ptr<mdl::BrushNode>>>>
    pendingSlabsByParent;
  std::vector<mdl::Node*> nodesToRemove;
  std::vector<mdl::Node*> nodesToSelect;
  bool topologyChanged = false;

  for (auto& [origBrush, slabNodes] : m_previewBrushes)
  {
    if (!origBrush || slabNodes.empty())
    {
      continue;
    }

    if (slabNodes.size() == 1u)
    {
      inPlaceUpdates.emplace_back(origBrush, mdl::NodeContents{slabNodes[0]->brush()});
      nodesToSelect.push_back(origBrush);
    }
    else
    {
      topologyChanged = true;
      auto* parent =
        origBrush->parent() ? origBrush->parent() : &mdl::parentForNodes(map);
      pendingSlabsByParent.emplace_back(parent, std::move(slabNodes));
      nodesToRemove.push_back(origBrush);
    }
  }

  for (auto& [origPatch, previewPatch] : m_previewPatches)
  {
    if (origPatch && previewPatch)
    {
      inPlaceUpdates.emplace_back(origPatch, mdl::NodeContents{previewPatch->patch()});
      nodesToSelect.push_back(origPatch);
    }
  }

  clearPreview();

  if (inPlaceUpdates.empty() && nodesToRemove.empty())
  {
    m_angle = 0.0;
    parametersDidChangeNotifier();
    refreshViews();
    return false;
  }

  auto transaction = mdl::Transaction{map, "Twist Geometry"};
  bool ok = true;
  if (!inPlaceUpdates.empty())
  {
    ok = mdl::updateNodeContents(map, "Twist Geometry", std::move(inPlaceUpdates)) && ok;
  }
  if (ok && topologyChanged && !nodesToRemove.empty())
  {
    kdl::flat_map<mdl::Node*, std::vector<mdl::Node*>> nodesToAdd;
    size_t expectedAdded = 0u;
    for (auto& [parent, slabVec] : pendingSlabsByParent)
    {
      auto& dest = nodesToAdd[parent];
      for (auto& slabPtr : slabVec)
      {
        dest.push_back(slabPtr.release());
        ++expectedAdded;
      }
    }

    mdl::deselectAll(map);
    const auto added = mdl::addNodes(map, nodesToAdd);
    if (added.size() != expectedAdded)
    {
      ok = false;
    }
    else
    {
      mdl::removeNodes(map, nodesToRemove);
      for (auto* node : added)
      {
        nodesToSelect.push_back(node);
      }
      std::erase_if(nodesToSelect, [&](mdl::Node* n) {
        return std::ranges::find(nodesToRemove, n) != nodesToRemove.end();
      });
      if (!nodesToSelect.empty())
      {
        mdl::selectNodes(map, nodesToSelect);
      }
    }
  }

  if (ok)
  {
    ok = transaction.commit();
  }
  else
  {
    transaction.cancel();
  }

  m_angle = 0.0;
  m_selectedAnchor = std::nullopt;
  m_anchorExplicitlySelected = false;
  resetPivot();
  refreshAnchors();
  parametersDidChangeNotifier();
  refreshViews();
  return ok;
}

void TwistTool::cancelTwistDrag()
{
  m_dragging = false;
  m_angle = 0.0;
  clearPreview();
  parametersDidChangeNotifier();
  refreshViews();
}

void TwistTool::reset()
{
  m_dragging = false;
  m_angle = 0.0;
  m_selectedAnchor = std::nullopt;
  m_anchorExplicitlySelected = false;
  clearPreview();
  resetPivot();
  refreshAnchors();
  parametersDidChangeNotifier();
  refreshViews();
}

bool TwistTool::cancel()
{
  if (m_dragging || std::abs(m_angle) > 1e-6 || hasPreview())
  {
    cancelTwistDrag();
    return true;
  }
  if (m_anchorExplicitlySelected && m_selectedAnchor)
  {
    clearSelectedAnchor();
    return true;
  }
  return false;
}

void TwistTool::render(
  render::RenderContext& renderContext,
  render::RenderBatch& renderBatch,
  const mdl::PickResult& pickResult) const
{
  if (hasPreview())
  {
    if (!m_previewBrushes.empty())
    {
      m_brushRenderer->setFaceColor(pref(Preferences::FaceColor));
      m_brushRenderer->setEdgeColor(pref(Preferences::SelectedEdgeColor));
      m_brushRenderer->setShowEdges(true);
      m_brushRenderer->setShowOccludedEdges(true);
      m_brushRenderer->setOccludedEdgeColor(RgbaF{
        pref(Preferences::SelectedEdgeColor).to<RgbF>(),
        pref(Preferences::OccludedSelectedEdgeAlpha)});
      m_brushRenderer->setTint(true);
      m_brushRenderer->setTintColor(pref(Preferences::SelectedFaceColor));
      m_brushRenderer->render(renderContext, renderBatch);
    }

    if (!m_previewPatches.empty())
    {
      m_patchRenderer->setDefaultColor(pref(Preferences::FaceColor));
      m_patchRenderer->setEdgeColor(pref(Preferences::SelectedEdgeColor));
      m_patchRenderer->setShowEdges(true);
      m_patchRenderer->setShowOccludedEdges(true);
      m_patchRenderer->setOccludedEdgeColor(RgbaF{
        pref(Preferences::SelectedEdgeColor).to<RgbF>(),
        pref(Preferences::OccludedSelectedEdgeAlpha)});
      m_patchRenderer->setTint(true);
      m_patchRenderer->setTintColor(pref(Preferences::SelectedFaceColor));
      m_patchRenderer->renderOpaque(renderContext, renderBatch);
      m_patchRenderer->renderTransparent(renderContext, renderBatch);
    }
  }

  auto renderService = render::RenderService{renderContext, renderBatch};
  renderService.setShowOccludedObjects();

  using namespace mdl::HitFilters;
  const auto& hoveredHit =
    pickResult.first(type(AnchorHitType | RingHitType));
  const std::optional<TwistAnchor> hoveredAnchor =
    hoveredHit.isMatch() && hoveredHit.hasType(AnchorHitType)
      ? std::optional<TwistAnchor>{hoveredHit.target<TwistAnchor>()}
      : std::nullopt;
  const bool ringHovered =
    m_dragging || (hoveredHit.isMatch() && hoveredHit.hasType(RingHitType));

  // Highlight corner vertices & face centers
  std::vector<vm::vec3f> cornerHandles;
  std::vector<vm::vec3f> faceHandles;
  for (const auto& anchor : m_anchors)
  {
    if (anchor.kind == TwistAnchorKind::Corner)
    {
      cornerHandles.emplace_back(anchor.position);
    }
    else if (anchor.kind == TwistAnchorKind::Face)
    {
      faceHandles.emplace_back(anchor.position);
    }
  }

  if (!cornerHandles.empty())
  {
    renderService.setForegroundColor(Color{RgbaF{0.35f, 0.85f, 1.0f, 1.0f}});
    renderService.renderHandles(cornerHandles);
  }
  if (!faceHandles.empty())
  {
    renderService.setForegroundColor(Color{RgbaF{1.0f, 0.82f, 0.25f, 1.0f}});
    renderService.renderHandles(faceHandles);
  }

  if (hoveredAnchor && !m_dragging)
  {
    renderService.setForegroundColor(pref(Preferences::SelectedHandleColor));
    renderService.renderHandleHighlight(vm::vec3f{hoveredAnchor->position});

    if (!m_selectedAnchor)
    {
      const auto previewGeom = computeWidgetGeometryFor(
        hoveredAnchor->position, hoveredAnchor->axis, hoveredAnchor->kind);

      const Color previewAxisColor{RgbaF{0.15f, 0.95f, 0.25f, 0.6f}};
      renderService.setForegroundColor(previewAxisColor);
      const vm::vec3d spanVec = previewGeom.axisLineEnd - previewGeom.axisLineStart;
      const double totalLen = vm::length(spanVec);
      if (totalLen > 1e-3)
      {
        const vm::vec3d stepDir = spanVec / totalLen;
        constexpr double dashLen = 6.0;
        constexpr double gapLen = 4.0;
        std::vector<vm::vec3f> dashVerts;
        for (double s = 0.0; s < totalLen; s += dashLen + gapLen)
        {
          const double e = std::min(totalLen, s + dashLen);
          dashVerts.emplace_back(previewGeom.axisLineStart + stepDir * s);
          dashVerts.emplace_back(previewGeom.axisLineStart + stepDir * e);
        }
        renderService.setLineWidth(1.5f);
        renderService.renderLines(dashVerts);
      }

      const Color previewRingColor{RgbaF{0.95f, 0.18f, 0.18f, 0.5f}};
      renderService.setForegroundColor(previewRingColor);
      renderService.setLineWidth(1.5f);
      renderService.renderPolygonOutline(makeRingVertices(
        previewGeom.widgetCenter, previewGeom.axisDir, previewGeom.ringRadius));
    }
  }

  if (m_selectedAnchor)
  {
    const auto [u, v] = makePlaneBasis(m_axisDir);

    // Green dashed axis passing through the green selected vertex/face dot
    const Color greenAxisColor{RgbaF{0.15f, 0.95f, 0.25f, 0.95f}};
    renderService.setForegroundColor(greenAxisColor);
    renderService.renderHandleHighlight(vm::vec3f{m_pivot});

    const vm::vec3d spanVec = m_axisLineEnd - m_axisLineStart;
    const double totalLen = vm::length(spanVec);
    if (totalLen > 1e-3)
    {
      const vm::vec3d stepDir = spanVec / totalLen;
      constexpr double dashLen = 6.0;
      constexpr double gapLen = 4.0;
      std::vector<vm::vec3f> dashVerts;
      for (double s = 0.0; s < totalLen; s += dashLen + gapLen)
      {
        const double e = std::min(totalLen, s + dashLen);
        dashVerts.emplace_back(m_axisLineStart + stepDir * s);
        dashVerts.emplace_back(m_axisLineStart + stepDir * e);
      }
      renderService.setLineWidth(2.0f);
      renderService.renderLines(dashVerts);
    }

    // Red single-axis rotation ring centered at the selected anchor encompassing the
    // full projected footprint underneath
    const Color ringColor =
      ringHovered ? pref(Preferences::SelectedHandleColor)
                  : Color{RgbaF{0.95f, 0.18f, 0.18f, 1.0f}};
    renderService.setForegroundColor(ringColor);
    renderService.setLineWidth(ringHovered ? 3.0f : 2.0f);
    renderService.renderPolygonOutline(
      makeRingVertices(m_widgetCenter, m_axisDir, m_ringRadius));

    // Red dashed radial line from the green center out to the red ring edge
    constexpr size_t radialDashes = 8u;
    std::vector<vm::vec3f> radDashVerts;
    radDashVerts.reserve(radialDashes * 2u);
    for (size_t i = 0u; i < radialDashes; ++i)
    {
      const double t0 = static_cast<double>(i) / static_cast<double>(radialDashes);
      const double t1 = (static_cast<double>(i) + 0.55) / static_cast<double>(radialDashes);
      radDashVerts.emplace_back(m_widgetCenter + u * (m_ringRadius * t0));
      radDashVerts.emplace_back(m_widgetCenter + u * (m_ringRadius * t1));
    }
    renderService.setLineWidth(1.5f);
    renderService.renderLines(radDashVerts);

    if (std::abs(m_angle) > 1e-4)
    {
      const vm::vec3d armEnd =
        m_widgetCenter + (u * std::cos(m_angle) + v * std::sin(m_angle)) * m_ringRadius;
      renderService.setLineWidth(2.5f);
      renderService.renderLine(vm::vec3f{m_widgetCenter}, vm::vec3f{armEnd});
    }
  }

  if (hasPreview())
  {
    renderService.setForegroundColor(pref(Preferences::InfoOverlayTextColor));
    renderService.setBackgroundColor(pref(Preferences::InfoOverlayBackgroundColor));
    renderService.renderHeadsUp(fmt::format(
      "Twist: {:.1f} deg ({} slices{}, R={:.0f})",
      vm::to_degrees(m_angle),
      m_slices,
      m_snapToGrid ? ", Grid" : "",
      m_ringRadius));
  }
}

void TwistTool::refreshAnchors()
{
  m_anchors.clear();
  const auto& map = m_document.map();
  const auto& selection = map.selection();
  const auto& editorContext = map.editorContext();

  const vm::vec3d selCenter =
    map.selectionBounds() ? map.selectionBounds()->center() : vm::vec3d{0.0, 0.0, 0.0};

  struct CornerAccum
  {
    vm::vec3d position;
    vm::vec3d normalSum{0.0, 0.0, 0.0};
  };
  std::vector<CornerAccum> corners;

  for (auto* brushNode : selection.brushes)
  {
    if (!brushNode || !editorContext.visible(*brushNode) || brushNode->locked())
    {
      continue;
    }

    for (const auto& face : brushNode->brush().faces())
    {
      m_anchors.push_back(TwistAnchor{
        face.boundsCenter(), safeNormalize(face.normal()), TwistAnchorKind::Face});
    }

    for (const auto* vertex : brushNode->brush().vertices())
    {
      const vm::vec3d pos = vertex->position();
      vm::vec3d vertNormSum{0.0, 0.0, 0.0};
      for (const auto* incFace : brushNode->brush().incidentFaces(vertex))
      {
        vertNormSum = vertNormSum + safeNormalize(incFace->normal());
      }

      auto it = std::ranges::find_if(corners, [&](const auto& c) {
        return vm::distance(c.position, pos) <= CornerMergeEps;
      });
      if (it == corners.end())
      {
        corners.push_back(CornerAccum{pos, vertNormSum});
      }
      else
      {
        it->normalSum = it->normalSum + vertNormSum;
      }
    }
  }

  for (const auto& c : corners)
  {
    const vm::vec3d fallback = safeNormalize(c.position - selCenter);
    const vm::vec3d axis = safeNormalize(c.normalSum, fallback);
    m_anchors.push_back(TwistAnchor{c.position, axis, TwistAnchorKind::Corner});
  }

  for (auto* patchNode : selection.patches)
  {
    if (!patchNode || !editorContext.visible(*patchNode) || patchNode->locked())
    {
      continue;
    }
    const auto& patch = patchNode->patch();
    const vm::vec3d domN = mdl::patchDominantNormal(patch);
    const size_t rows = patch.pointRowCount();
    const size_t cols = patch.pointColumnCount();
    if (rows >= 3u && cols >= 3u)
    {
      m_anchors.push_back(TwistAnchor{
        patch.controlPoint(rows / 2u, cols / 2u).xyz(), domN, TwistAnchorKind::Face});
      const std::array<std::pair<size_t, size_t>, 4> cornerIdx{{
        {0u, 0u},
        {0u, cols - 1u},
        {rows - 1u, 0u},
        {rows - 1u, cols - 1u},
      }};
      for (const auto& [r, c] : cornerIdx)
      {
        m_anchors.push_back(
          TwistAnchor{patch.controlPoint(r, c).xyz(), domN, TwistAnchorKind::Corner});
      }
    }
  }
}

TwistTool::WidgetGeometry TwistTool::computeWidgetGeometryFor(
  const vm::vec3d& pivot, const vm::vec3d& axisDir, const TwistAnchorKind kind) const
{
  WidgetGeometry geom;
  geom.axisDir = safeNormalize(axisDir);

  const auto& map = m_document.map();
  const auto& selection = map.selection();

  double minAxial = std::numeric_limits<double>::max();
  double maxAxial = std::numeric_limits<double>::lowest();
  double maxRadial = 0.0;
  bool anyPoint = false;

  auto accumulatePoint = [&](const vm::vec3d& q) {
    anyPoint = true;
    const vm::vec3d rel = q - pivot;
    const double axial = vm::dot(rel, geom.axisDir);
    const vm::vec3d radialVec = rel - geom.axisDir * axial;
    minAxial = std::min(minAxial, axial);
    maxAxial = std::max(maxAxial, axial);
    maxRadial = std::max(maxRadial, vm::length(radialVec));
  };

  for (const auto* brushNode : selection.brushes)
  {
    if (!brushNode || brushNode->locked())
    {
      continue;
    }
    for (const auto* v : brushNode->brush().vertices())
    {
      accumulatePoint(v->position());
    }
  }

  for (const auto* patchNode : selection.patches)
  {
    if (!patchNode || patchNode->locked())
    {
      continue;
    }
    for (const auto& cp : patchNode->patch().controlPoints())
    {
      accumulatePoint(cp.xyz());
    }
  }

  if (!anyPoint)
  {
    geom.minProj = -1.0;
    geom.maxProj = 1.0;
    geom.footprintRadius = 16.0;
    geom.ringRadius = 16.0;
    geom.widgetCenter = pivot;
    geom.axisLineStart = pivot - geom.axisDir * 24.0;
    geom.axisLineEnd = pivot + geom.axisDir * 32.0;
    return geom;
  }

  const double pivotProj = vm::dot(pivot, geom.axisDir);
  geom.minProj = pivotProj + minAxial;
  geom.maxProj = pivotProj + maxAxial;
  geom.footprintRadius = maxRadial;
  geom.ringRadius = std::max(16.0, geom.footprintRadius * 1.02);

  // Place rotation ring directly on/centered at the selected vertex or face center
  const double faceOffset = (kind == TwistAnchorKind::Corner) ? 0.0 : 0.5;
  geom.widgetCenter = pivot + geom.axisDir * faceOffset;
  geom.axisLineStart = pivot + geom.axisDir * (minAxial - 24.0);
  geom.axisLineEnd = pivot + geom.axisDir * (std::max(0.0, maxAxial) + 32.0);
  return geom;
}

void TwistTool::recomputeWidgetGeometry()
{
  const auto kind =
    m_selectedAnchor ? m_selectedAnchor->kind : TwistAnchorKind::CardinalAxis;
  const auto geom = computeWidgetGeometryFor(m_pivot, m_axisDir, kind);
  m_minProj = geom.minProj;
  m_maxProj = geom.maxProj;
  m_footprintRadius = geom.footprintRadius;
  m_ringRadius = geom.ringRadius;
  m_widgetCenter = geom.widgetCenter;
  m_axisLineStart = geom.axisLineStart;
  m_axisLineEnd = geom.axisLineEnd;
}

void TwistTool::selectDefaultCardinalAnchor(const size_t axisIdx)
{
  const size_t ax = std::min<size_t>(axisIdx, 2u);
  vm::vec3d dir{0.0, 0.0, 0.0};
  dir[ax] = 1.0;

  vm::vec3d pos{0.0, 0.0, 0.0};
  if (const auto bounds = m_document.map().selectionBounds())
  {
    pos = bounds->center();
    pos[ax] = bounds->max[ax];
  }
  selectAnchor(TwistAnchor{pos, dir, TwistAnchorKind::CardinalAxis});
}

void TwistTool::updatePreview()
{
  clearPreview();

  if (std::abs(m_angle) <= 1e-6)
  {
    return;
  }

  if (!m_selectedAnchor)
  {
    selectDefaultCardinalAnchor(m_axisIdx);
  }

  const auto& map = m_document.map();
  const auto& selection = map.selection();
  const auto bounds = map.selectionBounds();
  if (!bounds)
  {
    return;
  }

  const double minProj = m_minProj;
  const double maxProj = m_maxProj;
  const double gridStep = mdl::Grid::actualSize(map.grid().size());
  const auto mapFormat = map.worldNode().mapFormat();
  const auto& worldBounds = map.worldBounds();
  const vm::vec3d center = m_pivot;

  for (auto* brushNode : selection.brushes)
  {
    if (!brushNode || brushNode->locked())
    {
      continue;
    }

    auto slabs = mdl::twistBrush(
      brushNode->brush(),
      m_axisDir,
      center,
      minProj,
      maxProj,
      m_angle,
      m_slices,
      m_centered,
      m_snapToGrid,
      gridStep,
      mapFormat,
      worldBounds);
    if (!slabs.empty())
    {
      auto& dest =
        m_previewBrushes
          .emplace_back(brushNode, std::vector<std::unique_ptr<mdl::BrushNode>>{})
          .second;
      for (auto& slab : slabs)
      {
        auto node = std::make_unique<mdl::BrushNode>(std::move(slab));
        m_brushRenderer->addBrush(*node);
        dest.push_back(std::move(node));
      }
    }
  }

  for (auto* patchNode : selection.patches)
  {
    if (!patchNode || patchNode->locked())
    {
      continue;
    }

    mdl::twistPatch(
      patchNode->patch(),
      m_axisDir,
      center,
      minProj,
      maxProj,
      m_angle,
      m_centered,
      m_snapToGrid,
      gridStep,
      worldBounds)
      | kdl::transform([&](mdl::BezierPatch twistedPatch) {
          auto node = std::make_unique<mdl::PatchNode>(std::move(twistedPatch));
          m_patchRenderer->addPatch(*node);
          m_previewPatches.emplace_back(patchNode, std::move(node));
        })
      | kdl::transform_error([](const Error&) {});
  }
}

void TwistTool::clearPreview()
{
  m_brushRenderer->clear();
  m_patchRenderer->clear();
  m_previewBrushes.clear();
  m_previewPatches.clear();
}

void TwistTool::connectObservers()
{
  m_notifierConnection += m_document.documentWasLoadedNotifier.connect(
    this, &TwistTool::documentWasLoaded);
  m_notifierConnection += m_document.selectionDidChangeNotifier.connect(
    this, &TwistTool::selectionDidChange);
  m_notifierConnection += m_document.nodesWillBeRemovedNotifier.connect(
    this, &TwistTool::nodesWillBeRemoved);
  m_notifierConnection +=
    m_document.nodesDidChangeNotifier.connect(this, &TwistTool::nodesDidChange);
  m_notifierConnection += m_document.nodeLockingDidChangeNotifier.connect(
    this, &TwistTool::nodeStateDidChange);
  m_notifierConnection += m_document.nodeVisibilityDidChangeNotifier.connect(
    this, &TwistTool::nodeStateDidChange);
  m_notifierConnection += m_document.editorContextDidChangeNotifier.connect(
    this, &TwistTool::editorContextDidChange);
  m_notifierConnection += m_document.materialCollectionsWillChangeNotifier.connect(
    this, &TwistTool::materialCollectionsWillChange);
  m_notifierConnection += m_document.materialCollectionsDidChangeNotifier.connect(
    this, &TwistTool::materialCollectionsDidChange);
  m_notifierConnection +=
    m_document.gridDidChangeNotifier.connect(this, &TwistTool::gridDidChange);
}

void TwistTool::documentWasLoaded()
{
  m_restorePreviewAfterMaterialChange = false;
  reset();
}

void TwistTool::selectionDidChange(const mdl::SelectionChange&)
{
  if (!m_dragging)
  {
    m_angle = 0.0;
    m_selectedAnchor = std::nullopt;
    m_anchorExplicitlySelected = false;
    clearPreview();
    resetPivot();
    refreshAnchors();
    parametersDidChangeNotifier();
    refreshViews();
  }
}

void TwistTool::nodesWillBeRemoved(const std::vector<mdl::Node*>&)
{
  if (!m_dragging)
  {
    m_angle = 0.0;
    clearPreview();
    resetPivot();
    refreshAnchors();
    parametersDidChangeNotifier();
    refreshViews();
  }
}

void TwistTool::nodesDidChange(const std::vector<mdl::Node*>&)
{
  if (!m_dragging)
  {
    if (hasPreview())
    {
      m_angle = 0.0;
      clearPreview();
      parametersDidChangeNotifier();
    }
    resetPivot();
    refreshAnchors();
    refreshViews();
  }
}

void TwistTool::nodeStateDidChange(const std::vector<mdl::Node*>&)
{
  if (!m_dragging)
  {
    if (hasPreview())
    {
      m_angle = 0.0;
      clearPreview();
      parametersDidChangeNotifier();
    }
    resetPivot();
    refreshAnchors();
    refreshViews();
  }
}

void TwistTool::editorContextDidChange()
{
  if (!m_dragging)
  {
    if (hasPreview())
    {
      m_angle = 0.0;
      clearPreview();
      parametersDidChangeNotifier();
    }
    resetPivot();
    refreshAnchors();
    refreshViews();
  }
}

void TwistTool::materialCollectionsWillChange()
{
  m_restorePreviewAfterMaterialChange = hasPreview();
  clearPreview();
}

void TwistTool::materialCollectionsDidChange()
{
  if (m_restorePreviewAfterMaterialChange)
  {
    m_restorePreviewAfterMaterialChange = false;
    if (std::abs(m_angle) > 1e-6)
    {
      updatePreview();
    }
  }
  refreshViews();
}

void TwistTool::gridDidChange()
{
  if (m_snapToGrid && hasPreview() && std::abs(m_angle) > 1e-6)
  {
    updatePreview();
    refreshViews();
  }
}

} // namespace tb::ui
