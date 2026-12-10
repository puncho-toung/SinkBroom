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

#include "ui/SculptPaintTool.h"

#include "mdl/BrushFace.h"
#include "mdl/BrushFaceHandle.h"
#include "mdl/BrushNode.h"
#include "mdl/EditorContext.h"
#include "mdl/EntityNode.h"
#include "mdl/Grid.h"
#include "mdl/GroupNode.h"
#include "mdl/Hit.h"
#include "mdl/HitAdapter.h"
#include "mdl/HitFilter.h"
#include "mdl/LayerNode.h"
#include "mdl/Map.h"
#include "mdl/Map_Geometry.h"
#include "mdl/Map_Nodes.h"
#include "mdl/Map_Picking.h"
#include "mdl/ModelUtils.h"
#include "mdl/Node.h"
#include "mdl/NodeContents.h"
#include "mdl/PatchGeometryOps.h"
#include "mdl/PatchNode.h"
#include "mdl/PickResult.h"
#include "mdl/Selection.h"
#include "mdl/Transaction.h"
#include "mdl/WorldNode.h"
#include "ui/MapDocument.h"

#include "kd/overload.h"

#include <algorithm>
#include <cmath>

namespace tb::ui
{

SculptPaintTool::SculptPaintTool(MapDocument& document)
  : Tool{false}
  , m_document{document}
  , m_session{std::make_unique<mdl::BrushSculptSession>()}
{
  connectObservers();
}

SculptPaintTool::~SculptPaintTool() = default;

const mdl::SculptParams& SculptPaintTool::params() const
{
  return m_params;
}

mdl::SculptOperation SculptPaintTool::operation() const
{
  return m_params.op;
}

mdl::SculptShape SculptPaintTool::shape() const
{
  return m_params.shape;
}

double SculptPaintTool::size() const
{
  return m_params.size;
}

double SculptPaintTool::intensity() const
{
  return m_params.intensity;
}

bool SculptPaintTool::snapToGrid() const
{
  return m_params.snapToGrid;
}

bool SculptPaintTool::alsoPaint() const
{
  return m_params.alsoPaint;
}

double SculptPaintTool::gridStep() const
{
  return mdl::Grid::actualSize(m_document.map().grid().size());
}

void SculptPaintTool::setOperation(const mdl::SculptOperation op)
{
  if (m_params.op != op)
  {
    m_params.op = op;
    parametersDidChangeNotifier();
    refreshViews();
  }
}

void SculptPaintTool::setShape(const mdl::SculptShape shape)
{
  if (m_params.shape != shape)
  {
    m_params.shape = shape;
    parametersDidChangeNotifier();
    refreshViews();
  }
}

void SculptPaintTool::setSize(const double size)
{
  const double clamped = std::clamp(size, MinSize, MaxSize);
  if (std::abs(m_params.size - clamped) > 1e-6)
  {
    m_params.size = clamped;
    parametersDidChangeNotifier();
    refreshViews();
  }
}

void SculptPaintTool::setIntensity(const double intensity)
{
  const double clamped = std::clamp(intensity, MinIntensity, MaxIntensity);
  if (std::abs(m_params.intensity - clamped) > 1e-6)
  {
    m_params.intensity = clamped;
    parametersDidChangeNotifier();
    refreshViews();
  }
}

void SculptPaintTool::setSnapToGrid(const bool snapToGrid)
{
  if (m_params.snapToGrid != snapToGrid)
  {
    m_params.snapToGrid = snapToGrid;
    if (snapToGrid && m_hoverFrame)
    {
      m_hoverFrame = mdl::snapSculptFrameToGrid(*m_hoverFrame, gridStep());
      hoverDidChangeNotifier();
    }
    parametersDidChangeNotifier();
    refreshViews();
  }
}

void SculptPaintTool::setAlsoPaint(const bool alsoPaint)
{
  if (m_params.alsoPaint != alsoPaint)
  {
    m_params.alsoPaint = alsoPaint;
    parametersDidChangeNotifier();
    refreshViews();
  }
}

void SculptPaintTool::decreaseSize()
{
  setSize(std::round(m_params.size / 1.25));
}

void SculptPaintTool::increaseSize()
{
  setSize(std::round(m_params.size * 1.25));
}

void SculptPaintTool::cycleShape()
{
  const int next = (static_cast<int>(m_params.shape) + 1) % 6;
  setShape(static_cast<mdl::SculptShape>(next));
}

const std::optional<mdl::SculptFrame>& SculptPaintTool::hoverFrame() const
{
  return m_hoverFrame;
}

void SculptPaintTool::setHoverFrame(std::optional<mdl::SculptFrame> frame)
{
  m_hoverFrame = std::move(frame);
  hoverDidChangeNotifier();
  refreshViews();
}

std::optional<mdl::SculptFrame> SculptPaintTool::pickSelectedBrushSurface(
  const vm::ray3d& pickRay) const
{
  auto& map = m_document.map();
  const auto& editorContext = map.editorContext();

  mdl::PickResult pickResult;
  mdl::pick(map, pickRay, pickResult);

  std::optional<mdl::SculptFrame> bestFrame;
  double bestDist = std::numeric_limits<double>::max();

  const auto brushFilter = mdl::HitFilter{[&](const mdl::Hit& hit) {
    if (hit.type() != mdl::BrushNode::BrushHitType)
    {
      return false;
    }
    if (const auto handle = mdl::hitToFaceHandle(hit))
    {
      const auto* node = handle->node();
      return node != nullptr && node->selected() && editorContext.visible(*node)
             && !node->locked();
    }
    return false;
  }};

  const auto& brushHit = pickResult.first(brushFilter);
  if (brushHit.isMatch())
  {
    if (const auto handle = mdl::hitToFaceHandle(brushHit))
    {
      bestDist = brushHit.distance();
      bestFrame = mdl::makeSculptFrame(brushHit.hitPoint(), handle->face().normal());
    }
  }

  // Also test selected patches with closest-hit evaluation so curved/folded patches pick cleanly.
  for (auto* patchNode : map.selection().patches)
  {
    if (!patchNode || !editorContext.visible(*patchNode) || patchNode->locked())
    {
      continue;
    }
    if (const auto hit = mdl::pickPatchSurfaceClosest(*patchNode, pickRay))
    {
      if (hit->distance < bestDist)
      {
        bestDist = hit->distance;
        bestFrame = mdl::makeSculptFrame(hit->hitPoint, hit->normal);
      }
    }
  }

  if (bestFrame && m_params.snapToGrid)
  {
    bestFrame = mdl::snapSculptFrameToGrid(*bestFrame, gridStep());
  }
  return bestFrame;
}

bool SculptPaintTool::snapSelectionToGrid()
{
  auto& map = m_document.map();
  const auto& selection = map.selection();
  if (selection.allBrushes().empty() && selection.patches.empty())
  {
    return false;
  }

  const double step = gridStep();
  auto tx = mdl::Transaction{map, "Snap Sculpt Geometry to Grid"};
  bool anyOk = false;

  if (!selection.allBrushes().empty())
  {
    anyOk = mdl::snapVertices(map, step) || anyOk;
  }

  if (!selection.patches.empty())
  {
    std::vector<std::pair<mdl::Node*, mdl::NodeContents>> updates;
    std::vector<mdl::Node*> updatedNodes;
    updates.reserve(selection.patches.size());
    updatedNodes.reserve(selection.patches.size());
    for (auto* patchNode : selection.patches)
    {
      if (patchNode && !patchNode->locked())
      {
        updates.emplace_back(
          patchNode,
          mdl::NodeContents{mdl::snapPatchControlPointsToGrid(patchNode->patch(), step)});
        updatedNodes.push_back(patchNode);
      }
    }
    if (!updates.empty())
    {
      auto linkedGroups = mdl::collectContainingGroups(updatedNodes);
      anyOk = mdl::updateNodeContents(
                map, "Snap Patch Vertices", std::move(updates), std::move(linkedGroups))
              || anyOk;
    }
  }

  if (anyOk)
  {
    tx.commit();
  }
  else
  {
    tx.cancel();
  }
  refreshViews();
  return anyOk;
}

bool SculptPaintTool::dragging() const
{
  return m_session && m_session->active();
}

bool SculptPaintTool::beginStroke(const mdl::SculptFrame& startFrame)
{
  if (!active())
  {
    return false;
  }
  auto& map = m_document.map();
  m_params.paintMaterial = map.currentMaterialName();
  m_rollbackPrePaintMaterials = m_prePaintMaterials;
  m_rollbackPrePaintPatchMaterials = m_prePaintPatchMaterials;
  m_session->beginStroke(map, startFrame, m_params, m_nextStrokeId++);
  return true;
}

void SculptPaintTool::applyStrokeStep(const vm::vec3d& cursorPos)
{
  if (!dragging())
  {
    return;
  }
  auto& map = m_document.map();
  m_params.paintMaterial = map.currentMaterialName();
  m_session->applyStep(
    map, cursorPos, m_params, m_prePaintMaterials, &m_prePaintPatchMaterials);
  refreshViews();
}

bool SculptPaintTool::endStroke()
{
  if (!dragging())
  {
    return false;
  }
  auto& map = m_document.map();
  m_params.paintMaterial = map.currentMaterialName();
  const bool ok =
    m_session->endStroke(map, m_params, m_prePaintMaterials, &m_prePaintPatchMaterials);
  m_rollbackPrePaintMaterials.reset();
  m_rollbackPrePaintPatchMaterials.reset();
  refreshViews();
  return ok;
}

void SculptPaintTool::cancelStroke()
{
  if (!dragging())
  {
    return;
  }
  m_session->cancelStroke(m_document.map());
  if (m_rollbackPrePaintMaterials)
  {
    m_prePaintMaterials = std::move(*m_rollbackPrePaintMaterials);
    m_rollbackPrePaintMaterials.reset();
  }
  if (m_rollbackPrePaintPatchMaterials)
  {
    m_prePaintPatchMaterials = std::move(*m_rollbackPrePaintPatchMaterials);
    m_rollbackPrePaintPatchMaterials.reset();
  }
  refreshViews();
}

std::vector<vm::vec3f> SculptPaintTool::previewEdgeLines() const
{
  return m_session ? m_session->previewEdgeLines() : std::vector<vm::vec3f>{};
}

const mdl::BrushSculptSession::PrePaintMaterialMap& SculptPaintTool::prePaintMaterials()
  const
{
  return m_prePaintMaterials;
}

void SculptPaintTool::connectObservers()
{
  m_notifierConnection += m_document.documentWasLoadedNotifier.connect(
    this, &SculptPaintTool::documentWasLoaded);
  m_notifierConnection += m_document.nodesWillBeRemovedNotifier.connect(
    this, &SculptPaintTool::nodesWillBeRemoved);
}

void SculptPaintTool::documentWasLoaded()
{
  cancelStroke();
  m_hoverFrame.reset();
  m_prePaintMaterials.clear();
  m_prePaintPatchMaterials.clear();
  m_rollbackPrePaintMaterials.reset();
  m_rollbackPrePaintPatchMaterials.reset();
}

void SculptPaintTool::nodesWillBeRemoved(const std::vector<mdl::Node*>& nodes)
{
  if (m_prePaintMaterials.empty() && m_prePaintPatchMaterials.empty())
  {
    return;
  }
  mdl::Node::visitAll(
    nodes,
    kdl::overload(
      [](auto&& thisLambda, mdl::WorldNode& world) { world.visitChildren(thisLambda); },
      [](auto&& thisLambda, mdl::LayerNode& layer) { layer.visitChildren(thisLambda); },
      [](auto&& thisLambda, mdl::GroupNode& group) { group.visitChildren(thisLambda); },
      [](auto&& thisLambda, mdl::EntityNode& entity) { entity.visitChildren(thisLambda); },
      [&](mdl::BrushNode& brushNode) { m_prePaintMaterials.erase(&brushNode); },
      [&](mdl::PatchNode& patchNode) { m_prePaintPatchMaterials.erase(&patchNode); }));
}

bool SculptPaintTool::doActivate()
{
  m_hoverFrame.reset();
  return true;
}

bool SculptPaintTool::doDeactivate()
{
  cancelStroke();
  m_hoverFrame.reset();
  return true;
}

} // namespace tb::ui
