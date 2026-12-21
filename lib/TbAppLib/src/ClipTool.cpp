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

#include "ui/ClipTool.h"

#include "ClipTool_local.h"

#include "base/Logger.h"
#include "base/PreferenceManager.h"
#include "gl/Camera.h"
#include "gl/PrimType.h"
#include "gl/VertexArray.h"
#include "gl/VertexType.h"
#include "mdl/BrushFace.h"
#include "mdl/BrushGeometry.h"
#include "mdl/BrushNode.h"
#include "mdl/EditorContext.h"
#include "mdl/Grid.h"
#include "mdl/Hit.h"
#include "mdl/HitFilter.h"
#include "mdl/Map.h"
#include "mdl/Map_Hotspots.h"
#include "mdl/Map_Nodes.h"
#include "mdl/Map_Selection.h"
#include "mdl/ModelUtils.h"
#include "mdl/Node.h"
#include "mdl/PatchGeometryOps.h"
#include "mdl/PatchNode.h"
#include "mdl/PickResult.h"
#include "mdl/Selection.h"
#include "mdl/SelectionChange.h"
#include "mdl/Transaction.h"
#include "mdl/WorldNode.h"
#include "prefs/Preferences.h"
#include "render/BrushRenderer.h"
#include "render/EdgeRenderer.h"
#include "render/PatchRenderer.h"
#include "render/RenderBatch.h"
#include "render/RenderContext.h"
#include "render/RenderService.h"
#include "ui/MapDocument.h"

#include "kd/contracts.h"
#include "kd/flat_map.h"
#include "kd/map_utils.h"
#include "kd/optional_utils.h"
#include "kd/overload.h"
#include "kd/result.h"
#include "kd/set_temp.h"

#include "vm/plane.h"
#include "vm/ray.h"
#include "vm/scalar.h"

#include <algorithm>
#include <chrono>
#include <iterator>
#include <optional>
#include <unordered_set>

namespace tb::ui
{
using namespace clip_tool_detail;

const mdl::HitType::Type ClipTool::PointHitType = mdl::HitType::freeType();
const mdl::HitType::Type ClipTool::VolumeVertexHitType = mdl::HitType::freeType();
const mdl::HitType::Type ClipTool::VolumeEdgeHitType = mdl::HitType::freeType();
const mdl::HitType::Type ClipTool::VolumeFaceHitType = mdl::HitType::freeType();

namespace
{

vm::vec3d projectPointOntoPlane(const vm::vec3d& pt, const vm::plane3d& plane)
{
  return pt - plane.normal * plane.point_distance(pt);
}

} // namespace

ClipTool::ClipTool(MapDocument& document)
  : Tool{false}
  , m_document{document}
  , m_remainingBrushRenderer{std::make_unique<render::BrushRenderer>()}
  , m_clippedBrushRenderer{std::make_unique<render::BrushRenderer>()}
  , m_remainingPatchRenderer{std::make_unique<render::PatchRenderer>(
      document.map().editorContext())}
  , m_clippedPatchRenderer{std::make_unique<render::PatchRenderer>(
      document.map().editorContext())}
  , m_volumeBrushRenderer{std::make_unique<render::BrushRenderer>()}
{
}

ClipTool::~ClipTool()
{
  *m_alive = false;
  cancelPendingSelectionSwap();
  clearAllState(false);
}

void ClipTool::setDeferredCallbackScheduler(DeferredCallbackScheduler scheduler)
{
  m_deferredScheduler = std::move(scheduler);
}

void ClipTool::scheduleDeferredCallback(
  const int delayMs, std::function<void()> callback) const
{
  if (m_deferredScheduler && callback)
  {
    m_deferredScheduler(delayMs, std::move(callback));
  }
}

bool ClipTool::hasDeferredCallbackScheduler() const
{
  return static_cast<bool>(m_deferredScheduler);
}

bool ClipTool::selectSingleNode(mdl::Node& node)
{
  auto& map = m_document.map();
  if (!node.isDescendantOf(map.worldNode()) || node.locked())
  {
    return false;
  }
  const auto& editorContext = map.editorContext();
  if (
    !editorContext.canChangeSelection() || !editorContext.selectable(node)
    || mdl::findOutermostClosedGroup(&node) != nullptr)
  {
    return false;
  }

  bool stateCleared = false;
  if (m_trimFaceHandle || m_hoveredTrimFace)
  {
    m_trimFaceHandle = std::nullopt;
    m_hoveredTrimFace = std::nullopt;
    stateCleared = true;
  }
  if (m_strategy && m_strategy->isFaceStrategy())
  {
    m_strategy.reset();
    clearRenderers();
    clearBrushes();
    stateCleared = true;
  }

  auto transaction = mdl::Transaction{map, "Select Object"};
  mdl::deselectAll(map);
  mdl::selectNodes(map, {&node});
  transaction.commit();

  if (stateCleared)
  {
    parametersDidChangeNotifier();
    volumeDidChangeNotifier();
  }
  refreshViews();
  return true;
}

bool ClipTool::hasActiveSubOperation() const
{
  return hasPoints() || hasPolygon() || hasVolume() || hasTrimFace() || canClip();
}

bool ClipTool::hasPendingSelectionSwap() const
{
  return m_pendingSwapNode != nullptr;
}

void ClipTool::cancelPendingSelectionSwap()
{
  m_pendingSwapNode = nullptr;
  m_pendingSwapCommitsSelection = true;
  ++m_pendingSwapGeneration;
}

bool ClipTool::flushPendingSelectionSwap()
{
  if (m_pendingSwapNode == nullptr)
  {
    return false;
  }
  return commitPendingSelectionSwap(m_pendingSwapGeneration);
}

void ClipTool::schedulePendingSelectionSwap(
  mdl::Node& node,
  const float mouseX,
  const float mouseY,
  const int delayMs,
  const bool commitSelectionSwap)
{
  m_pendingSwapNode = &node;
  m_pendingSwapCommitsSelection = commitSelectionSwap;
  m_pendingSwapTime = std::chrono::steady_clock::now();
  m_pendingSwapMouseX = mouseX;
  m_pendingSwapMouseY = mouseY;
  const uint64_t gen = ++m_pendingSwapGeneration;

  scheduleDeferredCallback(delayMs, [alive = m_alive, this, gen]() {
    if (*alive)
    {
      commitPendingSelectionSwap(gen);
    }
  });
}

bool ClipTool::isSecondClickOnPendingSwap(
  const mdl::Node& node,
  const float mouseX,
  const float mouseY,
  const int maxWindowMs,
  const float maxDistPx) const
{
  if (m_pendingSwapNode != &node)
  {
    return false;
  }
  const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                           std::chrono::steady_clock::now() - m_pendingSwapTime)
                           .count();
  const float dx = mouseX - m_pendingSwapMouseX;
  const float dy = mouseY - m_pendingSwapMouseY;
  return elapsedMs <= maxWindowMs && (dx * dx + dy * dy) <= (maxDistPx * maxDistPx);
}

