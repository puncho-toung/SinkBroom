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

#include "base/Logger.h"
#include "base/PreferenceManager.h"
#include "gl/Camera.h"
#include "mdl/BrushBooleanOps.h"
#include "mdl/BrushBuilder.h"
#include "mdl/BrushFace.h"
#include "mdl/BrushGeometry.h"
#include "mdl/BrushNode.h"
#include "mdl/EditorContext.h"
#include "mdl/GameConfig.h"
#include "mdl/GameInfo.h"
#include "mdl/Hit.h"
#include "mdl/HitFilter.h"
#include "mdl/Map.h"
#include "mdl/Map_Hotspots.h"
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
#include "mdl/Transaction.h"
#include "mdl/WorldNode.h"
#include "prefs/Preferences.h"
#include "render/BrushRenderer.h"
#include "render/RenderBatch.h"
#include "render/RenderContext.h"
#include "render/RenderService.h"
#include "render/SelectionBoundsRenderer.h"
#include "ui/MapDocument.h"

#include "kd/flat_map.h"
#include "kd/result.h"
#include "kd/set_temp.h"

#include "vm/intersection.h"
#include "vm/mat_ext.h"
#include "vm/plane.h"
#include "vm/ray.h"

#include <fmt/format.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <unordered_set>
#include <variant>

