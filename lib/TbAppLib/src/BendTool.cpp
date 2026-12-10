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

#include "ui/BendTool.h"

#include "base/PreferenceManager.h"
#include "gl/Camera.h"
#include "mdl/Brush.h"
#include "mdl/BrushFace.h"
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
#include "kd/result.h"

#include "vm/intersection.h"
#include "vm/polygon.h"
#include "vm/scalar.h"
#include "vm/vec.h"

#include <fmt/format.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <unordered_set>

namespace tb::ui
{

const mdl::HitType::Type BendTool::FaceHandleHitType = mdl::HitType::freeType();

BendTool::BendTool(MapDocument& document)
  : Tool{false}
  , m_document{document}
  , m_brushRenderer{std::make_unique<render::BrushRenderer>()}
  , m_patchRenderer{std::make_unique<render::PatchRenderer>(document.map().editorContext())}
{
}

BendTool::~BendTool()
{
  clearPreview();
}

bool BendTool::doActivate()
{
  if (!applies())
  {
    return false;
  }

  connectObservers();
  m_dragging = false;
  m_activeSpec = std::nullopt;
  clearPreview();
  refreshViews();
  return true;
}

bool BendTool::doDeactivate()
{
  m_notifierConnection.disconnect();
  m_dragging = false;
  m_activeSpec = std::nullopt;
  clearPreview();
  refreshViews();
  return true;
}

const mdl::Grid& BendTool::grid() const
{
  return m_document.map().grid();
}

bool BendTool::applies() const
{
  return m_document.map().selection().hasOnlyGeometryNodes();
}

bool BendTool::dragging() const
{
  return m_dragging;
}

bool BendTool::hasPreview() const
{
  return !m_previewBrushes.empty() || !m_previewPatches.empty();
}

int BendTool::slices() const
{
  return m_slices;
}

void BendTool::setSlices(const int slices)
{
  const int clamped = std::clamp(slices, MinSlices, MaxSlices);
  if (m_slices != clamped)
  {
    m_slices = clamped;
    if (m_dragging)
    {
      updatePreview();
    }
    parametersDidChangeNotifier();
    refreshViews();
  }
}

bool BendTool::snapToGrid() const
{
  return m_snapToGrid;
}

void BendTool::setSnapToGrid(const bool snapToGrid)
{
  if (m_snapToGrid != snapToGrid)
  {
    m_snapToGrid = snapToGrid;
    if (m_dragging)
    {
      updatePreview();
    }
    parametersDidChangeNotifier();
    refreshViews();
  }
}

const std::optional<mdl::BendSpec>& BendTool::activeSpec() const
{
  return m_activeSpec;
}

std::optional<mdl::Hit> BendTool::pickFaceHandle(
  const vm::ray3d& pickRay, const gl::Camera& camera, const double handleRadius) const
{
  const auto& map = m_document.map();
  const auto& selection = map.selection();

  std::optional<mdl::Hit> bestHit;
  double bestRayDist = std::numeric_limits<double>::max();

  // First try explicit face center point handles
  for (auto* brushNode : selection.brushes)
  {
    if (!brushNode || brushNode->locked() || !map.editorContext().visible(*brushNode))
    {
      continue;
    }

    for (const auto& face : brushNode->brush().faces())
    {
      const vm::vec3d center = face.boundsCenter();
      if (const auto rayDist = camera.pickPointHandle(pickRay, center, handleRadius * 1.5))
      {
        if (*rayDist < bestRayDist)
        {
          bestRayDist = *rayDist;
          BendHandleData data;
          data.center = center;
          data.normal = vm::normalize(face.boundary().normal);
          data.vertices = face.vertexPositions();
          data.brushNode = brushNode;
          bestHit = mdl::Hit{
            FaceHandleHitType,
            *rayDist,
            vm::point_at_distance(pickRay, *rayDist),
            std::move(data)};
        }
      }
    }
  }

  for (auto* patchNode : selection.patches)
  {
    if (!patchNode || patchNode->locked() || !map.editorContext().visible(*patchNode))
    {
      continue;
    }

    for (const auto& edgeInfo : mdl::openPatchOuterEdges(*patchNode))
    {
      if (edgeInfo.polyline.empty())
      {
        continue;
      }
      const vm::vec3d mid = edgeInfo.polyline[edgeInfo.polyline.size() / 2u];
      if (const auto rayDist = camera.pickPointHandle(pickRay, mid, handleRadius * 1.5))
      {
        if (*rayDist < bestRayDist)
        {
          bestRayDist = *rayDist;
          BendHandleData data;
          data.center = mid;
          data.normal = vm::normalize(edgeInfo.avgOutwardTangent);
          data.vertices = edgeInfo.polyline;
          data.patchNode = patchNode;
          bestHit = mdl::Hit{
            FaceHandleHitType,
            *rayDist,
            vm::point_at_distance(pickRay, *rayDist),
            std::move(data)};
        }
      }
    }
  }

  if (bestHit)
  {
    return bestHit;
  }

  // Fallback: pick directly anywhere on a selected brush face or patch surface
  for (auto* brushNode : selection.brushes)
  {
    if (!brushNode || brushNode->locked() || !map.editorContext().visible(*brushNode))
    {
      continue;
    }

    for (const auto& face : brushNode->brush().faces())
    {
      if (const auto rayDist = face.intersectWithRay(pickRay))
      {
        if (*rayDist < bestRayDist)
        {
          bestRayDist = *rayDist;
          BendHandleData data;
          data.center = face.boundsCenter();
          data.normal = vm::normalize(face.boundary().normal);
          data.vertices = face.vertexPositions();
          data.brushNode = brushNode;
          bestHit = mdl::Hit{
            FaceHandleHitType,
            *rayDist,
            vm::point_at_distance(pickRay, *rayDist),
            std::move(data)};
        }
      }
    }
  }

  for (auto* patchNode : selection.patches)
  {
    if (!patchNode || patchNode->locked() || !map.editorContext().visible(*patchNode))
    {
      continue;
    }

    if (const auto patchHit = mdl::pickPatchSurfaceClosest(*patchNode, pickRay))
    {
      if (patchHit->distance < bestRayDist)
      {
        bestRayDist = patchHit->distance;
        BendHandleData data;
        data.center = patchNode->logicalBounds().center();
        data.normal = patchHit->normal;
        for (const auto& cp : patchNode->patch().controlPoints())
        {
          data.vertices.push_back(cp.xyz());
        }
        data.patchNode = patchNode;
        bestHit = mdl::Hit{
          FaceHandleHitType,
          patchHit->distance,
          patchHit->hitPoint,
          std::move(data)};
      }
    }
  }

  return bestHit;
}

bool BendTool::beginBend(const vm::vec3d& faceCenter, const vm::vec3d& faceNormal)
{
  const auto& map = m_document.map();
  const auto& selection = map.selection();
  if (!selection.hasOnlyGeometryNodes())
  {
    return false;
  }

  if (vm::squared_length(faceNormal) < 1e-8)
  {
    return false;
  }

  vm::vec3d spineAxis = vm::normalize(faceNormal);

  double minProj = std::numeric_limits<double>::max();
  double maxProj = -std::numeric_limits<double>::max();
  for (const auto* brushNode : selection.brushes)
  {
    if (!brushNode)
    {
      continue;
    }
    for (const auto* v : brushNode->brush().vertices())
    {
      const double p = vm::dot(v->position(), spineAxis);
      minProj = std::min(minProj, p);
      maxProj = std::max(maxProj, p);
    }
  }
  for (const auto* patchNode : selection.patches)
  {
    if (!patchNode)
    {
      continue;
    }
    for (const auto& cp : patchNode->patch().controlPoints())
    {
      const double p = vm::dot(cp.xyz(), spineAxis);
      minProj = std::min(minProj, p);
      maxProj = std::max(maxProj, p);
    }
  }

  if (minProj >= maxProj - 1e-6)
  {
    return false;
  }

  const double faceProj = vm::dot(faceCenter, spineAxis);
  // Orient spineAxis so the anchor sits at the opposite end (s=0) and the manipulated
  // face sits near s=1.
  if (std::abs(faceProj - minProj) < std::abs(maxProj - faceProj))
  {
    spineAxis = -spineAxis;
    const double oldMin = minProj;
    minProj = -maxProj;
    maxProj = -oldMin;
  }

  double maxCrossRadius = 0.0;
  for (const auto* brushNode : selection.brushes)
  {
    if (!brushNode)
    {
      continue;
    }
    for (const auto* v : brushNode->brush().vertices())
    {
      const vm::vec3d r = v->position() - faceCenter;
      const vm::vec3d lat = r - vm::dot(r, spineAxis) * spineAxis;
      maxCrossRadius = std::max(maxCrossRadius, vm::length(lat));
    }
  }
  for (const auto* patchNode : selection.patches)
  {
    if (!patchNode)
    {
      continue;
    }
    for (const auto& cp : patchNode->patch().controlPoints())
    {
      const vm::vec3d r = cp.xyz() - faceCenter;
      const vm::vec3d lat = r - vm::dot(r, spineAxis) * spineAxis;
      maxCrossRadius = std::max(maxCrossRadius, vm::length(lat));
    }
  }

  const double spanLength =
    std::max(maxProj - minProj, mdl::Grid::actualSize(map.grid().size()));
  const double anchorProj = minProj;
  const double curFaceProj = vm::dot(faceCenter, spineAxis);

  m_dragging = true;
  m_dragStartCenter = faceCenter;
  m_dragSpineAxis = spineAxis;
  m_dragSpanLength = spanLength;
  m_maxCrossSectionHalf = maxCrossRadius;
  m_dragAnchor = faceCenter + (anchorProj - curFaceProj) * spineAxis;
  m_activeSpec = mdl::BendSpec{
    m_dragAnchor,
    spineAxis,
    vm::vec3d{0, 0, 1},
    vm::vec3d{0, 1, 0},
    spanLength,
    0.0};

  clearPreview();
  return true;
}

void BendTool::updateBend(const vm::vec3d& currentHandlePosition)
{
  if (!m_dragging)
  {
    return;
  }

  const vm::vec3d lateral = currentHandlePosition - m_dragStartCenter;
  const vm::vec3d bendVec =
    lateral - vm::dot(lateral, m_dragSpineAxis) * m_dragSpineAxis;
  const double bendDist = vm::length(bendVec);

  if (bendDist <= 1e-4)
  {
    m_activeSpec = mdl::BendSpec{
      m_dragAnchor,
      m_dragSpineAxis,
      vm::vec3d{0, 0, 1},
      vm::vec3d{0, 1, 0},
      m_dragSpanLength,
      0.0};
    clearPreview();
    refreshViews();
    return;
  }

  const vm::vec3d bendDir = bendVec / bendDist;
  const vm::vec3d hingeRaw = vm::cross(m_dragSpineAxis, bendDir);
  if (vm::squared_length(hingeRaw) < 1e-8)
  {
    return;
  }

  const vm::vec3d hingeAxis = vm::normalize(hingeRaw);
  // Prevent inner arc radius from crossing axis and self-folding geometry
  const double safeMaxAngle =
    m_maxCrossSectionHalf > 1e-3
      ? std::clamp(0.45 * m_dragSpanLength / m_maxCrossSectionHalf, vm::Cd::pi() * 0.25, vm::Cd::pi())
      : vm::Cd::pi();
  const double totalAngle =
    std::clamp(bendDist / std::max(m_dragSpanLength, 1.0), 0.0, safeMaxAngle);

  m_activeSpec = mdl::BendSpec{
    m_dragAnchor,
    m_dragSpineAxis,
    bendDir,
    hingeAxis,
    m_dragSpanLength,
    totalAngle};

  updatePreview();
  refreshViews();
}

bool BendTool::commitBend()
{
  m_dragging = false;
  if (!hasPreview())
  {
    m_activeSpec = std::nullopt;
    clearPreview();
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
  m_activeSpec = std::nullopt;

  if (inPlaceUpdates.empty() && nodesToRemove.empty())
  {
    refreshViews();
    return false;
  }

  auto transaction = mdl::Transaction{map, "Bend Geometry"};
  bool ok = true;
  if (!inPlaceUpdates.empty())
  {
    ok = mdl::updateNodeContents(map, "Bend Geometry", std::move(inPlaceUpdates)) && ok;
  }
  if (ok && topologyChanged && !nodesToRemove.empty())
  {
    kdl::flat_map<mdl::Node*, std::vector<mdl::Node*>> nodesToAdd;
    for (auto& [parent, slabVec] : pendingSlabsByParent)
    {
      auto& dest = nodesToAdd[parent];
      for (auto& slabPtr : slabVec)
      {
        dest.push_back(slabPtr.release());
      }
    }

    mdl::deselectAll(map);
    const auto added = mdl::addNodes(map, nodesToAdd);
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

  if (ok)
  {
    transaction.commit();
  }
  else
  {
    transaction.cancel();
  }

  refreshViews();
  return ok;
}

void BendTool::cancelBend()
{
  m_dragging = false;
  m_activeSpec = std::nullopt;
  clearPreview();
  refreshViews();
}

bool BendTool::cancel()
{
  if (m_dragging || hasPreview())
  {
    cancelBend();
    return true;
  }
  return false;
}

void BendTool::updatePreview()
{
  clearPreview();

  if (!m_activeSpec || std::abs(m_activeSpec->totalAngle) <= 1e-6)
  {
    return;
  }

  const auto& map = m_document.map();
  const auto& selection = map.selection();
  const double gridStep = mdl::Grid::actualSize(map.grid().size());
  const auto mapFormat = map.worldNode().mapFormat();
  const auto& worldBounds = map.worldBounds();

  for (auto* brushNode : selection.brushes)
  {
    if (!brushNode || brushNode->locked())
    {
      continue;
    }

    auto slabs = mdl::bendBrush(
      brushNode->brush(),
      *m_activeSpec,
      m_slices,
      m_snapToGrid,
      gridStep,
      mapFormat,
      worldBounds);
    if (!slabs.empty())
    {
      auto& dest =
        m_previewBrushes.emplace_back(brushNode, std::vector<std::unique_ptr<mdl::BrushNode>>{})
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

    mdl::bendPatch(
      patchNode->patch(), *m_activeSpec, m_snapToGrid, gridStep, worldBounds)
      | kdl::transform([&](mdl::BezierPatch bentPatch) {
          auto node = std::make_unique<mdl::PatchNode>(std::move(bentPatch));
          m_patchRenderer->addPatch(*node);
          m_previewPatches.emplace_back(patchNode, std::move(node));
        })
      | kdl::transform_error([](const Error&) {});
  }
}

void BendTool::clearPreview()
{
  m_brushRenderer->clear();
  m_patchRenderer->clear();
  m_previewBrushes.clear();
  m_previewPatches.clear();
}

void BendTool::render(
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
  const auto& map = m_document.map();
  const auto& selection = map.selection();

  if (!m_dragging)
  {
    std::vector<vm::vec3f> vertexPoints;
    std::vector<vm::vec3f> faceCenters;

    for (const auto* brushNode : selection.brushes)
    {
      if (!brushNode || brushNode->locked() || !map.editorContext().visible(*brushNode))
      {
        continue;
      }
      for (const auto* v : brushNode->brush().vertices())
      {
        vertexPoints.emplace_back(v->position());
      }
      for (const auto& face : brushNode->brush().faces())
      {
        faceCenters.emplace_back(face.boundsCenter());
      }
    }

    for (const auto* patchNode : selection.patches)
    {
      if (!patchNode || patchNode->locked() || !map.editorContext().visible(*patchNode))
      {
        continue;
      }
      for (const auto& cp : patchNode->patch().controlPoints())
      {
        vertexPoints.emplace_back(cp.xyz());
      }
      for (const auto& edgeInfo : mdl::openPatchOuterEdges(*patchNode))
      {
        if (!edgeInfo.polyline.empty())
        {
          faceCenters.emplace_back(edgeInfo.polyline[edgeInfo.polyline.size() / 2u]);
        }
      }
    }

    renderService.setShowOccludedObjectsTransparent();
    if (!vertexPoints.empty())
    {
      renderService.setForegroundColor(RgbaF{0.3f, 0.85f, 1.0f, 0.9f});
      renderService.renderHandles(vertexPoints);
    }
    if (!faceCenters.empty())
    {
      renderService.setForegroundColor(pref(Preferences::HandleColor));
      renderService.renderHandles(faceCenters);
    }

    using namespace mdl::HitFilters;
    if (const auto& hit = pickResult.first(type(FaceHandleHitType)); hit.isMatch())
    {
      const auto& data = hit.target<BendHandleData>();
      renderService.setForegroundColor(pref(Preferences::SelectedHandleColor));
      renderService.renderHandleHighlight(vm::vec3f{data.center});
      renderService.setLineWidth(2.5f);
      if (data.vertices.size() >= 2u)
      {
        std::vector<vm::vec3f> poly;
        poly.reserve(data.vertices.size() + 1u);
        for (const auto& pt : data.vertices)
        {
          poly.emplace_back(pt);
        }
        if (data.brushNode)
        {
          poly.emplace_back(data.vertices.front());
        }
        renderService.renderLineStrip(poly);
      }
    }
  }
  else if (m_activeSpec)
  {
    // Draw live cantilever arc curve from anchor to manipulated face
    std::vector<vm::vec3f> arcPts;
    constexpr size_t ArcSteps = 24u;
    arcPts.reserve(ArcSteps + 1u);
    for (size_t i = 0u; i <= ArcSteps; ++i)
    {
      const double t = static_cast<double>(i) / static_cast<double>(ArcSteps);
      const vm::vec3d spinePt =
        m_activeSpec->anchor + m_activeSpec->spineAxis * (t * m_activeSpec->spanLength);
      arcPts.emplace_back(mdl::evaluateCantileverBendPoint(*m_activeSpec, spinePt));
    }
    renderService.setShowOccludedObjects();
    renderService.setLineWidth(2.5f);
    renderService.setForegroundColor(pref(Preferences::HandleColor));
    renderService.renderLineStrip(arcPts);
    renderService.renderHandle(arcPts.front());
    renderService.renderHandleHighlight(arcPts.back());

    renderService.setForegroundColor(pref(Preferences::InfoOverlayTextColor));
    renderService.setBackgroundColor(pref(Preferences::InfoOverlayBackgroundColor));
    renderService.renderHeadsUp(fmt::format(
      "Bend: {:.1f} deg ({} slices{})",
      vm::to_degrees(m_activeSpec->totalAngle),
      m_slices,
      m_snapToGrid ? ", Grid" : ""));
  }
}

void BendTool::connectObservers()
{
  m_notifierConnection += m_document.documentWasLoadedNotifier.connect(
    this, &BendTool::documentWasLoaded);
  m_notifierConnection += m_document.selectionDidChangeNotifier.connect(
    this, &BendTool::selectionDidChange);
}

void BendTool::documentWasLoaded()
{
  cancelBend();
}

void BendTool::selectionDidChange(const mdl::SelectionChange&)
{
  if (!m_dragging)
  {
    m_activeSpec = std::nullopt;
    clearPreview();
    refreshViews();
  }
}

} // namespace tb::ui