bool ClipTool::commitPendingSelectionSwap(const uint64_t generation)
{
  if (
    generation != m_pendingSwapGeneration || m_pendingSwapNode == nullptr || !active()
    || m_dragging || hasPoints() || hasPolygon() || hasVolume())
  {
    return false;
  }

  auto* target = m_pendingSwapNode;
  const bool shouldSelect = m_pendingSwapCommitsSelection;
  cancelPendingSelectionSwap();
  if (!shouldSelect)
  {
    return false;
  }
  return selectSingleNode(*target);
}

bool ClipTool::justEnteredPolygonFromThreePtsWithin(const int windowMs) const
{
  if (!m_justEnteredPolygonFromThreePts || !hasPolygon() || m_polygonPoints.size() != 4u)
  {
    return false;
  }
  const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                           std::chrono::steady_clock::now()
                           - m_enteredPolygonFromThreePtsTime)
                           .count();
  return elapsedMs <= windowMs;
}

MapDocument& ClipTool::document() const
{
  return m_document;
}

const mdl::Grid& ClipTool::grid() const
{
  return m_document.map().grid();
}

double ClipTool::gridStep() const
{
  return mdl::Grid::actualSize(m_document.map().grid().size());
}

const vm::bbox3d& ClipTool::worldBounds() const
{
  return m_document.map().worldBounds();
}

bool ClipTool::snapToGrid() const
{
  return m_snapToGrid;
}

void ClipTool::setSnapToGrid(const bool snapToGrid)
{
  if (m_snapToGrid != snapToGrid)
  {
    m_snapToGrid = snapToGrid;
    parametersDidChangeNotifier();
    refreshViews();
  }
}

bool ClipTool::dragging() const
{
  return m_dragging;
}

void ClipTool::setDragging(const bool dragging)
{
  m_dragging = dragging;
}

ClipTool::ClipSide ClipTool::clipSide() const
{
  return m_clipSide;
}

void ClipTool::setClipSide(const ClipSide side)
{
  if (m_clipSide != side)
  {
    m_clipSide = side;
    if (canClip())
    {
      update();
    }
    parametersDidChangeNotifier();
    refreshViews();
  }
}

void ClipTool::toggleSide()
{
  if (canClip())
  {
    switch (m_clipSide)
    {
    case ClipSide::Front:
      m_clipSide = ClipSide::Both;
      break;
    case ClipSide::Both:
      m_clipSide = ClipSide::Back;
      break;
    case ClipSide::Back:
      m_clipSide = ClipSide::Front;
      break;
    }
    update();
    parametersDidChangeNotifier();
  }
}

void ClipTool::pick(
  const vm::ray3d& pickRay, const gl::Camera& camera, mdl::PickResult& pickResult)
{
  if (hasVolume())
  {
    if (
      const auto hit = pickVolume(
        pickRay, camera, static_cast<double>(pref(Preferences::HandleRadius))))
    {
      pickResult.addHit(*hit);
    }
    return;
  }

  if (hasPolygon())
  {
    const double handleRadius = static_cast<double>(pref(Preferences::HandleRadius));
    for (size_t i = 0u; i < m_polygonPoints.size(); ++i)
    {
      if (const auto distance = camera.pickPointHandle(pickRay, m_polygonPoints[i], handleRadius))
      {
        const auto hitPoint = vm::point_at_distance(pickRay, *distance);
        pickResult.addHit(mdl::Hit{PointHitType, *distance, hitPoint, i});
      }
    }
    return;
  }

  if (m_strategy)
  {
    m_strategy->pick(pickRay, camera, pickResult);
  }
}

void ClipTool::render(
  render::RenderContext& renderContext,
  render::RenderBatch& renderBatch,
  const mdl::PickResult& pickResult,
  const std::optional<vm::ray3d>& pickRay,
  const bool shiftDown)
{
  if (hasVolume())
  {
    renderVolume3D(renderContext, renderBatch, pickResult);
    return;
  }

  if (hasPolygon())
  {
    renderPolygon2D(renderContext, renderBatch, pickResult, pickRay, shiftDown);
    return;
  }

  // Shift+hover Auto-Trim face highlight (ONLY when idle: no clip points/face/polygon/volume)
  const bool isIdleForAutoTrim = !hasPoints() && !canClip();
  const bool hoveredTrimValid = isIdleForAutoTrim && isHoveredTrimFaceValid();
  if (hoveredTrimValid)
  {
    const auto& hoveredFace = m_hoveredTrimFace->face();
    using EdgeVertex = gl::VertexTypes::P3::Vertex;
    std::vector<EdgeVertex> edgeVertices;
    for (const auto* edge : hoveredFace.edges())
    {
      edgeVertices.emplace_back(vm::vec3f{edge->firstVertex()->position()});
      edgeVertices.emplace_back(vm::vec3f{edge->secondVertex()->position()});
    }
    if (!edgeVertices.empty())
    {
      // Stack-local DirectEdgeRenderer ONLY (never cached on tool — avoids Vbo.cpp:45 exit crash)
      auto edgeRenderer = render::DirectEdgeRenderer{
        gl::VertexArray::move(std::move(edgeVertices)), gl::PrimType::Lines};
      edgeRenderer.renderOnTop(renderBatch, pref(Preferences::ExtrudeHandleColor));
    }

    const auto facePositions = hoveredFace.vertexPositions();
    if (facePositions.size() >= 3u)
    {
      const vm::vec3d tintLift = vm::normalize(hoveredFace.boundary().normal) * 0.2;
      std::vector<vm::vec3f> tintVerts;
      tintVerts.reserve(facePositions.size());
      for (const auto& p : facePositions)
      {
        tintVerts.emplace_back(p + tintLift);
      }
      auto hoverRenderService = render::RenderService{renderContext, renderBatch};
      hoverRenderService.setForegroundColor(
        RgbaF{pref(Preferences::ExtrudeHandleColor).to<RgbF>(), 0.18f});
      hoverRenderService.renderFilledPolygon(tintVerts);
    }
  }

  if (isTrimFaceValid())
  {
    renderAutoTrim(renderContext, renderBatch);
    return;
  }

  if (canClip())
  {
    renderBrushes(renderContext, renderBatch);
  }
  renderStrategy(renderContext, renderBatch, pickResult);

  if (hoveredTrimValid)
  {
    auto hud = render::RenderService{renderContext, renderBatch};
    hud.setForegroundColor(pref(Preferences::InfoOverlayTextColor));
    hud.setBackgroundColor(pref(Preferences::InfoOverlayBackgroundColor));
    hud.renderHeadsUp(
      "Clip / Inset: Shift+Click highlighted face for Auto-Trim | Click brush to place clip/polygon points");
  }
}