namespace tb::ui
{
using namespace clip_tool_detail;

void ClipTool::renderPolygon2D(
  render::RenderContext& renderContext,
  render::RenderBatch& renderBatch,
  const mdl::PickResult& pickResult,
  const std::optional<vm::ray3d>& pickRay,
  const bool shiftDown) const
{
  if (!m_extrudePreviewNodes.empty())
  {
    m_volumeBrushRenderer->setFaceColor(pref(Preferences::ClipFaceColor));
    m_volumeBrushRenderer->setEdgeColor(pref(Preferences::ClipHandleColor));
    m_volumeBrushRenderer->setShowEdges(true);
    m_volumeBrushRenderer->setShowOccludedEdges(true);
    m_volumeBrushRenderer->setOccludedEdgeColor(RgbaF{
      pref(Preferences::ClipHandleColor).to<RgbF>(),
      pref(Preferences::OccludedSelectedEdgeAlpha)});
    m_volumeBrushRenderer->setTint(true);
    m_volumeBrushRenderer->setTintColor(RgbaF{0.95f, 0.35f, 0.15f, 0.38f});
    m_volumeBrushRenderer->setForceTransparent(true);
    m_volumeBrushRenderer->setTransparencyAlpha(0.38f);
    m_volumeBrushRenderer->render(renderContext, renderBatch);

    if (m_extrudePreviewBounds)
    {
      auto boundsRenderer = render::SelectionBoundsRenderer{*m_extrudePreviewBounds};
      boundsRenderer.render(renderContext, renderBatch);
    }
  }

  auto renderService = render::RenderService{renderContext, renderBatch};
  renderService.setShowOccludedObjects();

  // Translucent fill of decomposed convex parts (handles arbitrary concave shapes!)
  if (m_polygonDecomp)
  {
    bool shiftHighlighted = false;
    if (shiftDown && pickRay && m_polygonPlane)
    {
      if (const auto dist = vm::intersect_ray_plane(*pickRay, *m_polygonPlane))
      {
        const auto hitPt = vm::point_at_distance(*pickRay, *dist);
        const auto hit2D = m_polygonDecomp->frame.to2D(hitPt);
        shiftHighlighted = mdl::pointInPolygon2D(hit2D, m_polygonDecomp->outer2D);
      }
    }

    const float fillAlpha = shiftHighlighted ? 0.45f : 0.22f;
    renderService.setForegroundColor(
      RgbaF{0.95f, 0.35f, 0.15f, fillAlpha});

    const vm::vec3d lift = m_polygonDecomp->frame.normal * 0.15;
    for (const auto& part : m_polygonDecomp->convexParts2D)
    {
      if (part.size() < 3u)
      {
        continue;
      }
      std::vector<vm::vec3f> verts;
      verts.reserve(part.size());
      for (const auto& q : part)
      {
        verts.emplace_back(m_polygonDecomp->frame.to3D(q) + lift);
      }
      renderService.renderFilledPolygon(verts);
      std::ranges::reverse(verts);
      renderService.renderFilledPolygon(verts);
    }
  }

  // Perimeter edges
  const size_t n = m_polygonPoints.size();
  const auto edgeColor =
    m_polygonError.empty() ? pref(Preferences::ClipHandleColor) : RgbaF{1.0f, 0.25f, 0.2f, 1.0f};
  renderService.setForegroundColor(edgeColor);
  renderService.setLineWidth(2.0f);
  for (size_t i = 0u; i + 1u < n; ++i)
  {
    renderService.renderLine(
      vm::vec3f{m_polygonPoints[i]}, vm::vec3f{m_polygonPoints[i + 1u]});
  }
  if (n >= 3u)
  {
    if (m_polygonClosed)
    {
      renderService.renderLine(
        vm::vec3f{m_polygonPoints.back()}, vm::vec3f{m_polygonPoints.front()});
    }
    else
    {
      renderService.setForegroundColor(RgbaF{edgeColor.to<RgbF>(), 0.45f});
      renderService.setLineWidth(1.5f);
      renderService.renderLine(
        vm::vec3f{m_polygonPoints.back()}, vm::vec3f{m_polygonPoints.front()});
    }
  }

  // Vertex handles
  renderService.setForegroundColor(pref(Preferences::ClipHandleColor));
  for (const auto& pt : m_polygonPoints)
  {
    renderService.renderHandle(vm::vec3f{pt});
  }

  // Highlight hovered/dragged vertex (and closing ring indicator on point #0 when open)
  if (m_polygonDragState && m_polygonDragState->index < n)
  {
    renderService.setForegroundColor(pref(Preferences::SelectedHandleColor));
    renderService.renderHandleHighlight(vm::vec3f{m_polygonPoints[m_polygonDragState->index]});
  }
  else
  {
    using namespace mdl::HitFilters;
    const auto& hit = pickResult.first(type(PointHitType));
    if (hit.isMatch())
    {
      const size_t idx = hit.target<size_t>();
      if (idx == 0u && canClosePolygon())
      {
        renderClosingRingIndicator(
          renderContext, renderBatch, m_polygonPoints[0], m_polygonPlane);
      }
      else if (idx < n)
      {
        renderService.setForegroundColor(pref(Preferences::SelectedHandleColor));
        renderService.renderHandleHighlight(vm::vec3f{m_polygonPoints[idx]});
      }
    }
  }

  // HUD
  renderService.setForegroundColor(pref(Preferences::InfoOverlayTextColor));
  renderService.setBackgroundColor(pref(Preferences::InfoOverlayBackgroundColor));
  if (!m_polygonError.empty())
  {
    renderService.renderHeadsUp(fmt::format(
      "Subtract Polygon ({} pts): {} | Drag vertices, Backspace = Undo Point, Esc = Clear",
      n,
      m_polygonError));
  }
  else if (m_polygonDecomp)
  {
    const auto partText =
      m_polygonDecomp->convexParts2D.size() > 1u
        ? fmt::format(", {} parts", m_polygonDecomp->convexParts2D.size())
        : std::string{};
    const auto loopText = m_polygonClosed ? " [Closed]" : "";
    renderService.renderHeadsUp(fmt::format(
      "Subtract Polygon ({} pts{}{}){}: Enter = Cut Through | Shift+Drag = Extrude 3D | Backspace = Undo Point | Esc = Clear",
      n,
      partText,
      loopText,
      m_snapToGrid ? " [Grid]" : ""));
  }
}

void ClipTool::renderVolume3D(
  render::RenderContext& renderContext,
  render::RenderBatch& renderBatch,
  const mdl::PickResult& pickResult) const
{
  if (m_volumePreviewNodes.empty() || m_volumeBrushes.empty())
  {
    return;
  }

  m_volumeBrushRenderer->setFaceColor(pref(Preferences::ClipFaceColor));
  m_volumeBrushRenderer->setEdgeColor(pref(Preferences::ClipHandleColor));
  m_volumeBrushRenderer->setShowEdges(true);
  m_volumeBrushRenderer->setShowOccludedEdges(true);
  m_volumeBrushRenderer->setOccludedEdgeColor(RgbaF{
    pref(Preferences::ClipHandleColor).to<RgbF>(),
    pref(Preferences::OccludedSelectedEdgeAlpha)});
  m_volumeBrushRenderer->setTint(true);
  m_volumeBrushRenderer->setTintColor(RgbaF{0.95f, 0.35f, 0.15f, 0.38f});
  m_volumeBrushRenderer->setForceTransparent(true);
  m_volumeBrushRenderer->setTransparencyAlpha(0.38f);
  m_volumeBrushRenderer->render(renderContext, renderBatch);

  const auto bounds = volumeBounds();
  if (bounds)
  {
    auto boundsRenderer = render::SelectionBoundsRenderer{*bounds};
    boundsRenderer.render(renderContext, renderBatch);
  }

  auto renderService = render::RenderService{renderContext, renderBatch};
  renderService.setShowOccludedObjectsTransparent();

  if (isSingleVolumeBrush())
  {
    const auto& volBrush = m_volumeBrushes.front();
    std::vector<vm::vec3f> vertexHandles;
    vertexHandles.reserve(volBrush.vertexCount());
    for (const auto* v : volBrush.vertices())
    {
      vertexHandles.emplace_back(v->position());
    }
    renderService.setForegroundColor(pref(Preferences::ClipHandleColor));
    renderService.renderHandles(vertexHandles);
  }

  using namespace mdl::HitFilters;
  if (
    const auto& hit = pickResult.first(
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
      const auto& faceHit = hit.target<ClipVolumeFaceHit>();
      if (
        faceHit.brushIndex < m_volumeBrushes.size()
        && faceHit.faceIndex < m_volumeBrushes[faceHit.brushIndex].faceCount())
      {
        const auto poly =
          m_volumeBrushes[faceHit.brushIndex].face(faceHit.faceIndex).polygon();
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

  if (bounds)
  {
    const auto size = bounds->size();
    renderService.setForegroundColor(pref(Preferences::InfoOverlayTextColor));
    renderService.setBackgroundColor(pref(Preferences::InfoOverlayBackgroundColor));
    if (isSingleVolumeBrush())
    {
      renderService.renderHeadsUp(fmt::format(
        "Subtract Volume: {:.0f} x {:.0f} x {:.0f}{} | Drag faces/edges/verts (Alt = Move), Enter = Subtract, Esc = Clear",
        size.x(),
        size.y(),
        size.z(),
        m_snapToGrid ? " [Grid]" : ""));
    }
    else
    {
      renderService.renderHeadsUp(fmt::format(
        "Subtract Volume ({} parts): {:.0f} x {:.0f} x {:.0f}{} | Drag caps (Alt = Move), Enter = Subtract, Esc = Clear",
        m_volumeBrushes.size(),
        size.x(),
        size.y(),
        size.z(),
        m_snapToGrid ? " [Grid]" : ""));
    }
  }
}

bool ClipTool::hasPolygon() const
{
  return !m_polygonPoints.empty();
}

bool ClipTool::isPolygonClosed() const
{
  return hasPolygon() && m_polygonClosed;
}

bool ClipTool::canClosePolygon() const
{
  if (m_dragging || hasVolume())
  {
    return false;
  }
  if (hasPolygon())
  {
    return !m_polygonClosed && m_polygonPoints.size() >= 3u;
  }
  return m_strategy && !m_strategy->isFaceStrategy()
         && m_strategy->explicitPointCount() == 3u;
}

bool ClipTool::closePolygon()
{
  if (!canClosePolygon())
  {
    return false;
  }

  auto preSnapshot = captureSnapshot();

  if (!hasPolygon())
  {
    auto pts = m_strategy->explicitPoints();
    auto helps = m_strategy->explicitHelpVectors();
    m_polygonPlane = computeOrientedPlaneFromPoints(pts[0], pts[1], pts[2], helps);
    if (!m_polygonPlane)
    {
      return false;
    }

    m_strategy.reset();
    clearRenderers();
    clearBrushes();

    m_polygonPoints = std::move(pts);
    m_polygonHelpVectors = std::move(helps);
  }

  m_justEnteredPolygonFromThreePts = false;
  m_polygonClosed = true;
  recomputePolygonDecomposition();
  pushHistory("Close Polygon", std::move(preSnapshot));
  volumeDidChangeNotifier();
  refreshViews();
  return true;
}

const std::vector<vm::vec3d>& ClipTool::polygonPoints() const
{
  return m_polygonPoints;
}

std::optional<vm::plane3d> ClipTool::polygonPlane() const
{
  if (hasPolygon())
  {
    return m_polygonPlane;
  }
  if (m_strategy && !m_strategy->isFaceStrategy() && m_strategy->explicitPointCount() == 3u)
  {
    const auto pts = m_strategy->explicitPoints();
    return computeOrientedPlaneFromPoints(
      pts[0], pts[1], pts[2], m_strategy->explicitHelpVectors());
  }
  return std::nullopt;
}

const std::optional<mdl::CoplanarPolygonDecomposition>&
ClipTool::polygonDecomposition() const
{
  return m_polygonDecomp;
}

const std::string& ClipTool::polygonError() const
{
  return m_polygonError;
}

bool ClipTool::canPerformPolygonSubtract() const
{
  return !m_dragging && hasPolygon() && m_polygonDecomp.has_value();
}

bool ClipTool::performPolygonFullDepthSubtract()
{
  if (m_dragging || !hasPolygon())
  {
    return false;
  }

  if (!m_polygonDecomp)
  {
    if (m_polygonError.empty())
    {
      m_polygonError = "Polygon is invalid or self-intersecting";
    }
    refreshViews();
    return false;
  }

  auto& map = m_document.map();
  const auto& selection = map.selection();
  const auto& editorContext = map.editorContext();
  const auto& wb = map.worldBounds();
  const auto& decomp = *m_polygonDecomp;
  const auto& frame = decomp.frame;

  // Compute analytic ray-box slab [slabLow, slabHigh] along frame.normal against worldBounds
  double slabLow = -std::numeric_limits<double>::max();
  double slabHigh = std::numeric_limits<double>::max();
  for (const auto& q : decomp.outer2D)
  {
    const vm::vec3d basePt = frame.to3D(q, 0.0);
    for (size_t axis = 0u; axis < 3u; ++axis)
    {
      const double nComp = frame.normal[axis];
      if (std::abs(nComp) <= 1e-6)
      {
        continue;
      }
      const double t1 = (wb.min[axis] - basePt[axis]) / nComp;
      const double t2 = (wb.max[axis] - basePt[axis]) / nComp;
      slabLow = std::max(slabLow, std::min(t1, t2));
      slabHigh = std::min(slabHigh, std::max(t1, t2));
    }
  }

  if (slabHigh - slabLow < 1e-2)
  {
    m_polygonError = "Polygon extrusion exceeds world bounds";
    refreshViews();
    return false;
  }

  // Full-depth 2D polygon cut targets brushes cleanly (never spikes Bezier patches).
  std::vector<vm::bbox3d> targetBoundsList;
  if (selection.hasBrushes() || selection.hasPatches())
  {
    for (auto* b : selection.brushes)
    {
      if (
        b && !b->locked() && editorContext.visible(*b)
        && mdl::findOutermostClosedGroup(b) == nullptr)
      {
        targetBoundsList.push_back(b->logicalBounds());
      }
    }
  }
  else
  {
    // Compute world-clamped prism bounds along normal and query spatial index
    std::optional<vm::bbox3d> prismBounds;
    for (const auto& q : decomp.outer2D)
    {
      const auto pMin = frame.to3D(q, slabLow);
      const auto pMax = frame.to3D(q, slabHigh);
      if (!prismBounds)
      {
        prismBounds = vm::bbox3d{vm::min(pMin, pMax), vm::max(pMin, pMax)};
      }
      else
      {
        prismBounds = vm::merge(*prismBounds, pMin);
        prismBounds = vm::merge(*prismBounds, pMax);
      }
    }
    if (prismBounds)
    {
      for (auto* node : map.worldNode().nodeTree().find_intersectors(*prismBounds))
      {
        if (auto* b = dynamic_cast<mdl::BrushNode*>(node))
        {
          if (
            !b->locked() && editorContext.visible(*b)
            && mdl::findOutermostClosedGroup(b) == nullptr)
          {
            targetBoundsList.push_back(b->logicalBounds());
          }
        }
      }
    }
  }

  if (targetBoundsList.empty())
  {
    return false;
  }

  double minProj = std::numeric_limits<double>::max();
  double maxProj = std::numeric_limits<double>::lowest();
  for (const auto& tb : targetBoundsList)
  {
    tb.for_each_vertex([&](const vm::vec3d& corner) {
      const double d = vm::dot(corner - frame.origin, frame.normal);
      minProj = std::min(minProj, d);
      maxProj = std::max(maxProj, d);
    });
  }

  // Clamp strictly inside [slabLow, slabHigh] by a tiny sub-grid margin (0.01 u << 0.125 u)
  // so Brush::create(worldBounds, ...) succeeds while brushes near worldBounds cut cleanly
  // with zero wafer left behind.
  constexpr double WorldMargin = 0.01;
  const double depthMin = std::max(minProj - 16.0, slabLow + WorldMargin);
  const double depthMax = std::min(maxProj + 16.0, slabHigh - WorldMargin);

  if (depthMax - depthMin < 1e-2)
  {
    m_polygonError = "Polygon extrusion exceeds world bounds";
    refreshViews();
    return false;
  }

  auto brushesRes = mdl::extrudePolygonToBrushes(
    decomp,
    depthMin,
    depthMax,
    map.worldNode().mapFormat(),
    wb,
    map.currentMaterialName(),
    map.gameInfo().gameConfig.faceAttribsConfig.defaultUvAttributes,
    map.gameInfo().gameConfig.faceAttribsConfig.defaultSurfaceAttributes);
  if (!brushesRes.is_success())
  {
    m_polygonError = std::get<Error>(brushesRes.error()).msg;
    refreshViews();
    return false;
  }

  if (!executeBrushAndPatchSubtraction(brushesRes.value(), "Subtract Polygon", false))
  {
    return false;
  }

  clearAllState(true);
  refreshViews();
  return true;
}

bool ClipTool::updatePolygonExtrudePreview(const double signedDelta)
{
  if (!hasPolygon() || !m_polygonDecomp)
  {
    cancelPolygonExtrudePreview();
    return false;
  }

  if (std::abs(signedDelta) < 1e-3)
  {
    cancelPolygonExtrudePreview();
    return true;
  }

  const auto& map = m_document.map();
  auto res = mdl::extrudePolygonToBrushes(
    *m_polygonDecomp,
    0.0,
    signedDelta,
    map.worldNode().mapFormat(),
    map.worldBounds(),
    map.currentMaterialName(),
    map.gameInfo().gameConfig.faceAttribsConfig.defaultUvAttributes,
    map.gameInfo().gameConfig.faceAttribsConfig.defaultSurfaceAttributes);
  if (!res.is_success())
  {
    return false;
  }

  m_volumeBrushRenderer->clear();
  m_extrudePreviewNodes.clear();
  std::optional<vm::bbox3d> previewBounds;
  for (auto& b : res.value())
  {
    previewBounds = previewBounds ? vm::merge(*previewBounds, b.bounds()) : b.bounds();
    auto node = std::make_unique<mdl::BrushNode>(std::move(b));
    m_volumeBrushRenderer->addBrush(*node);
    m_extrudePreviewNodes.push_back(std::move(node));
  }
  m_extrudePreviewBounds = previewBounds;
  refreshViews();
  return true;
}

bool ClipTool::commitPolygonExtrude(const double signedDelta, std::string actionName)
{
  cancelPolygonExtrudePreview();

  if (!hasPolygon() || !m_polygonDecomp || std::abs(signedDelta) < 1e-3)
  {
    return false;
  }

  const auto& map = m_document.map();
  auto res = mdl::extrudePolygonToBrushes(
    *m_polygonDecomp,
    0.0,
    signedDelta,
    map.worldNode().mapFormat(),
    map.worldBounds(),
    map.currentMaterialName(),
    map.gameInfo().gameConfig.faceAttribsConfig.defaultUvAttributes,
    map.gameInfo().gameConfig.faceAttribsConfig.defaultSurfaceAttributes);
  if (!res.is_success() || res.value().empty())
  {
    return false;
  }

  auto preSnapshot = captureSnapshot();
  auto decompCopy = *m_polygonDecomp;
  auto brushes = std::move(res.value());

  clearPolygonState();

  if (decompCopy.isConvex && brushes.size() == 1u)
  {
    m_volumeBrushes = std::move(brushes);
    m_volumeBaseDecomp = std::nullopt;
    m_volumeDepthMin = 0.0;
    m_volumeDepthMax = 0.0;
  }
  else
  {
    m_volumeBrushes = std::move(brushes);
    m_volumeBaseDecomp = std::move(decompCopy);
    m_volumeDepthMin = std::min(0.0, signedDelta);
    m_volumeDepthMax = std::max(0.0, signedDelta);
  }

  rebuildVolumePreviewNodes();
  pushHistory(std::move(actionName), std::move(preSnapshot));
  volumeDidChangeNotifier();
  refreshViews();
  return true;
}

void ClipTool::cancelPolygonExtrudePreview()
{
  if (!m_extrudePreviewNodes.empty() || m_extrudePreviewBounds.has_value())
  {
    m_volumeBrushRenderer->clear();
    m_extrudePreviewNodes.clear();
    m_extrudePreviewBounds = std::nullopt;
    if (!m_volumeBrushes.empty())
    {
      rebuildVolumePreviewNodes();
    }
    refreshViews();
  }
}

bool ClipTool::hasVolume() const
{
  return !m_volumeBrushes.empty();
}

bool ClipTool::isSingleVolumeBrush() const
{
  return m_volumeBrushes.size() == 1u && !m_volumeBaseDecomp.has_value();
}

bool ClipTool::isCompoundVolume() const
{
  return !m_volumeBrushes.empty() && !isSingleVolumeBrush();
}

const std::vector<mdl::Brush>& ClipTool::volumeBrushes() const
{
  return m_volumeBrushes;
}

std::optional<mdl::Brush> ClipTool::volumeBrush() const
{
  if (m_volumeBrushes.size() == 1u)
  {
    return m_volumeBrushes.front();
  }
  return std::nullopt;
}

std::optional<vm::bbox3d> ClipTool::volumeBounds() const
{
  if (m_volumeBrushes.empty())
  {
    return std::nullopt;
  }
  auto bounds = m_volumeBrushes.front().bounds();
  for (size_t i = 1u; i < m_volumeBrushes.size(); ++i)
  {
    bounds = vm::merge(bounds, m_volumeBrushes[i].bounds());
  }
  return bounds;
}

const std::optional<mdl::CoplanarPolygonDecomposition>&
ClipTool::volumeBaseDecomposition() const
{
  return m_volumeBaseDecomp;
}

double ClipTool::volumeDepthMin() const
{
  return m_volumeDepthMin;
}

double ClipTool::volumeDepthMax() const
{
  return m_volumeDepthMax;
}

void ClipTool::setVolumeBrush(mdl::Brush brush)
{
  for (auto& face : brush.faces())
  {
    face.unsetMaterial();
  }
  m_strategy.reset();
  clearRenderers();
  clearBrushes();
  clearPolygonState();
  m_trimFaceHandle = std::nullopt;
  m_hoveredTrimFace = std::nullopt;

  m_volumeBrushes.clear();
  m_volumeBrushes.push_back(std::move(brush));
  m_volumeBaseDecomp = std::nullopt;
  m_volumeDepthMin = 0.0;
  m_volumeDepthMax = 0.0;
  rebuildVolumePreviewNodes();
  volumeDidChangeNotifier();
  refreshViews();
}

void ClipTool::setVolumeBrushes(
  std::vector<mdl::Brush> brushes,
  std::optional<mdl::CoplanarPolygonDecomposition> baseDecomp,
  const double depthMin,
  const double depthMax)
{
  for (auto& brush : brushes)
  {
    for (auto& face : brush.faces())
    {
      face.unsetMaterial();
    }
  }
  m_strategy.reset();
  clearRenderers();
  clearBrushes();
  clearPolygonState();
  m_trimFaceHandle = std::nullopt;
  m_hoveredTrimFace = std::nullopt;

  m_volumeBrushes = std::move(brushes);
  m_volumeBaseDecomp = std::move(baseDecomp);
  m_volumeDepthMin = depthMin;
  m_volumeDepthMax = depthMax;
  rebuildVolumePreviewNodes();
  volumeDidChangeNotifier();
  refreshViews();
}

bool ClipTool::setVolumeFromBounds(const vm::bbox3d& bounds)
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

void ClipTool::clearVolume()
{
  clearAllState(true);
  refreshViews();
}

bool ClipTool::moveVolumeVertex(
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

bool ClipTool::moveVolumeEdge(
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

bool ClipTool::extrudeVolumeFace(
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

bool ClipTool::extrudeCompoundVolumeCap(
  const bool isMaxCap,
  const double signedDelta,
  const double baseDepthMin,
  const double baseDepthMax)
{
  if (!m_volumeBaseDecomp)
  {
    return false;
  }

  const double newMin = isMaxCap ? baseDepthMin : (baseDepthMin + signedDelta);
  const double newMax = isMaxCap ? (baseDepthMax + signedDelta) : baseDepthMax;
  if (newMax - newMin < 1e-2)
  {
    return false;
  }

  const auto& map = m_document.map();
  auto res = mdl::extrudePolygonToBrushes(
    *m_volumeBaseDecomp,
    newMin,
    newMax,
    map.worldNode().mapFormat(),
    map.worldBounds(),
    map.currentMaterialName(),
    map.gameInfo().gameConfig.faceAttribsConfig.defaultUvAttributes,
    map.gameInfo().gameConfig.faceAttribsConfig.defaultSurfaceAttributes);
  if (!res.is_success() || res.value().empty())
  {
    return false;
  }

  m_volumeBrushes = std::move(res.value());
  m_volumeDepthMin = newMin;
  m_volumeDepthMax = newMax;
  rebuildVolumePreviewNodes();
  volumeDidChangeNotifier();
  refreshViews();
  return true;
}

bool ClipTool::moveVolume(const vm::vec3d& delta)
{
  if (m_volumeBrushes.empty())
  {
    return false;
  }
  return moveVolumeFromBase(
    m_volumeBrushes, m_volumeBaseDecomp, m_volumeDepthMin, m_volumeDepthMax, delta);
}

bool ClipTool::moveVolumeFromBase(
  const std::vector<mdl::Brush>& baseBrushes,
  const std::optional<mdl::CoplanarPolygonDecomposition>& baseDecomp,
  const double baseDepthMin,
  const double baseDepthMax,
  const vm::vec3d& delta)
{
  if (baseBrushes.empty())
  {
    return false;
  }

  std::vector<mdl::Brush> moved;
  moved.reserve(baseBrushes.size());
  const auto mat = vm::translation_matrix(delta);
  for (const auto& b : baseBrushes)
  {
    mdl::Brush candidate = b;
    const auto res = candidate.transform(worldBounds(), mat, false);
    if (!res.is_success())
    {
      return false;
    }
    for (auto& face : candidate.faces())
    {
      face.unsetMaterial();
    }
    moved.push_back(std::move(candidate));
  }

  auto shiftedDecomp = baseDecomp;
  if (shiftedDecomp)
  {
    shiftedDecomp->frame.origin = shiftedDecomp->frame.origin + delta;
  }

  m_volumeBrushes = std::move(moved);
  m_volumeBaseDecomp = std::move(shiftedDecomp);
  m_volumeDepthMin = baseDepthMin;
  m_volumeDepthMax = baseDepthMax;
  rebuildVolumePreviewNodes();
  volumeDidChangeNotifier();
  refreshViews();
  return true;
}

void ClipTool::recordVolumeEdit(const mdl::Brush& previousBrush, std::string actionName)
{
  if (!isSingleVolumeBrush() || m_volumeBrushes.front() == previousBrush)
  {
    return;
  }

  StateSnapshot snap;
  snap.volumeBrushes.push_back(previousBrush);
  pushHistory(std::move(actionName), std::move(snap));
}

void ClipTool::recordVolumeStateEdit(
  const std::vector<mdl::Brush>& previousBrushes,
  const std::optional<mdl::CoplanarPolygonDecomposition>& previousDecomp,
  const double previousDepthMin,
  const double previousDepthMax,
  std::string actionName)
{
  if (m_volumeBrushes.empty() || m_volumeBrushes == previousBrushes)
  {
    return;
  }

  StateSnapshot snap;
  snap.volumeBrushes = previousBrushes;
  snap.volumeBaseDecomp = previousDecomp;
  snap.volumeDepthMin = previousDepthMin;
  snap.volumeDepthMax = previousDepthMax;
  pushHistory(std::move(actionName), std::move(snap));
}

std::optional<mdl::Hit> ClipTool::pickVolume(
  const vm::ray3d& pickRay, const gl::Camera& camera, const double handleRadius) const
{
  if (m_volumeBrushes.empty())
  {
    return std::nullopt;
  }

  if (isSingleVolumeBrush())
  {
    const auto& volBrush = m_volumeBrushes.front();

    // 1. Vertex handles (highest priority)
    std::optional<mdl::Hit> bestVertexHit;
    double bestVertexDist = std::numeric_limits<double>::max();
    for (const auto* v : volBrush.vertices())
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
    for (const auto* edge : volBrush.edges())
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
  }

  // 3. Volume faces (single brush or compound volume)
  std::optional<mdl::Hit> bestFaceHit;
  double bestFaceDist = std::numeric_limits<double>::max();
  for (size_t bIdx = 0u; bIdx < m_volumeBrushes.size(); ++bIdx)
  {
    const auto& brush = m_volumeBrushes[bIdx];
    for (size_t fIdx = 0u; fIdx < brush.faceCount(); ++fIdx)
    {
      const auto& face = brush.face(fIdx);
      if (const auto rayDist = face.intersectWithRay(pickRay))
      {
        if (*rayDist < bestFaceDist)
        {
          bestFaceDist = *rayDist;
          const vm::vec3d normal = vm::normalize(face.boundary().normal);
          bool isCap = false;
          bool isMaxCap = false;
          if (m_volumeBaseDecomp)
          {
            const double dotN = vm::dot(normal, m_volumeBaseDecomp->frame.normal);
            isCap = std::abs(dotN) > 0.99;
            isMaxCap = dotN > 0.0;
          }
          bestFaceHit = mdl::Hit{
            VolumeFaceHitType,
            *rayDist,
            vm::point_at_distance(pickRay, *rayDist),
            ClipVolumeFaceHit{bIdx, fIdx, normal, face.boundsCenter(), isCap, isMaxCap}};
        }
      }
    }
  }

  return bestFaceHit;
}

bool ClipTool::canPerformSubtract() const
{
  return hasVolume() && !m_dragging;
}

bool ClipTool::performSubtract()
{
  if (!canPerformSubtract())
  {
    return false;
  }

  if (!executeBrushAndPatchSubtraction(m_volumeBrushes, "Subtract Volume"))
  {
    return false;
  }

  clearAllState(true);
  refreshViews();
  return true;
}

bool ClipTool::executeBrushAndPatchSubtraction(
  const std::vector<mdl::Brush>& subBrushes,
  const std::string& txName,
  const bool includePatches)
{
  if (subBrushes.empty())
  {
    return false;
  }

  auto volBounds = subBrushes.front().bounds();
  for (size_t i = 1u; i < subBrushes.size(); ++i)
  {
    volBounds = vm::merge(volBounds, subBrushes[i].bounds());
  }

  auto& map = m_document.map();
  const auto& selection = map.selection();
  const auto& editorContext = map.editorContext();
  const auto mapFormat = map.worldNode().mapFormat();
  const auto& wb = map.worldBounds();
  const auto defaultMaterial = map.currentMaterialName();
  const double step = gridStep();

  std::vector<mdl::BrushNode*> targetBrushes;
  std::vector<mdl::PatchNode*> targetPatches;

  const bool hadSelection = selection.hasBrushes() || selection.hasPatches();
  if (hadSelection)
  {
    for (auto* b : selection.brushes)
    {
      if (
        b && !b->locked() && editorContext.visible(*b)
        && mdl::findOutermostClosedGroup(b) == nullptr
        && b->logicalBounds().intersects(volBounds))
      {
        targetBrushes.push_back(b);
      }
    }
    if (includePatches)
    {
      for (auto* p : selection.patches)
      {
        if (
          p && !p->locked() && editorContext.visible(*p)
          && mdl::findOutermostClosedGroup(p) == nullptr
          && p->logicalBounds().intersects(volBounds))
        {
          targetPatches.push_back(p);
        }
      }
    }
  }
  else
  {
    std::unordered_set<mdl::Node*> seen;
    for (auto* node : map.worldNode().nodeTree().find_intersectors(volBounds))
    {
      if (!node || !seen.insert(node).second)
      {
        continue;
      }
      if (auto* b = dynamic_cast<mdl::BrushNode*>(node))
      {
        if (
          !b->locked() && editorContext.visible(*b)
          && mdl::findOutermostClosedGroup(b) == nullptr
          && b->logicalBounds().intersects(volBounds))
        {
          targetBrushes.push_back(b);
        }
      }
      else if (includePatches)
      {
        if (auto* p = dynamic_cast<mdl::PatchNode*>(node))
        {
          if (
            !p->locked() && editorContext.visible(*p)
            && mdl::findOutermostClosedGroup(p) == nullptr
            && p->logicalBounds().intersects(volBounds))
          {
            targetPatches.push_back(p);
          }
        }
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

  for (auto* origBrush : targetBrushes)
  {
    bool anyIntersects = false;
    for (const auto& sb : subBrushes)
    {
      if (origBrush->brush().intersects(sb))
      {
        anyIntersects = true;
        break;
      }
    }
    if (!anyIntersects)
    {
      continue;
    }

    const auto beforeFits = mdl::captureBrushHotspotFits(map, origBrush->brush());

    const mdl::BrushFace* primaryRefFace = nullptr;
    for (const auto& sb : subBrushes)
    {
      for (const auto& volFace : sb.faces())
      {
        if (const auto idx = origBrush->brush().findFace(volFace.boundary()))
        {
          primaryRefFace = &origBrush->brush().face(*idx);
          break;
        }
      }
      if (primaryRefFace != nullptr)
      {
        break;
      }
    }

    std::vector<mdl::Brush> activeFrags;
    activeFrags.push_back(origBrush->brush());
    bool anyCut = false;
    bool partialFailure = false;

    for (const auto& sb : subBrushes)
    {
      std::vector<mdl::Brush> nextFrags;
      for (auto& frag : activeFrags)
      {
        if (!frag.intersects(sb))
        {
          nextFrags.push_back(std::move(frag));
          continue;
        }
        anyCut = true;
        auto results = frag.subtract(mapFormat, wb, defaultMaterial, sb);
        for (auto& res : results)
        {
          if (res.is_success())
          {
            nextFrags.push_back(std::move(res.value()));
          }
          else
          {
            partialFailure = true;
            break;
          }
        }
        if (partialFailure)
        {
          break;
        }
      }
      if (partialFailure)
      {
        break;
      }
      activeFrags = std::move(nextFrags);
    }

    if (partialFailure)
    {
      map.logger().warn()
        << txName << ": skipped brush whose CSG subtraction produced invalid geometry.";
      continue;
    }
    if (!anyCut)
    {
      continue;
    }

    std::vector<std::unique_ptr<mdl::BrushNode>> fragments;
    fragments.reserve(activeFrags.size());
    for (auto& fragBrush : activeFrags)
    {
      mdl::preserveBrushAttributesAndScale(fragBrush, origBrush->brush(), primaryRefFace);
      mdl::refitBrushHotspotFits(map, fragBrush, beforeFits, true, true, false);
      fragments.push_back(std::make_unique<mdl::BrushNode>(std::move(fragBrush)));
    }

    auto* parent = origBrush->parent() ? origBrush->parent() : &mdl::parentForNodes(map);
    pendingFragmentsByParent.emplace_back(parent, std::move(fragments));
    nodesToRemove.push_back(origBrush);
  }

  for (auto* origPatch : targetPatches)
  {
    auto currentPatch = origPatch->patch();
    bool anyModified = false;
    for (const auto& sb : subBrushes)
    {
      auto res = mdl::insetPatchWithVolume(currentPatch, sb, m_snapToGrid, step, wb);
      if (res.is_success())
      {
        currentPatch = std::move(res.value());
        anyModified = true;
      }
    }
    if (anyModified)
    {
      patchUpdates.emplace_back(origPatch, mdl::NodeContents{std::move(currentPatch)});
      nodesToSelect.push_back(origPatch);
    }
  }

  if (nodesToRemove.empty() && patchUpdates.empty())
  {
    return false;
  }

  const auto ignoreNotifications = kdl::set_temp{m_ignoreNotifications};
  auto transaction = mdl::Transaction{map, txName};
  bool ok = true;

  if (!patchUpdates.empty())
  {
    ok = mdl::updateNodeContents(map, txName, std::move(patchUpdates)) && ok;
  }

  if (ok && !nodesToRemove.empty())
  {
    kdl::flat_map<mdl::Node*, std::vector<mdl::Node*>> nodesToAdd;
    size_t expectedAdded = 0u;
    for (auto& [parent, fragVec] : pendingFragmentsByParent)
    {
      auto& dest = nodesToAdd[parent];
      for (auto& fragPtr : fragVec)
      {
        dest.push_back(fragPtr.release());
        ++expectedAdded;
      }
    }

    // mdl::addNodes transfers unconditional ownership to AddRemoveNodesCommand,
    // which destroys all passed nodes on failure/rollback.
    const auto added = mdl::addNodes(map, nodesToAdd);
    if (added.size() != expectedAdded)
    {
      ok = false;
    }
    else
    {
      if (hadSelection)
      {
        mdl::deselectNodes(map, nodesToRemove);
      }
      mdl::removeNodes(map, nodesToRemove);
      if (hadSelection)
      {
        for (auto* n : added)
        {
          nodesToSelect.push_back(n);
        }
      }
    }
  }

  if (ok && hadSelection && !nodesToSelect.empty())
  {
    mdl::selectNodes(map, nodesToSelect);
  }

  if (ok)
  {
    ok = transaction.commit();
  }
  else
  {
    transaction.cancel();
  }

  return ok;
}

void ClipTool::recomputePolygonDecomposition()
{
  m_polygonDecomp = std::nullopt;
  m_polygonError.clear();

  if (m_polygonPoints.size() < 3u)
  {
    return;
  }

  const vm::vec3d prefNormal =
    m_polygonPlane ? m_polygonPlane->normal : vm::vec3d{0, 0, 0};
  auto res = mdl::decomposeCoplanarPolygon(m_polygonPoints, prefNormal);
  if (res.is_success())
  {
    m_polygonDecomp = std::move(res.value());
    if (!m_polygonPlane)
    {
      m_polygonPlane =
        vm::plane3d{m_polygonDecomp->frame.origin, m_polygonDecomp->frame.normal};
    }
  }
  else
  {
    m_polygonError = std::get<Error>(res.error()).msg;
  }
}

void ClipTool::clearPolygonState()
{
  m_polygonPoints.clear();
  m_polygonHelpVectors.clear();
  m_polygonPlane = std::nullopt;
  m_polygonClosed = false;
  m_justEnteredPolygonFromThreePts = false;
  m_polygonDecomp = std::nullopt;
  m_polygonError.clear();
  m_polygonDragState = std::nullopt;
  m_extrudePreviewNodes.clear();
  m_extrudePreviewBounds = std::nullopt;
}

void ClipTool::rebuildVolumePreviewNodes()
{
  m_volumeBrushRenderer->clear();
  m_volumePreviewNodes.clear();
  if (m_volumeBrushes.empty())
  {
    return;
  }

  m_volumePreviewNodes.reserve(m_volumeBrushes.size());
  for (const auto& brush : m_volumeBrushes)
  {
    auto node = std::make_unique<mdl::BrushNode>(brush);
    m_volumeBrushRenderer->addBrush(*node);
    m_volumePreviewNodes.push_back(std::move(node));
  }
}

} // namespace tb::ui
