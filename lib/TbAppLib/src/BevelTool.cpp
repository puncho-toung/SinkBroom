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

#include "ui/BevelTool.h"

#include "base/Logger.h"
#include "base/PreferenceManager.h"
#include "gl/Camera.h"
#include "mdl/Brush.h"
#include "mdl/BrushGeometry.h"
#include "mdl/BrushNode.h"
#include "mdl/EditorContext.h"
#include "mdl/GeometryDeformOps.h"
#include "mdl/Grid.h"
#include "mdl/Hit.h"
#include "mdl/HitFilter.h"
#include "mdl/Map.h"
#include "mdl/Map_Nodes.h"
#include "mdl/NodeContents.h"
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

#include "kd/result.h"

#include "vm/distance.h"
#include "vm/scalar.h"
#include "vm/vec.h"

#include <fmt/format.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <unordered_map>
#include <unordered_set>

namespace tb::ui
{
namespace
{

vm::segment3d canonicalizeSegment(const vm::segment3d& seg)
{
  const vm::vec3d a = seg.start();
  const vm::vec3d b = seg.end();
  if (a < b)
  {
    return vm::segment3d{a, b};
  }
  return vm::segment3d{b, a};
}

bool segmentsMatch(const vm::segment3d& lhs, const vm::segment3d& rhs)
{
  constexpr double Eps = 0.05;
  return (vm::is_equal(lhs.start(), rhs.start(), Eps)
          && vm::is_equal(lhs.end(), rhs.end(), Eps))
         || (vm::is_equal(lhs.start(), rhs.end(), Eps)
             && vm::is_equal(lhs.end(), rhs.start(), Eps));
}

} // namespace

const mdl::HitType::Type BevelTool::BrushEdgeHitType = mdl::HitType::freeType();
const mdl::HitType::Type BevelTool::PatchEdgeHitType = mdl::HitType::freeType();

BevelTool::BevelTool(MapDocument& document)
  : Tool{false}
  , m_document{document}
  , m_brushRenderer{std::make_unique<render::BrushRenderer>()}
  , m_patchRenderer{std::make_unique<render::PatchRenderer>(document.map().editorContext())}
  , m_peerBrushRenderer{std::make_unique<render::BrushRenderer>()}
  , m_peerPatchRenderer{
      std::make_unique<render::PatchRenderer>(document.map().editorContext())}
{
}

BevelTool::~BevelTool()
{
  clearPreview();
}

bool BevelTool::doActivate()
{
  connectObservers();
  m_dragging = false;
  clearPreview();
  pruneInvalidSelections();
  refreshViews();
  return true;
}

bool BevelTool::doDeactivate()
{
  m_notifierConnection.disconnect();
  m_dragging = false;
  clearPreview();
  m_selectedBrushEdges.clear();
  m_selectedPatchEdges.clear();
  refreshViews();
  return true;
}

const mdl::Grid& BevelTool::grid() const
{
  return m_document.map().grid();
}

double BevelTool::gridStep() const
{
  return mdl::Grid::actualSize(m_document.map().grid().size());
}

bool BevelTool::applies() const
{
  return m_document.map().selection().hasOnlyGeometryNodes();
}

int BevelTool::segments() const
{
  return m_segments;
}

void BevelTool::setSegments(const int segments)
{
  const int clamped = std::clamp(segments, MinSegments, MaxSegments);
  if (m_segments != clamped)
  {
    m_segments = clamped;
    if (m_dragging || hasPreview())
    {
      updatePreview();
    }
    parametersDidChangeNotifier();
    refreshViews();
  }
}

double BevelTool::radius() const
{
  return m_radius;
}

void BevelTool::setRadius(const double radius)
{
  const double clamped = std::clamp(radius, 0.0, 4096.0);
  if (std::abs(m_radius - clamped) > 1e-6)
  {
    m_radius = clamped;
    if (m_dragging || hasPreview())
    {
      updatePreview();
    }
    parametersDidChangeNotifier();
    refreshViews();
  }
}

bool BevelTool::snapToGrid() const
{
  return m_snapToGrid;
}

void BevelTool::setSnapToGrid(const bool snapToGrid)
{
  if (m_snapToGrid != snapToGrid)
  {
    m_snapToGrid = snapToGrid;
    if (m_dragging || hasPreview())
    {
      updatePreview();
    }
    parametersDidChangeNotifier();
    refreshViews();
  }
}

bool BevelTool::dragging() const
{
  return m_dragging;
}

bool BevelTool::hasSelectedEdges() const
{
  return !m_selectedBrushEdges.empty() || !m_selectedPatchEdges.empty();
}

size_t BevelTool::selectedEdgeCount() const
{
  return m_selectedBrushEdges.size() + m_selectedPatchEdges.size();
}

const std::vector<BevelBrushEdge>& BevelTool::selectedBrushEdges() const
{
  return m_selectedBrushEdges;
}

const std::vector<BevelPatchEdge>& BevelTool::selectedPatchEdges() const
{
  return m_selectedPatchEdges;
}

bool BevelTool::isEdgeSelected(
  mdl::BrushNode* brushNode, const vm::segment3d& segment) const
{
  return std::ranges::any_of(m_selectedBrushEdges, [&](const auto& entry) {
    return entry.brushNode == brushNode && segmentsMatch(entry.segment, segment);
  });
}

bool BevelTool::isPatchEdgeSelected(
  mdl::PatchNode* patchNode, const mdl::PatchEdgeSide side) const
{
  return std::ranges::any_of(m_selectedPatchEdges, [&](const auto& entry) {
    return entry.patchNode == patchNode && entry.side == side;
  });
}

void BevelTool::selectEdge(
  mdl::BrushNode* brushNode, const vm::segment3d& segment, const bool toggle)
{
  if (!brushNode)
  {
    return;
  }

  const vm::segment3d canon = canonicalizeSegment(segment);
  if (!toggle)
  {
    m_selectedBrushEdges.clear();
    m_selectedPatchEdges.clear();
    m_selectedBrushEdges.push_back(BevelBrushEdge{brushNode, canon});
  }
  else
  {
    const auto it = std::ranges::find_if(m_selectedBrushEdges, [&](const auto& entry) {
      return entry.brushNode == brushNode && segmentsMatch(entry.segment, canon);
    });
    if (it != m_selectedBrushEdges.end())
    {
      m_selectedBrushEdges.erase(it);
    }
    else
    {
      m_selectedBrushEdges.push_back(BevelBrushEdge{brushNode, canon});
    }
  }

  selectionDidChangeNotifier();
  refreshViews();
}

void BevelTool::selectPatchEdge(
  mdl::PatchNode* patchNode, const mdl::PatchEdgeSide side, const bool toggle)
{
  if (!patchNode)
  {
    return;
  }

  if (!toggle)
  {
    m_selectedBrushEdges.clear();
    m_selectedPatchEdges.clear();
    m_selectedPatchEdges.push_back(BevelPatchEdge{patchNode, side});
  }
  else
  {
    const auto it = std::ranges::find_if(m_selectedPatchEdges, [&](const auto& entry) {
      return entry.patchNode == patchNode && entry.side == side;
    });
    if (it != m_selectedPatchEdges.end())
    {
      m_selectedPatchEdges.erase(it);
    }
    else
    {
      m_selectedPatchEdges.push_back(BevelPatchEdge{patchNode, side});
    }
  }

  selectionDidChangeNotifier();
  refreshViews();
}

void BevelTool::selectEdges(
  const std::vector<BevelBrushEdge>& brushEdges,
  const std::vector<BevelPatchEdge>& patchEdges,
  const bool add)
{
  if (!add)
  {
    m_selectedBrushEdges.clear();
    m_selectedPatchEdges.clear();
  }

  for (const auto& entry : brushEdges)
  {
    if (entry.brushNode && !isEdgeSelected(entry.brushNode, entry.segment))
    {
      m_selectedBrushEdges.push_back(
        BevelBrushEdge{entry.brushNode, canonicalizeSegment(entry.segment)});
    }
  }
  for (const auto& entry : patchEdges)
  {
    if (entry.patchNode && !isPatchEdgeSelected(entry.patchNode, entry.side))
    {
      m_selectedPatchEdges.push_back(entry);
    }
  }

  selectionDidChangeNotifier();
  refreshViews();
}

void BevelTool::clearSelection()
{
  if (!hasSelectedEdges() && !hasPreview())
  {
    return;
  }
  m_selectedBrushEdges.clear();
  m_selectedPatchEdges.clear();
  clearPreview();
  selectionDidChangeNotifier();
  refreshViews();
}

std::optional<mdl::Hit> BevelTool::pickEdge(
  const vm::ray3d& pickRay, const gl::Camera& camera, const double handleRadius) const
{
  const auto& map = m_document.map();
  const auto& selection = map.selection();

  std::optional<mdl::Hit> bestHit;
  double bestRayDist = std::numeric_limits<double>::max();

  for (auto* brushNode : selection.brushes)
  {
    if (!brushNode || brushNode->locked() || !map.editorContext().visible(*brushNode))
    {
      continue;
    }

    for (const auto* edge : brushNode->brush().edges())
    {
      const vm::segment3d seg = edge->segment();
      if (const auto rayDist = camera.pickLineSegmentHandle(pickRay, seg, handleRadius))
      {
        if (*rayDist < bestRayDist)
        {
          bestRayDist = *rayDist;
          const vm::vec3d hitPt = vm::point_at_distance(pickRay, *rayDist);
          bestHit = mdl::Hit{
            BrushEdgeHitType,
            *rayDist,
            hitPt,
            BevelBrushEdge{brushNode, canonicalizeSegment(seg)}};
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
      for (size_t i = 0u; i + 1u < edgeInfo.polyline.size(); ++i)
      {
        const vm::segment3d seg{edgeInfo.polyline[i], edgeInfo.polyline[i + 1u]};
        if (const auto rayDist = camera.pickLineSegmentHandle(pickRay, seg, handleRadius))
        {
          if (*rayDist < bestRayDist)
          {
            bestRayDist = *rayDist;
            const vm::vec3d hitPt = vm::point_at_distance(pickRay, *rayDist);
            bestHit = mdl::Hit{
              PatchEdgeHitType,
              *rayDist,
              hitPt,
              BevelPatchEdge{patchNode, edgeInfo.side}};
          }
        }
      }
    }
  }

  return bestHit;
}

void BevelTool::beginDrag()
{
  m_dragging = true;
  clearPreview();
}

void BevelTool::updateDrag(const int segments, const double radius)
{
  m_segments = std::clamp(segments, MinSegments, MaxSegments);
  m_radius = std::clamp(radius, 0.0, 4096.0);
  updatePreview();
  parametersDidChangeNotifier();
  refreshViews();
}

bool BevelTool::endDrag()
{
  m_dragging = false;
  if (!hasPreview())
  {
    clearPreview();
    refreshViews();
    return false;
  }

  auto& map = m_document.map();
  std::vector<std::pair<mdl::Node*, mdl::NodeContents>> updates;
  updates.reserve(m_previewBrushes.size() + m_previewPatches.size());

  for (auto& [origNode, previewNode] : m_previewBrushes)
  {
    if (origNode && previewNode)
    {
      updates.emplace_back(origNode, mdl::NodeContents{previewNode->brush()});
    }
  }
  for (auto& [origNode, previewNode] : m_previewPatches)
  {
    if (origNode && previewNode)
    {
      updates.emplace_back(origNode, mdl::NodeContents{previewNode->patch()});
    }
  }

  clearPreview();

  if (updates.empty())
  {
    refreshViews();
    return false;
  }

  auto transaction = mdl::Transaction{map, "Bevel Edges"};
  const bool ok = mdl::updateNodeContents(map, "Bevel Edges", std::move(updates));
  if (ok)
  {
    transaction.commit();
    m_selectedBrushEdges.clear();
    m_selectedPatchEdges.clear();
    selectionDidChangeNotifier();
  }
  else
  {
    transaction.cancel();
  }

  refreshViews();
  return ok;
}

void BevelTool::cancelDrag()
{
  m_dragging = false;
  clearPreview();
  refreshViews();
}

bool BevelTool::applyBevel()
{
  if (!hasSelectedEdges() || m_radius <= 0.0)
  {
    return false;
  }
  updatePreview();
  return endDrag();
}

bool BevelTool::cancel()
{
  if (m_dragging)
  {
    cancelDrag();
    return true;
  }
  if (hasPreview())
  {
    clearPreview();
    refreshViews();
    return true;
  }
  if (hasSelectedEdges())
  {
    clearSelection();
    return true;
  }
  return false;
}

bool BevelTool::hasPreview() const
{
  return !m_previewBrushes.empty() || !m_previewPatches.empty();
}

bool BevelTool::hideOriginalSelectionForPreview() const
{
  if (!hasPreview())
  {
    return false;
  }
  const auto& selection = m_document.map().selection();
  return (selection.brushes.size() + selection.patches.size()) <= 256u;
}

void BevelTool::clearPreview()
{
  m_brushRenderer->clear();
  m_patchRenderer->clear();
  m_peerBrushRenderer->clear();
  m_peerPatchRenderer->clear();
  m_hasPeerBrushes = false;
  m_hasPeerPatches = false;
  m_previewBrushes.clear();
  m_previewPatches.clear();
}

void BevelTool::updatePreview()
{
  clearPreview();

  if (!hasSelectedEdges() || m_radius <= 1e-4)
  {
    return;
  }

  const auto& map = m_document.map();
  const auto mapFormat = map.worldNode().mapFormat();
  const auto& worldBounds = map.worldBounds();
  const double step = gridStep();
  const bool uvLock = pref(Preferences::UvLock);

  // Group brush edges per brush node
  std::unordered_map<mdl::BrushNode*, std::vector<vm::segment3d>> brushEdgeMap;
  for (const auto& entry : m_selectedBrushEdges)
  {
    if (entry.brushNode)
    {
      brushEdgeMap[entry.brushNode].push_back(entry.segment);
    }
  }

  for (const auto& [brushNode, edges] : brushEdgeMap)
  {
    mdl::bevelBrushEdges(
      brushNode->brush(),
      edges,
      m_segments,
      m_radius,
      m_snapToGrid,
      step,
      mapFormat,
      worldBounds,
      uvLock)
      | kdl::transform([&](mdl::Brush beveledBrush) {
          auto previewNode = std::make_unique<mdl::BrushNode>(std::move(beveledBrush));
          m_brushRenderer->addBrush(*previewNode);
          m_previewBrushes.emplace_back(brushNode, std::move(previewNode));
        })
      | kdl::transform_error([](const Error&) {});
  }

  // Group patch edges per patch node and apply sequentially
  std::unordered_map<mdl::PatchNode*, std::vector<mdl::PatchEdgeSide>> patchEdgeMap;
  for (const auto& entry : m_selectedPatchEdges)
  {
    if (entry.patchNode)
    {
      patchEdgeMap[entry.patchNode].push_back(entry.side);
    }
  }

  for (const auto& [patchNode, sides] : patchEdgeMap)
  {
    mdl::BezierPatch currentPatch = patchNode->patch();
    bool modified = false;
    for (const auto side : sides)
    {
      const auto res = mdl::bevelPatchEdge(
        currentPatch, side, m_segments, m_radius, m_snapToGrid, step, worldBounds);
      if (res.is_success())
      {
        currentPatch = res.value();
        modified = true;
      }
    }
    if (modified)
    {
      auto previewNode = std::make_unique<mdl::PatchNode>(std::move(currentPatch));
      m_patchRenderer->addPatch(*previewNode);
      m_previewPatches.emplace_back(patchNode, std::move(previewNode));
    }
  }

  m_peerBrushRenderer->clear();
  m_peerPatchRenderer->clear();
  m_hasPeerBrushes = false;
  m_hasPeerPatches = false;

  if (!m_previewBrushes.empty() || !m_previewPatches.empty())
  {
    std::unordered_set<const mdl::BrushNode*> beveledBrushes;
    for (const auto& [orig, prev] : m_previewBrushes)
    {
      beveledBrushes.insert(orig);
    }
    std::unordered_set<const mdl::PatchNode*> beveledPatches;
    for (const auto& [orig, prev] : m_previewPatches)
    {
      beveledPatches.insert(orig);
    }

    const auto& selection = m_document.map().selection();
    for (const auto* b : selection.brushes)
    {
      if (b && !beveledBrushes.contains(b))
      {
        m_peerBrushRenderer->addBrush(*b);
        m_hasPeerBrushes = true;
      }
    }
    for (const auto* p : selection.patches)
    {
      if (p && !beveledPatches.contains(p))
      {
        m_peerPatchRenderer->addPatch(*p);
        m_hasPeerPatches = true;
      }
    }
  }
}

void BevelTool::render(
  render::RenderContext& renderContext,
  render::RenderBatch& renderBatch,
  const mdl::PickResult& pickResult) const
{
  if (hasPreview())
  {
    // If hiding selection for clean preview, also render any unmodified selected peers
    if (hideOriginalSelectionForPreview())
    {
      if (m_hasPeerBrushes)
      {
        m_peerBrushRenderer->setFaceColor(pref(Preferences::FaceColor));
        m_peerBrushRenderer->setEdgeColor(pref(Preferences::SelectedEdgeColor));
        m_peerBrushRenderer->setShowEdges(true);
        m_peerBrushRenderer->setTint(true);
        m_peerBrushRenderer->setTintColor(pref(Preferences::SelectedFaceColor));
        m_peerBrushRenderer->render(renderContext, renderBatch);
      }

      if (m_hasPeerPatches)
      {
        m_peerPatchRenderer->setDefaultColor(pref(Preferences::FaceColor));
        m_peerPatchRenderer->setEdgeColor(pref(Preferences::SelectedEdgeColor));
        m_peerPatchRenderer->setShowEdges(true);
        m_peerPatchRenderer->setTint(true);
        m_peerPatchRenderer->setTintColor(pref(Preferences::SelectedFaceColor));
        m_peerPatchRenderer->renderOpaque(renderContext, renderBatch);
        m_peerPatchRenderer->renderTransparent(renderContext, renderBatch);
      }
    }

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

  if (!hasPreview())
  {
    // Draw unselected candidate edges lightly and selected edges bright yellow/red
    renderService.setShowOccludedObjectsTransparent();
    renderService.setLineWidth(3.0f);
    renderService.setForegroundColor(pref(Preferences::HandleColor));
    for (const auto& entry : m_selectedBrushEdges)
    {
      renderService.renderLine(
        vm::vec3f{entry.segment.start()}, vm::vec3f{entry.segment.end()});
    }

    for (const auto& entry : m_selectedPatchEdges)
    {
      if (!entry.patchNode)
      {
        continue;
      }
      for (const auto& edgeInfo : mdl::openPatchOuterEdges(*entry.patchNode))
      {
        if (edgeInfo.side == entry.side && edgeInfo.polyline.size() >= 2u)
        {
          std::vector<vm::vec3f> strip;
          strip.reserve(edgeInfo.polyline.size());
          for (const auto& pt : edgeInfo.polyline)
          {
            strip.emplace_back(pt);
          }
          renderService.renderLineStrip(strip);
        }
      }
    }

    // Highlight hovered edge under cursor
    using namespace mdl::HitFilters;
    if (const auto& hit = pickResult.first(type(BrushEdgeHitType | PatchEdgeHitType));
        hit.isMatch())
    {
      renderService.setLineWidth(4.0f);
      renderService.setForegroundColor(pref(Preferences::SelectedHandleColor));
      if (hit.hasType(BrushEdgeHitType))
      {
        const auto& edgeData = hit.target<BevelBrushEdge>();
        renderService.renderLine(
          vm::vec3f{edgeData.segment.start()}, vm::vec3f{edgeData.segment.end()});
      }
      else if (hit.hasType(PatchEdgeHitType))
      {
        const auto& patchData = hit.target<BevelPatchEdge>();
        if (patchData.patchNode)
        {
          for (const auto& edgeInfo : mdl::openPatchOuterEdges(*patchData.patchNode))
          {
            if (edgeInfo.side == patchData.side && edgeInfo.polyline.size() >= 2u)
            {
              std::vector<vm::vec3f> strip;
              strip.reserve(edgeInfo.polyline.size());
              for (const auto& pt : edgeInfo.polyline)
              {
                strip.emplace_back(pt);
              }
              renderService.renderLineStrip(strip);
            }
          }
        }
      }
    }
  }

  if (m_dragging || hasPreview())
  {
    renderService.setForegroundColor(pref(Preferences::InfoOverlayTextColor));
    renderService.setBackgroundColor(pref(Preferences::InfoOverlayBackgroundColor));
    renderService.renderHeadsUp(fmt::format(
      "Bevel: {} segments | Radius: {:.1f} u{}",
      m_segments,
      m_radius,
      m_snapToGrid ? " [Grid]" : ""));
  }
}

void BevelTool::connectObservers()
{
  m_notifierConnection += m_document.documentWasLoadedNotifier.connect(
    this, &BevelTool::documentWasLoaded);
  m_notifierConnection += m_document.selectionDidChangeNotifier.connect(
    this, &BevelTool::selectionDidChange);
  m_notifierConnection += m_document.nodesWillBeRemovedNotifier.connect(
    this, &BevelTool::nodesWillBeRemoved);
}

void BevelTool::documentWasLoaded()
{
  m_dragging = false;
  clearSelection();
}

void BevelTool::selectionDidChange(const mdl::SelectionChange&)
{
  if (!m_dragging)
  {
    clearPreview();
    pruneInvalidSelections();
    refreshViews();
  }
}

void BevelTool::nodesWillBeRemoved(const std::vector<mdl::Node*>& nodes)
{
  std::unordered_set<const mdl::Node*> removed{nodes.begin(), nodes.end()};
  std::erase_if(m_selectedBrushEdges, [&](const auto& entry) {
    return removed.contains(entry.brushNode);
  });
  std::erase_if(m_selectedPatchEdges, [&](const auto& entry) {
    return removed.contains(entry.patchNode);
  });
  if (m_dragging)
  {
    cancelDrag();
  }
  else
  {
    clearPreview();
  }
}

void BevelTool::pruneInvalidSelections()
{
  const auto& selection = m_document.map().selection();
  std::unordered_set<const mdl::BrushNode*> selBrushes{
    selection.brushes.begin(), selection.brushes.end()};
  std::unordered_set<const mdl::PatchNode*> selPatches{
    selection.patches.begin(), selection.patches.end()};

  const bool hadAny = hasSelectedEdges();
  std::erase_if(m_selectedBrushEdges, [&](const auto& entry) {
    return !entry.brushNode || !selBrushes.contains(entry.brushNode)
           || !entry.brushNode->brush().hasEdge(entry.segment, 0.05);
  });
  std::erase_if(m_selectedPatchEdges, [&](const auto& entry) {
    return !entry.patchNode || !selPatches.contains(entry.patchNode);
  });

  if (hadAny)
  {
    selectionDidChangeNotifier();
  }
}

} // namespace tb::ui