void ClipTool::renderBrushes(
  render::RenderContext& renderContext, render::RenderBatch& renderBatch)
{
  m_remainingBrushRenderer->setFaceColor(pref(Preferences::FaceColor));
  m_remainingBrushRenderer->setEdgeColor(pref(Preferences::SelectedEdgeColor));
  m_remainingBrushRenderer->setShowEdges(true);
  m_remainingBrushRenderer->setShowOccludedEdges(true);
  m_remainingBrushRenderer->setOccludedEdgeColor(RgbaF{
    pref(Preferences::SelectedEdgeColor).to<RgbF>(),
    pref(Preferences::OccludedSelectedEdgeAlpha)});
  m_remainingBrushRenderer->setTint(true);
  m_remainingBrushRenderer->setTintColor(pref(Preferences::SelectedFaceColor));
  m_remainingBrushRenderer->render(renderContext, renderBatch);

  m_clippedBrushRenderer->setFaceColor(pref(Preferences::FaceColor));
  m_clippedBrushRenderer->setEdgeColor(
    RgbaF{pref(Preferences::EdgeColor).to<RgbF>(), 0.5f});
  m_clippedBrushRenderer->setShowEdges(true);
  m_clippedBrushRenderer->setTint(false);
  m_clippedBrushRenderer->setForceTransparent(true);
  m_clippedBrushRenderer->setTransparencyAlpha(0.5f);
  m_clippedBrushRenderer->render(renderContext, renderBatch);

  m_remainingPatchRenderer->setDefaultColor(pref(Preferences::FaceColor));
  m_remainingPatchRenderer->setEdgeColor(pref(Preferences::SelectedEdgeColor));
  m_remainingPatchRenderer->setShowEdges(true);
  m_remainingPatchRenderer->setShowOccludedEdges(true);
  m_remainingPatchRenderer->setOccludedEdgeColor(RgbaF{
    pref(Preferences::SelectedEdgeColor).to<RgbF>(),
    pref(Preferences::OccludedSelectedEdgeAlpha)});
  m_remainingPatchRenderer->setTint(true);
  m_remainingPatchRenderer->setTintColor(pref(Preferences::SelectedFaceColor));
  m_remainingPatchRenderer->setForceTransparent(false);
  m_remainingPatchRenderer->setTransparencyAlpha(1.0f);
  m_remainingPatchRenderer->renderOpaque(renderContext, renderBatch);
  m_remainingPatchRenderer->renderTransparent(renderContext, renderBatch);

  m_clippedPatchRenderer->setDefaultColor(pref(Preferences::FaceColor));
  m_clippedPatchRenderer->setEdgeColor(
    RgbaF{pref(Preferences::EdgeColor).to<RgbF>(), 0.5f});
  m_clippedPatchRenderer->setShowEdges(true);
  m_clippedPatchRenderer->setShowOccludedEdges(false);
  m_clippedPatchRenderer->setTint(false);
  m_clippedPatchRenderer->setForceTransparent(true);
  m_clippedPatchRenderer->setTransparencyAlpha(0.5f);
  m_clippedPatchRenderer->renderOpaque(renderContext, renderBatch);
  m_clippedPatchRenderer->renderTransparent(renderContext, renderBatch);
}

void ClipTool::renderStrategy(
  render::RenderContext& renderContext,
  render::RenderBatch& renderBatch,
  const mdl::PickResult& pickResult)
{
  if (!validateStrategyFaceHandle())
  {
    return;
  }
  if (m_strategy)
  {
    m_strategy->render(renderContext, renderBatch, pickResult);
  }
}

void ClipTool::renderFeedback(
  render::RenderContext& renderContext,
  render::RenderBatch& renderBatch,
  const vm::vec3d& point) const
{
  if (hasVolume() || hasTrimFace())
  {
    return;
  }

  if (hasPolygon())
  {
    auto renderService = render::RenderService{renderContext, renderBatch};
    renderService.setForegroundColor(pref(Preferences::ClipHandleColor));
    renderService.renderHandle(vm::vec3f{point});
    return;
  }

  if (m_strategy)
  {
    m_strategy->renderFeedback(renderContext, renderBatch, point);
  }
  else
  {
    renderPointClipFeedback(renderContext, renderBatch, point);
  }
}

bool ClipTool::hasBrushes() const
{
  return m_document.map().selection().hasBrushes();
}

bool ClipTool::hasGeometry() const
{
  const auto& selection = m_document.map().selection();
  return selection.hasBrushes() || selection.hasPatches();
}

bool ClipTool::canClip() const
{
  return !hasVolume() && !hasPolygon() && !hasTrimFace() && hasGeometry() && m_strategy
         && m_strategy->canClip()
         && (!m_strategy->isFaceStrategy() || isFaceHandleValid(m_strategy->faceHandle()));
}

void ClipTool::performClip()
{
  performAction();
}

bool ClipTool::performAction()
{
  cancelPendingSelectionSwap();

  if (m_dragging)
  {
    return false;
  }

  if (hasVolume())
  {
    return performSubtract();
  }

  if (hasPolygon())
  {
    return performPolygonFullDepthSubtract();
  }

  if (hasTrimFace())
  {
    return performAutoTrim();
  }

  if (!canClip())
  {
    return false;
  }

  const auto ignoreNotifications = kdl::set_temp{m_ignoreNotifications};

  auto& map = m_document.map();
  auto toRemove = std::vector<mdl::Node*>{};
  toRemove.reserve(map.selection().brushes.size() + map.selection().patches.size());
  for (auto* brush : map.selection().brushes)
  {
    toRemove.push_back(brush);
  }
  for (auto* patch : map.selection().patches)
  {
    toRemove.push_back(patch);
  }
  if (toRemove.empty())
  {
    return false;
  }

  auto preClipSnapshot = captureSnapshot();
  const auto preClipFaceHandle = m_strategy ? m_strategy->faceHandle() : std::nullopt;
  auto restorePreClip = [&]() {
    if (preClipFaceHandle)
    {
      m_strategy = makeFaceClipStrategy();
      m_strategy->setFace(*preClipFaceHandle);
      update();
    }
    else
    {
      restoreSnapshot(std::move(preClipSnapshot));
    }
  };

  const auto txName =
    map.selection().hasPatches()
      ? (map.selection().hasBrushes() ? "Clip Geometry" : "Clip Patches")
      : "Clip Brushes";
  auto transaction = mdl::Transaction{map, txName};

  const auto toAdd = clipBrushes();
  size_t expectedAdded = 0u;
  for (const auto& entry : toAdd)
  {
    expectedAdded += entry.second.size();
  }
  const auto addedNodes = addNodes(map, toAdd);
  if (addedNodes.size() != expectedAdded)
  {
    transaction.cancel();
    restorePreClip();
    return false;
  }

  deselectNodes(map, toRemove);
  removeNodes(map, toRemove);
  selectNodes(map, addedNodes);
  if (!transaction.commit())
  {
    restorePreClip();
    return false;
  }

  clearHistory();
  update();
  volumeDidChangeNotifier();
  return true;
}

kdl::flat_map<mdl::Node*, std::vector<mdl::Node*>> ClipTool::clipBrushes()
{
  auto result = kdl::flat_map<mdl::Node*, std::vector<mdl::Node*>>{};
  if (!m_frontBrushes.empty())
  {
    if (keepFrontBrushes())
    {
      result = kdl::map_merge(result, m_frontBrushes);
      m_frontBrushes.clear();
    }
    else
    {
      kdl::map_clear_and_delete(m_frontBrushes);
    }
  }

  if (!m_backBrushes.empty())
  {
    if (keepBackBrushes())
    {
      result = kdl::map_merge(result, m_backBrushes);
      m_backBrushes.clear();
    }
    else
    {
      kdl::map_clear_and_delete(m_backBrushes);
    }
  }

  resetStrategy();
  return result;
}

std::optional<vm::vec3d> ClipTool::defaultClipPointPos() const
{
  return m_document.map().selectionBounds()
         | kdl::optional_transform([](const auto& bounds) { return bounds.center(); });
}

bool ClipTool::canAddPoint(const vm::vec3d& point) const
{
  if (hasVolume() || !worldBounds().contains(point))
  {
    return false;
  }

  if (hasPolygon())
  {
    if (m_polygonClosed || !hasGeometry())
    {
      return false;
    }
    const vm::vec3d proj =
      m_polygonPlane ? projectPointOntoPlane(point, *m_polygonPlane) : point;
    if (!worldBounds().contains(proj))
    {
      return false;
    }
    return std::ranges::none_of(m_polygonPoints, [&](const auto& p) {
      return vm::is_equal(p, proj, vm::Cd::almost_zero());
    });
  }

  return hasGeometry() && (!m_strategy || m_strategy->canAddPoint(point));
}

bool ClipTool::hasPoints() const
{
  return hasPolygon() || (m_strategy && m_strategy->hasPoints());
}

size_t ClipTool::pointCount() const
{
  if (hasPolygon())
  {
    return m_polygonPoints.size();
  }
  if (m_strategy)
  {
    return m_strategy->explicitPointCount();
  }
  return 0u;
}

void ClipTool::addPoint(const vm::vec3d& point, const std::vector<vm::vec3d>& helpVectors)
{
  contract_pre(canAddPoint(point));

  cancelPendingSelectionSwap();
  m_justEnteredPolygonFromThreePts = false;

  if (m_trimFaceHandle || m_hoveredTrimFace)
  {
    m_trimFaceHandle = std::nullopt;
    m_hoveredTrimFace = std::nullopt;
    parametersDidChangeNotifier();
  }

  auto preSnapshot = captureSnapshot();

  if (hasPolygon())
  {
    const vm::vec3d coplanarPt =
      m_polygonPlane ? projectPointOntoPlane(point, *m_polygonPlane) : point;
    m_polygonPoints.push_back(coplanarPt);
    m_polygonHelpVectors.push_back(helpVectors);
    recomputePolygonDecomposition();
    pushHistory("Add Polygon Point", std::move(preSnapshot));
    volumeDidChangeNotifier();
    refreshViews();
    return;
  }

  if (m_strategy && !m_strategy->isFaceStrategy() && m_strategy->explicitPointCount() == 3u)
  {
    auto pts = m_strategy->explicitPoints();
    auto helps = m_strategy->explicitHelpVectors();
    m_polygonPlane = computeOrientedPlaneFromPoints(pts[0], pts[1], pts[2], helps);
    if (!m_polygonPlane)
    {
      m_polygonPlane = vm::plane3d{pts[0], vm::vec3d{0, 0, 1}};
    }

    const vm::vec3d coplanarPt = projectPointOntoPlane(point, *m_polygonPlane);
    pts.push_back(coplanarPt);
    helps.push_back(helpVectors);

    m_strategy.reset();
    clearRenderers();
    clearBrushes();

    m_polygonPoints = std::move(pts);
    m_polygonHelpVectors = std::move(helps);
    m_polygonClosed = false;
    m_justEnteredPolygonFromThreePts = true;
    m_enteredPolygonFromThreePtsTime = std::chrono::steady_clock::now();
    recomputePolygonDecomposition();

    pushHistory("Add Polygon Point", std::move(preSnapshot));
    volumeDidChangeNotifier();
    refreshViews();
    return;
  }

  if (!m_strategy)
  {
    m_strategy = makePointClipStrategy();
  }

  m_strategy->addPoint(point, helpVectors);
  pushHistory("Add Clip Point", std::move(preSnapshot));
  update();
  volumeDidChangeNotifier();
}

bool ClipTool::canRemoveLastPoint() const
{
  if (hasPolygon())
  {
    return !m_polygonPoints.empty();
  }
  return m_strategy && m_strategy->canRemoveLastPoint();
}

bool ClipTool::removeLastPoint()
{
  if (!canRemoveLastPoint())
  {
    return false;
  }

  m_justEnteredPolygonFromThreePts = false;
  auto preSnapshot = captureSnapshot();

  if (hasPolygon())
  {
    cancelPolygonExtrudePreview();

    if (m_polygonClosed)
    {
      m_polygonClosed = false;
      if (m_polygonPoints.size() == 3u)
      {
        auto pts = std::move(m_polygonPoints);
        auto helps = std::move(m_polygonHelpVectors);
        clearPolygonState();

        auto strat = makePointClipStrategy();
        for (size_t i = 0u; i < pts.size(); ++i)
        {
          strat->addPoint(
            pts[i], i < helps.size() ? helps[i] : std::vector<vm::vec3d>{});
        }
        m_strategy = std::move(strat);
        pushHistory("Reopen Polygon", std::move(preSnapshot));
        update();
        volumeDidChangeNotifier();
        return true;
      }

      recomputePolygonDecomposition();
      pushHistory("Reopen Polygon", std::move(preSnapshot));
      volumeDidChangeNotifier();
      refreshViews();
      return true;
    }

    m_polygonPoints.pop_back();
    if (!m_polygonHelpVectors.empty())
    {
      m_polygonHelpVectors.pop_back();
    }

    if (m_polygonPoints.size() <= 3u)
    {
      auto pts = std::move(m_polygonPoints);
      auto helps = std::move(m_polygonHelpVectors);
      clearPolygonState();

      if (!pts.empty())
      {
        auto strat = makePointClipStrategy();
        for (size_t i = 0u; i < pts.size(); ++i)
        {
          strat->addPoint(
            pts[i], i < helps.size() ? helps[i] : std::vector<vm::vec3d>{});
        }
        m_strategy = std::move(strat);
      }
      pushHistory("Remove Polygon Point", std::move(preSnapshot));
      update();
      volumeDidChangeNotifier();
      return true;
    }

    recomputePolygonDecomposition();
    pushHistory("Remove Polygon Point", std::move(preSnapshot));
    volumeDidChangeNotifier();
    refreshViews();
    return true;
  }

  m_strategy->removeLastPoint();
  if (!m_strategy->hasPoints())
  {
    m_strategy.reset();
  }
  pushHistory("Remove Clip Point", std::move(preSnapshot));
  update();
  volumeDidChangeNotifier();
  return true;
}

std::optional<std::tuple<vm::vec3d, vm::vec3d>> ClipTool::beginDragPoint(
  const mdl::PickResult& pickResult)
{
  contract_pre(!m_dragging);

  if (hasPolygon())
  {
    using namespace mdl::HitFilters;
    const auto& hit = pickResult.first(type(PointHitType));
    if (!hit.isMatch())
    {
      return std::nullopt;
    }
    const size_t idx = hit.target<size_t>();
    if (idx >= m_polygonPoints.size())
    {
      return std::nullopt;
    }
    m_justEnteredPolygonFromThreePts = false;
    m_polygonDragState =
      PolygonDragState{idx, m_polygonPoints[idx], captureSnapshot()};
    m_dragging = true;
    return {{m_polygonPoints[idx], hit.hitPoint()}};
  }

  if (m_strategy)
  {
    const auto handlePositionAndHitPoint = m_strategy->canDragPoint(pickResult);
    if (handlePositionAndHitPoint)
    {
      m_pointDragPreSnapshot = captureSnapshot();
      m_pointDragStartPoints = m_strategy->explicitPoints();
      m_strategy->beginDragPoint(pickResult);
      m_dragging = true;
      return handlePositionAndHitPoint;
    }
  }

  return std::nullopt;
}

void ClipTool::beginDragLastPoint()
{
  contract_pre(!m_dragging);

  if (hasPolygon())
  {
    contract_pre(!m_polygonPoints.empty());
    const size_t idx = m_polygonPoints.size() - 1u;
    m_justEnteredPolygonFromThreePts = false;
    m_polygonDragState =
      PolygonDragState{idx, m_polygonPoints[idx], captureSnapshot()};
    m_dragging = true;
    return;
  }

  contract_pre(m_strategy != nullptr);
  m_pointDragPreSnapshot = captureSnapshot();
  m_pointDragStartPoints = m_strategy->explicitPoints();
  m_strategy->beginDragLastPoint();
  m_dragging = true;
}

bool ClipTool::dragPoint(
  const vm::vec3d& newPosition, const std::vector<vm::vec3d>& helpVectors)
{
  contract_pre(m_dragging);

  if (hasPolygon())
  {
    contract_pre(m_polygonDragState.has_value());
    const vm::vec3d coplanarPos =
      m_polygonPlane ? projectPointOntoPlane(newPosition, *m_polygonPlane) : newPosition;
    for (size_t i = 0u; i < m_polygonPoints.size(); ++i)
    {
      if (
        i != m_polygonDragState->index
        && vm::is_equal(m_polygonPoints[i], coplanarPos, vm::Cd::almost_zero()))
      {
        return false;
      }
    }
    m_polygonPoints[m_polygonDragState->index] = coplanarPos;
    recomputePolygonDecomposition();
    refreshViews();
    return true;
  }

  contract_pre(m_strategy != nullptr);

  if (!m_strategy->dragPoint(newPosition, helpVectors))
  {
    return false;
  }

  update();
  return true;
}

void ClipTool::endDragPoint()
{
  contract_pre(m_dragging);

  if (hasPolygon() && m_polygonDragState)
  {
    const size_t idx = m_polygonDragState->index;
    const bool moved =
      idx < m_polygonPoints.size()
      && !vm::is_equal(
        m_polygonPoints[idx], m_polygonDragState->originalPosition, vm::Cd::almost_zero());
    if (moved)
    {
      pushHistory("Move Polygon Vertex", std::move(m_polygonDragState->preDragSnapshot));
    }
    m_polygonDragState = std::nullopt;
    m_dragging = false;
    volumeDidChangeNotifier();
    refreshViews();
    return;
  }

  contract_pre(m_strategy != nullptr);

  m_strategy->endDragPoint();
  m_dragging = false;
  if (
    m_pointDragPreSnapshot && m_strategy->explicitPoints() != m_pointDragStartPoints)
  {
    pushHistory("Move Clip Point", std::move(*m_pointDragPreSnapshot));
    volumeDidChangeNotifier();
  }
  m_pointDragPreSnapshot = std::nullopt;
  m_pointDragStartPoints.clear();
  refreshViews();
}

void ClipTool::cancelDragPoint()
{
  contract_pre(m_dragging);

  if (hasPolygon() && m_polygonDragState)
  {
    const size_t idx = m_polygonDragState->index;
    if (idx < m_polygonPoints.size())
    {
      m_polygonPoints[idx] = m_polygonDragState->originalPosition;
    }
    m_polygonDragState = std::nullopt;
    m_dragging = false;
    recomputePolygonDecomposition();
    refreshViews();
    return;
  }

  contract_pre(m_strategy != nullptr);

  m_strategy->cancelDragPoint();
  m_dragging = false;
  m_pointDragPreSnapshot = std::nullopt;
  m_pointDragStartPoints.clear();
  update();
}

void ClipTool::setFace(const mdl::BrushFaceHandle& faceHandle)
{
  if (!hasGeometry() || hasVolume())
  {
    return;
  }
  cancelPendingSelectionSwap();
  clearPolygonState();
  m_trimFaceHandle = std::nullopt;
  m_hoveredTrimFace = std::nullopt;
  clearHistory();
  m_strategy = makeFaceClipStrategy();
  m_strategy->setFace(faceHandle);
  update();
  parametersDidChangeNotifier();
  volumeDidChangeNotifier();
}

bool ClipTool::reset()
{
  const bool hadAny =
    m_strategy != nullptr || hasPolygon() || hasVolume() || hasTrimFace()
    || !m_extrudePreviewNodes.empty();
  if (!hadAny)
  {
    return false;
  }

  clearAllState(true);
  refreshViews();
  return true;
}

bool ClipTool::cancel()
{
  return reset();
}

bool ClipTool::canUndo() const
{
  return !m_undoStack.empty();
}

bool ClipTool::canRedo() const
{
  return !m_redoStack.empty();
}

const std::string* ClipTool::undoName() const
{
  return m_undoStack.empty() ? nullptr : &m_undoStack.back().name;
}

const std::string* ClipTool::redoName() const
{
  return m_redoStack.empty() ? nullptr : &m_redoStack.back().name;
}

bool ClipTool::undo()
{
  if (m_undoStack.empty())
  {
    return false;
  }

  auto entry = std::move(m_undoStack.back());
  m_undoStack.pop_back();
  m_redoStack.push_back(HistoryEntry{entry.name, captureSnapshot()});

  restoreSnapshot(std::move(entry.state));
  volumeDidChangeNotifier();
  undoStateDidChangeNotifier();
  refreshViews();
  return true;
}

bool ClipTool::redo()
{
  if (m_redoStack.empty())
  {
    return false;
  }

  auto entry = std::move(m_redoStack.back());
  m_redoStack.pop_back();
  m_undoStack.push_back(HistoryEntry{entry.name, captureSnapshot()});

  restoreSnapshot(std::move(entry.state));
  volumeDidChangeNotifier();
  undoStateDidChangeNotifier();
  refreshViews();
  return true;
}

void ClipTool::clearHistory()
{
  const bool hadHistory = !m_undoStack.empty() || !m_redoStack.empty();
  m_undoStack.clear();
  m_redoStack.clear();
  if (hadHistory)
  {
    undoStateDidChangeNotifier();
  }
}

void ClipTool::clearRedoHistory()
{
  if (!m_redoStack.empty())
  {
    m_redoStack.clear();
    undoStateDidChangeNotifier();
  }
}

ClipTool::StateSnapshot ClipTool::captureSnapshot() const
{
  StateSnapshot snap;
  if (m_strategy && !m_strategy->isFaceStrategy())
  {
    snap.clipPoints = m_strategy->explicitPoints();
    snap.clipHelpVectors = m_strategy->explicitHelpVectors();
  }
  snap.polygonPoints = m_polygonPoints;
  snap.polygonHelpVectors = m_polygonHelpVectors;
  snap.polygonPlane = m_polygonPlane;
  snap.polygonClosed = m_polygonClosed;
  snap.volumeBrushes = m_volumeBrushes;
  snap.volumeBaseDecomp = m_volumeBaseDecomp;
  snap.volumeDepthMin = m_volumeDepthMin;
  snap.volumeDepthMax = m_volumeDepthMax;
  return snap;
}

void ClipTool::restoreSnapshot(StateSnapshot snapshot)
{
  m_strategy.reset();
  clearRenderers();
  clearBrushes();
  clearPolygonState();
  m_volumeBrushes.clear();
  m_volumeBaseDecomp = std::nullopt;
  m_volumeDepthMin = 0.0;
  m_volumeDepthMax = 0.0;
  m_volumePreviewNodes.clear();
  m_volumeBrushRenderer->clear();

  if (!snapshot.volumeBrushes.empty())
  {
    m_volumeBrushes = std::move(snapshot.volumeBrushes);
    m_volumeBaseDecomp = std::move(snapshot.volumeBaseDecomp);
    m_volumeDepthMin = snapshot.volumeDepthMin;
    m_volumeDepthMax = snapshot.volumeDepthMax;
    rebuildVolumePreviewNodes();
    return;
  }

  if (!snapshot.polygonPoints.empty())
  {
    m_polygonPoints = std::move(snapshot.polygonPoints);
    m_polygonHelpVectors = std::move(snapshot.polygonHelpVectors);
    m_polygonPlane = snapshot.polygonPlane;
    m_polygonClosed = snapshot.polygonClosed;
    recomputePolygonDecomposition();
    return;
  }

  if (!snapshot.clipPoints.empty())
  {
    auto strat = makePointClipStrategy();
    for (size_t i = 0u; i < snapshot.clipPoints.size(); ++i)
    {
      strat->addPoint(
        snapshot.clipPoints[i],
        i < snapshot.clipHelpVectors.size() ? snapshot.clipHelpVectors[i]
                                            : std::vector<vm::vec3d>{});
    }
    m_strategy = std::move(strat);
    update();
  }
}

void ClipTool::pushHistory(std::string actionName, StateSnapshot preSnapshot)
{
  m_undoStack.push_back(HistoryEntry{std::move(actionName), std::move(preSnapshot)});
  m_redoStack.clear();
  m_lastHistoryModCount = m_document.map().modificationCount();
  undoStateDidChangeNotifier();
}

void ClipTool::clearAllState(const bool notify)
{
  const bool hadTrim = m_trimFaceHandle.has_value();

  cancelPendingSelectionSwap();
  m_strategy.reset();
  clearRenderers();
  clearBrushes();
  clearPolygonState();

  m_volumeBrushRenderer->clear();
  m_volumePreviewNodes.clear();
  m_volumeBrushes.clear();
  m_volumeBaseDecomp = std::nullopt;
  m_volumeDepthMin = 0.0;
  m_volumeDepthMax = 0.0;

  m_trimFaceHandle = std::nullopt;
  m_hoveredTrimFace = std::nullopt;
  m_pointDragPreSnapshot = std::nullopt;
  m_pointDragStartPoints.clear();
  m_dragging = false;

  if (notify)
  {
    clearHistory();
    volumeDidChangeNotifier();
    if (hadTrim)
    {
      parametersDidChangeNotifier();
    }
  }
  else
  {
    m_undoStack.clear();
    m_redoStack.clear();
  }
}

bool ClipTool::validateStrategyFaceHandle()
{
  if (!m_strategy || !m_strategy->isFaceStrategy())
  {
    return true;
  }
  if (isFaceHandleValid(m_strategy->faceHandle()))
  {
    return true;
  }
  m_strategy.reset();
  clearRenderers();
  clearBrushes();
  parametersDidChangeNotifier();
  volumeDidChangeNotifier();
  return false;
}

bool ClipTool::isFaceHandleValid(
  const std::optional<mdl::BrushFaceHandle>& faceHandle) const
{
  if (!faceHandle)
  {
    return false;
  }
  const auto* node = faceHandle->node();
  if (!node)
  {
    return false;
  }
  const auto& map = m_document.map();
  if (!node->isDescendantOf(map.worldNode()))
  {
    return false;
  }
  if (faceHandle->faceIndex() >= node->brush().faceCount())
  {
    return false;
  }
  const auto& editorContext = map.editorContext();
  return editorContext.selectable(*node)
         && editorContext.selectable(*node, faceHandle->face())
         && mdl::findOutermostClosedGroup(node) == nullptr;
}

bool ClipTool::isTrimFaceValid() const
{
  return isFaceHandleValid(m_trimFaceHandle);
}

bool ClipTool::isHoveredTrimFaceValid() const
{
  return isFaceHandleValid(m_hoveredTrimFace);
}

void ClipTool::resetStrategy()
{
  m_strategy.reset();
  update();
}

void ClipTool::update()
{
  clearRenderers();
  clearBrushes();

  updateBrushes();
  updateRenderers();

  refreshViews();
}

void ClipTool::clearBrushes()
{
  kdl::map_clear_and_delete(m_frontBrushes);
  kdl::map_clear_and_delete(m_backBrushes);
}

void ClipTool::updateBrushes()
{
  if (!validateStrategyFaceHandle())
  {
    return;
  }
  if (!canClip())
  {
    return;
  }

  auto& map = m_document.map();
  const auto& brushNodes = map.selection().brushes;
  const auto& patchNodes = map.selection().patches;
  const auto& wb = map.worldBounds();

  const auto clip =
    [&](auto* node, const auto& p1, const auto& p2, const auto& p3, auto& brushMap) {
      auto brush = node->brush();
      const auto beforeFits = mdl::captureBrushHotspotFits(map, brush);
      mdl::BrushFace::create(
        p1,
        p2,
        p3,
        map.currentMaterialName(),
        mdl::UvAttributes{},
        mdl::SurfaceAttributes{},
        map.worldNode().mapFormat())
        | kdl::and_then([&](mdl::BrushFace&& clipFace) {
            setFaceAttributes(brush.faces(), clipFace);
            return brush.clip(wb, std::move(clipFace));
          })
        | kdl::transform([&]() {
            mdl::refitBrushHotspotFits(map, brush, beforeFits, true, true, false);
            brushMap[node->parent()].push_back(new mdl::BrushNode(std::move(brush)));
          })
        | kdl::transform_error(
          [&](auto e) { map.logger().error() << "Could not clip brush: " << e.msg; });
    };

  const auto points = m_strategy->getPoints();
  contract_assert(points.size() == 3);

  for (auto* brushNode : brushNodes)
  {
    clip(brushNode, points[0], points[1], points[2], m_frontBrushes);
    clip(brushNode, points[0], points[2], points[1], m_backBrushes);
  }

  if (!patchNodes.empty())
  {
    if (
      const auto frontPlane = vm::from_points(
        vm::correct(points[0]), vm::correct(points[1]), vm::correct(points[2])))
    {
      const auto backPlane = frontPlane->flip();
      for (auto* patchNode : patchNodes)
      {
        const auto& srcPatch = patchNode->patch();
        auto* const srcMaterial = const_cast<gl::Material*>(srcPatch.material());
        for (auto& clipped : mdl::clipPatchByPlane(srcPatch, *frontPlane))
        {
          clipped.setMaterial(srcMaterial);
          m_frontBrushes[patchNode->parent()].push_back(
            new mdl::PatchNode{std::move(clipped)});
        }
        for (auto& clipped : mdl::clipPatchByPlane(srcPatch, backPlane))
        {
          clipped.setMaterial(srcMaterial);
          m_backBrushes[patchNode->parent()].push_back(
            new mdl::PatchNode{std::move(clipped)});
        }
      }
    }
  }
}

void ClipTool::setFaceAttributes(
  const std::vector<mdl::BrushFace>& faces, mdl::BrushFace& toSet) const
{
  contract_pre(!faces.empty());

  auto faceIt = std::begin(faces);
  auto faceEnd = std::end(faces);
  auto bestMatch = faceIt++;

  while (faceIt != faceEnd)
  {
    const auto& face = *faceIt;

    const auto bestDiff = bestMatch->boundary().normal - toSet.boundary().normal;
    const auto curDiff = face.boundary().normal - toSet.boundary().normal;
    if (vm::squared_length(curDiff) < vm::squared_length(bestDiff))
    {
      bestMatch = faceIt;
    }

    ++faceIt;
  }

  toSet.copyAttributes(*bestMatch);
}

void ClipTool::clearRenderers()
{
  m_remainingBrushRenderer->clear();
  m_clippedBrushRenderer->clear();
  m_remainingPatchRenderer->clear();
  m_clippedPatchRenderer->clear();
}

void ClipTool::updateRenderers()
{
  if (!canClip())
  {
    return;
  }

  if (keepFrontBrushes())
  {
    addBrushesToRenderer(
      m_frontBrushes, *m_remainingBrushRenderer, *m_remainingPatchRenderer);
  }
  else
  {
    addBrushesToRenderer(
      m_frontBrushes, *m_clippedBrushRenderer, *m_clippedPatchRenderer);
  }

  if (keepBackBrushes())
  {
    addBrushesToRenderer(
      m_backBrushes, *m_remainingBrushRenderer, *m_remainingPatchRenderer);
  }
  else
  {
    addBrushesToRenderer(
      m_backBrushes, *m_clippedBrushRenderer, *m_clippedPatchRenderer);
  }
}

void ClipTool::addBrushesToRenderer(
  const kdl::flat_map<mdl::Node*, std::vector<mdl::Node*>>& map,
  render::BrushRenderer& brushRenderer,
  render::PatchRenderer& patchRenderer)
{
  for (const auto& [parent, nodes] : map)
  {
    for (auto* node : nodes)
    {
      node->accept(kdl::overload(
        [](const mdl::WorldNode&) {},
        [](const mdl::LayerNode&) {},
        [](const mdl::GroupNode&) {},
        [](const mdl::EntityNode&) {},
        [&](mdl::BrushNode& brushNode) { brushRenderer.addBrush(brushNode); },
        [&](mdl::PatchNode& patchNode) { patchRenderer.addPatch(patchNode); }));
    }
  }
}

bool ClipTool::keepFrontBrushes() const
{
  return m_clipSide != ClipSide::Back;
}

bool ClipTool::keepBackBrushes() const
{
  return m_clipSide != ClipSide::Front;
}

bool ClipTool::doActivate()
{
  connectObservers();
  clearAllState(false);
  refreshViews();
  return true;
}

bool ClipTool::doDeactivate()
{
  m_notifierConnection.disconnect();
  clearAllState(false);
  refreshViews();
  return true;
}

void ClipTool::connectObservers()
{
  m_notifierConnection +=
    m_document.documentWasLoadedNotifier.connect(this, &ClipTool::documentWasLoaded);
  m_notifierConnection +=
    m_document.documentDidChangeNotifier.connect([&]() { refresh(); });
  m_notifierConnection +=
    m_document.selectionDidChangeNotifier.connect(this, &ClipTool::selectionDidChange);
  m_notifierConnection +=
    m_document.nodesWillBeRemovedNotifier.connect(this, &ClipTool::nodesWillBeRemoved);
  m_notifierConnection +=
    m_document.nodesWereRemovedNotifier.connect(this, &ClipTool::nodesWereRemoved);
  m_notifierConnection +=
    m_document.nodesDidChangeNotifier.connect(this, &ClipTool::nodesDidChange);
  m_notifierConnection +=
    m_document.nodeVisibilityDidChangeNotifier.connect(this, &ClipTool::nodeStateDidChange);
  m_notifierConnection +=
    m_document.nodeLockingDidChangeNotifier.connect(this, &ClipTool::nodeStateDidChange);
  m_notifierConnection += m_document.editorContextDidChangeNotifier.connect([this]() {
    bool needsRefresh = !validateStrategyFaceHandle();
    bool changedTrim = false;
    if (m_hoveredTrimFace && !isHoveredTrimFaceValid())
    {
      m_hoveredTrimFace = std::nullopt;
      needsRefresh = true;
    }
    if (m_trimFaceHandle && !isTrimFaceValid())
    {
      m_trimFaceHandle = std::nullopt;
      changedTrim = true;
      needsRefresh = true;
    }
    if (changedTrim)
    {
      parametersDidChangeNotifier();
      volumeDidChangeNotifier();
    }
    if (needsRefresh)
    {
      refreshViews();
    }
  });
  m_notifierConnection +=
    m_document.groupWasOpenedNotifier.connect(this, &ClipTool::handleGroupStateChanged);
  m_notifierConnection +=
    m_document.groupWasClosedNotifier.connect(this, &ClipTool::handleGroupStateChanged);
}

void ClipTool::refresh()
{
  cancelPendingSelectionSwap();

  if (!m_ignoreNotifications && !m_dragging)
  {
    if (
      (canUndo() || canRedo())
      && m_document.map().modificationCount() != m_lastHistoryModCount)
    {
      clearHistory();
    }
    if (!hasVolume() && !hasPolygon())
    {
      update();
    }
  }
}

void ClipTool::documentWasLoaded()
{
  clearAllState(true);
  refreshViews();
}

void ClipTool::selectionDidChange(const mdl::SelectionChange& selectionChange)
{
  cancelPendingSelectionSwap();

  if (m_hoveredTrimFace)
  {
    m_hoveredTrimFace = std::nullopt;
    refreshViews();
  }

  if (m_ignoreNotifications)
  {
    return;
  }

  if (hasVolume())
  {
    return;
  }

  if (hasPolygon() && !m_dragging)
  {
    const auto& sel = m_document.map().selection();
    std::unordered_set<const mdl::Node*> newlySelected{
      selectionChange.selectedNodes.begin(), selectionChange.selectedNodes.end()};
    const bool hasSurvivingGeometry =
      std::ranges::any_of(
        sel.brushes,
        [&](const auto* b) { return b != nullptr && !newlySelected.contains(b); })
      || std::ranges::any_of(
        sel.patches,
        [&](const auto* p) { return p != nullptr && !newlySelected.contains(p); });

    if (!hasSurvivingGeometry)
    {
      clearPolygonState();
      m_volumeBrushRenderer->clear();
      clearHistory();
      volumeDidChangeNotifier();
      refreshViews();
    }
    return;
  }

  update();
}

void ClipTool::nodesWillBeRemoved(const std::vector<mdl::Node*>& nodes)
{
  cancelPendingSelectionSwap();

  bool changedStrategy = false;
  bool changedTrim = false;
  bool changedHover = false;

  if (m_strategy && m_strategy->isFaceStrategy())
  {
    if (const auto handle = m_strategy->faceHandle())
    {
      const auto* stratTarget = handle->node();
      for (const auto* node : nodes)
      {
        if (
          node != nullptr
          && (node == stratTarget || (stratTarget != nullptr && node->isAncestorOf(*stratTarget))))
        {
          m_strategy.reset();
          clearRenderers();
          clearBrushes();
          changedStrategy = true;
          break;
        }
      }
    }
  }

  if (m_hoveredTrimFace)
  {
    const auto* hoverTarget = m_hoveredTrimFace->node();
    for (const auto* node : nodes)
    {
      if (
        node != nullptr
        && (node == hoverTarget || (hoverTarget != nullptr && node->isAncestorOf(*hoverTarget))))
      {
        m_hoveredTrimFace = std::nullopt;
        changedHover = true;
        break;
      }
    }
  }

  if (m_trimFaceHandle)
  {
    const auto* target = m_trimFaceHandle->node();
    for (const auto* node : nodes)
    {
      if (
        node != nullptr
        && (node == target || (target != nullptr && node->isAncestorOf(*target))))
      {
        m_trimFaceHandle = std::nullopt;
        changedTrim = true;
        break;
      }
    }
  }

  if (changedStrategy || changedTrim)
  {
    parametersDidChangeNotifier();
    volumeDidChangeNotifier();
  }
  if (changedStrategy || changedTrim || changedHover)
  {
    refreshViews();
  }
}

void ClipTool::nodesWereRemoved(const std::vector<mdl::Node*>& nodes)
{
  nodesWillBeRemoved(nodes);
  if (!validateStrategyFaceHandle())
  {
    refreshViews();
  }
}

void ClipTool::nodesDidChange(const std::vector<mdl::Node*>& nodes)
{
  cancelPendingSelectionSwap();

  bool changedStrategy = false;
  bool changedTrim = false;
  bool changedHover = false;

  if (m_strategy && m_strategy->isFaceStrategy())
  {
    if (const auto handle = m_strategy->faceHandle())
    {
      const auto* stratTarget = handle->node();
      for (const auto* node : nodes)
      {
        if (node == stratTarget)
        {
          m_strategy.reset();
          clearRenderers();
          clearBrushes();
          changedStrategy = true;
          break;
        }
      }
    }
    if (!changedStrategy && !validateStrategyFaceHandle())
    {
      changedStrategy = true;
    }
  }

  if (m_hoveredTrimFace)
  {
    const auto* hoverTarget = m_hoveredTrimFace->node();
    for (const auto* node : nodes)
    {
      if (node == hoverTarget)
      {
        m_hoveredTrimFace = std::nullopt;
        changedHover = true;
        break;
      }
    }
  }

  if (m_trimFaceHandle)
  {
    const auto* target = m_trimFaceHandle->node();
    for (const auto* node : nodes)
    {
      if (node == target)
      {
        m_trimFaceHandle = std::nullopt;
        changedTrim = true;
        break;
      }
    }
  }

  if (changedStrategy || changedTrim)
  {
    parametersDidChangeNotifier();
    volumeDidChangeNotifier();
  }
  if (changedStrategy || changedTrim || changedHover)
  {
    refreshViews();
  }
}

void ClipTool::nodeStateDidChange(const std::vector<mdl::Node*>& nodes)
{
  bool changedStrategy = !validateStrategyFaceHandle();
  bool changedTrim = false;
  bool changedHover = false;

  if (m_hoveredTrimFace)
  {
    const auto* hoverTarget = m_hoveredTrimFace->node();
    for (const auto* node : nodes)
    {
      if (
        node != nullptr
        && (node == hoverTarget || (hoverTarget != nullptr && node->isAncestorOf(*hoverTarget))))
      {
        if (!isHoveredTrimFaceValid())
        {
          m_hoveredTrimFace = std::nullopt;
        }
        changedHover = true;
        break;
      }
    }
  }

  if (m_trimFaceHandle)
  {
    const auto* target = m_trimFaceHandle->node();
    for (const auto* node : nodes)
    {
      if (
        node != nullptr
        && (node == target || (target != nullptr && node->isAncestorOf(*target))))
      {
        if (!isTrimFaceValid())
        {
          m_trimFaceHandle = std::nullopt;
        }
        changedTrim = true;
        break;
      }
    }
  }

  if (changedTrim)
  {
    parametersDidChangeNotifier();
    volumeDidChangeNotifier();
  }
  if (changedStrategy || changedTrim || changedHover)
  {
    refreshViews();
  }
}

void ClipTool::handleGroupStateChanged()
{
  cancelPendingSelectionSwap();

  bool needsRefresh = !validateStrategyFaceHandle();
  bool changedTrim = false;

  if (m_hoveredTrimFace && !isHoveredTrimFaceValid())
  {
    m_hoveredTrimFace = std::nullopt;
    needsRefresh = true;
  }
  if (m_trimFaceHandle && !isTrimFaceValid())
  {
    m_trimFaceHandle = std::nullopt;
    changedTrim = true;
    needsRefresh = true;
  }
  if (changedTrim)
  {
    parametersDidChangeNotifier();
    volumeDidChangeNotifier();
  }

  refresh();
  if (needsRefresh)
  {
    refreshViews();
  }
}

} // namespace tb::ui
