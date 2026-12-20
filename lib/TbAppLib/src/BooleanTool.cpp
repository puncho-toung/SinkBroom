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

#include "ui/BooleanTool.h"

#include "base/Color.h"
#include "base/PreferenceManager.h"
#include "gl/PrimType.h"
#include "gl/VertexArray.h"
#include "gl/VertexType.h"
#include "mdl/Brush.h"
#include "mdl/BrushFaceHandle.h"
#include "mdl/BrushGeometry.h"
#include "mdl/BrushNode.h"
#include "mdl/EditorContext.h"
#include "mdl/GroupNode.h"
#include "mdl/Hit.h"
#include "mdl/HitAdapter.h"
#include "mdl/HitFilter.h"
#include "mdl/Map.h"
#include "mdl/ModelUtils.h"
#include "mdl/Node.h"
#include "mdl/PickResult.h"
#include "mdl/Selection.h"
#include "mdl/SelectionChange.h"
#include "mdl/WorldNode.h"
#include "prefs/Preferences.h"
#include "render/BrushRenderer.h"
#include "render/EdgeRenderer.h"
#include "render/RenderBatch.h"
#include "render/RenderContext.h"
#include "render/RenderService.h"
#include "ui/MapDocument.h"

#include "vm/vec.h"

#include <fmt/format.h>

#include <algorithm>
#include <string>
#include <string_view>
#include <vector>

namespace tb::ui
{
namespace
{

std::string_view operationLabel(const mdl::BrushBooleanOp op)
{
  switch (op)
  {
  case mdl::BrushBooleanOp::Subtract:
    return "Boolean Subtract";
  case mdl::BrushBooleanOp::Union:
    return "Boolean Union";
  case mdl::BrushBooleanOp::Intersect:
    return "Boolean Intersect";
  }
  return "Boolean";
}

RgbaF overlapTintColor(const mdl::BrushBooleanOp op)
{
  switch (op)
  {
  case mdl::BrushBooleanOp::Subtract:
    return RgbaF{0.95f, 0.30f, 0.15f, 0.42f};
  case mdl::BrushBooleanOp::Union:
    return RgbaF{0.18f, 0.72f, 0.95f, 0.38f};
  case mdl::BrushBooleanOp::Intersect:
    return RgbaF{0.20f, 0.85f, 0.40f, 0.42f};
  }
  return RgbaF{0.95f, 0.30f, 0.15f, 0.42f};
}

RgbaF wireframeColor(const mdl::BrushBooleanOp op)
{
  switch (op)
  {
  case mdl::BrushBooleanOp::Subtract:
    return RgbaF{0.98f, 0.42f, 0.20f, 1.0f};
  case mdl::BrushBooleanOp::Union:
    return RgbaF{0.25f, 0.80f, 1.0f, 1.0f};
  case mdl::BrushBooleanOp::Intersect:
    return RgbaF{0.25f, 0.92f, 0.48f, 1.0f};
  }
  return RgbaF{0.98f, 0.42f, 0.20f, 1.0f};
}

} // namespace

BooleanTool::BooleanTool(MapDocument& document, const mdl::BrushBooleanOp operation)
  : Tool{false}
  , m_document{document}
  , m_operation{operation}
  , m_overlapRenderer{std::make_unique<render::BrushRenderer>()}
{
}

BooleanTool::~BooleanTool()
{
  m_notifierConnection.disconnect();
  resetHoverPreviewState();
}

bool BooleanTool::doActivate()
{
  connectObservers();
  resetHoverPreviewState();
  m_statusMessage.clear();
  parametersDidChangeNotifier();
  refreshViews();
  return true;
}

bool BooleanTool::doDeactivate()
{
  m_notifierConnection.disconnect();
  resetHoverPreviewState();
  m_statusMessage.clear();
  parametersDidChangeNotifier();
  refreshViews();
  return true;
}

ToolInteractionPolicy BooleanTool::interactionPolicy() const
{
  if (!hasSelectedBrushes())
  {
    return ToolInteractionPolicy{
      EmptySpaceClickPolicy::DeselectAll, EmptySpaceDragPolicy::BrushMarquee, true, false};
  }
  return ToolInteractionPolicy{
    EmptySpaceClickPolicy::NoOpKeepArmed, EmptySpaceDragPolicy::ToolHandled, true, false};
}

MapDocument& BooleanTool::document() const
{
  return m_document;
}

mdl::BrushBooleanOp BooleanTool::operation() const
{
  return m_operation;
}

bool BooleanTool::keepSource() const
{
  return m_keepSource;
}

void BooleanTool::setKeepSource(const bool keepSource)
{
  if (m_keepSource != keepSource)
  {
    m_keepSource = keepSource;
    parametersDidChangeNotifier();
    refreshViews();
  }
}

bool BooleanTool::convexHullUnion() const
{
  return m_convexHullUnion;
}

void BooleanTool::setConvexHullUnion(const bool convexHullUnion)
{
  if (m_convexHullUnion != convexHullUnion)
  {
    m_convexHullUnion = convexHullUnion;
    parametersDidChangeNotifier();
    refreshViews();
  }
}

const std::string& BooleanTool::statusMessage() const
{
  return m_statusMessage;
}

void BooleanTool::clearStatusMessage()
{
  if (!m_statusMessage.empty())
  {
    m_statusMessage.clear();
    parametersDidChangeNotifier();
    refreshViews();
  }
}

bool BooleanTool::hasSelectedBrushes() const
{
  return !selectedEligibleBrushes().empty();
}

size_t BooleanTool::selectedBrushCount() const
{
  return selectedEligibleBrushes().size();
}

bool BooleanTool::canApplyToSelection() const
{
  const size_t count = selectedBrushCount();
  switch (m_operation)
  {
  case mdl::BrushBooleanOp::Subtract:
    return count >= 1u;
  case mdl::BrushBooleanOp::Union:
  case mdl::BrushBooleanOp::Intersect:
    return count >= 2u;
  }
  return false;
}

mdl::BrushNode* BooleanTool::hoveredTarget() const
{
  return m_hoveredTarget;
}

size_t BooleanTool::overlapPreviewBrushCount() const
{
  return m_overlapPreviewNodes.size();
}

size_t BooleanTool::previewRebuildCount() const
{
  return m_previewRebuildCount;
}

size_t BooleanTool::overlapEvalCount() const
{
  return m_overlapEvalCount;
}

bool BooleanTool::isEligibleTarget(const mdl::BrushNode* target) const
{
  if (!isTargetBrushValid(target) || target->selected())
  {
    return false;
  }

  const auto sources = selectedEligibleBrushes();
  if (sources.empty())
  {
    return false;
  }

  const auto& worldBounds = m_document.map().worldBounds();
  return std::ranges::any_of(sources, [&](const auto* src) {
    return src != target
           && mdl::brushesVolumetricallyOverlap(
             src->brush(), target->brush(), worldBounds);
  });
}

mdl::BrushNode* BooleanTool::pickOverlappingTarget(
  const mdl::PickResult& pickResult) const
{
  auto* brushNode = pickFrontmostEligibleBrushNoCsg(pickResult);
  if (brushNode == nullptr || !isEligibleTarget(brushNode))
  {
    return nullptr;
  }
  return brushNode;
}

void BooleanTool::updateHoveredTarget(const mdl::PickResult& pickResult)
{
  auto* pickedBrush =
    hasSelectedBrushes() ? pickFrontmostEligibleBrushNoCsg(pickResult) : nullptr;
  if (
    pickedBrush == m_lastPickBrush
    && (m_hoveredTarget == nullptr || isTargetBrushValid(m_hoveredTarget)))
  {
    return;
  }

  const bool hadPreview = m_hoveredTarget != nullptr || !m_overlapPreviewNodes.empty();
  m_hoveredTarget = nullptr;
  if (m_overlapRenderer)
  {
    m_overlapRenderer->clear();
  }
  m_overlapPreviewNodes.clear();
  m_lastPickBrush = pickedBrush;

  if (pickedBrush != nullptr)
  {
    const auto sources = selectedEligibleBrushes();
    const auto& worldBounds = m_document.map().worldBounds();
    for (const auto* src : sources)
    {
      if (src == pickedBrush)
      {
        continue;
      }
      ++m_overlapEvalCount;
      if (
        auto overlap =
          mdl::computeBrushOverlap(src->brush(), pickedBrush->brush(), worldBounds))
      {
        auto previewNode = std::make_unique<mdl::BrushNode>(std::move(*overlap));
        m_overlapRenderer->addBrush(*previewNode);
        m_overlapPreviewNodes.push_back(std::move(previewNode));
      }
    }

    if (!m_overlapPreviewNodes.empty())
    {
      m_hoveredTarget = pickedBrush;
      ++m_previewRebuildCount;
    }
  }

  const bool hasPreview = m_hoveredTarget != nullptr || !m_overlapPreviewNodes.empty();
  if (hadPreview || hasPreview)
  {
    refreshViews();
  }
}

void BooleanTool::clearHoverPreview()
{
  if (resetHoverPreviewState())
  {
    refreshViews();
  }
}

bool BooleanTool::applyToTarget(mdl::BrushNode& target)
{
  const auto sources = selectedEligibleBrushes();
  if (sources.empty())
  {
    m_statusMessage = "Select at least one brush first";
    resetHoverPreviewState();
    parametersDidChangeNotifier();
    refreshViews();
    return false;
  }

  if (!isTargetBrushValid(&target))
  {
    m_statusMessage = "Target brush is not editable";
    resetHoverPreviewState();
    parametersDidChangeNotifier();
    refreshViews();
    return false;
  }

  resetHoverPreviewState();

  const auto options = mdl::BrushBooleanOptions{m_keepSource, m_convexHullUnion};
  const auto res = mdl::executeBrushBoolean(
    m_document.map(), m_operation, sources, {&target}, options);

  m_statusMessage = res.message;
  resetHoverPreviewState();
  parametersDidChangeNotifier();
  refreshViews();
  return res.applied;
}

bool BooleanTool::applyToSelectionOrOverlapping()
{
  const auto sources = selectedEligibleBrushes();
  const auto options = mdl::BrushBooleanOptions{m_keepSource, m_convexHullUnion};
  auto& map = m_document.map();

  mdl::BrushBooleanResult res;
  if (m_operation == mdl::BrushBooleanOp::Subtract)
  {
    if (sources.empty())
    {
      m_statusMessage = "Select at least one cutter brush";
      resetHoverPreviewState();
      parametersDidChangeNotifier();
      refreshViews();
      return false;
    }

    auto targets = mdl::findOverlappingBrushes(map, sources);
    res = mdl::executeBrushBoolean(
      map, mdl::BrushBooleanOp::Subtract, sources, targets, options);
  }
  else
  {
    if (sources.size() < 2u)
    {
      m_statusMessage = "Select at least two brushes";
      resetHoverPreviewState();
      parametersDidChangeNotifier();
      refreshViews();
      return false;
    }

    res = mdl::executeBrushBoolean(map, m_operation, sources, {}, options);
  }

  m_statusMessage = res.message;
  resetHoverPreviewState();
  parametersDidChangeNotifier();
  refreshViews();
  return res.applied;
}

void BooleanTool::render(
  render::RenderContext& renderContext, render::RenderBatch& renderBatch)
{
  if (!active())
  {
    return;
  }

  const bool hoverValid = isTargetBrushValid(m_hoveredTarget);
  if (!hoverValid && (m_hoveredTarget != nullptr || !m_overlapPreviewNodes.empty()))
  {
    resetHoverPreviewState();
  }

  if (hoverValid)
  {
    const auto wireColor = wireframeColor(m_operation);
    const auto tintColor = overlapTintColor(m_operation);

    // Render hovered target wireframe using stack-local DirectEdgeRenderer (never cached)
    using EdgeVertex = gl::VertexTypes::P3::Vertex;
    std::vector<EdgeVertex> edgeVertices;
    const auto& targetBrush = m_hoveredTarget->brush();
    edgeVertices.reserve(targetBrush.edgeCount() * 2u);
    for (const auto* edge : targetBrush.edges())
    {
      edgeVertices.emplace_back(vm::vec3f{edge->firstVertex()->position()});
      edgeVertices.emplace_back(vm::vec3f{edge->secondVertex()->position()});
    }
    if (!edgeVertices.empty())
    {
      auto edgeRenderer = render::DirectEdgeRenderer{
        gl::VertexArray::move(std::move(edgeVertices)), gl::PrimType::Lines};
      edgeRenderer.renderOnTop(renderBatch, wireColor, 2.0f);
    }

    if (!m_overlapPreviewNodes.empty())
    {
      m_overlapRenderer->setFaceColor(tintColor);
      m_overlapRenderer->setEdgeColor(wireColor);
      m_overlapRenderer->setShowEdges(true);
      m_overlapRenderer->setShowOccludedEdges(true);
      m_overlapRenderer->setOccludedEdgeColor(
        RgbaF{wireColor.to<RgbF>(), pref(Preferences::OccludedSelectedEdgeAlpha)});
      m_overlapRenderer->setTint(true);
      m_overlapRenderer->setTintColor(tintColor);
      m_overlapRenderer->setForceTransparent(true);
      m_overlapRenderer->setTransparencyAlpha(tintColor.get<ColorChannel::a>());
      m_overlapRenderer->render(renderContext, renderBatch);
    }
  }

  auto renderService = render::RenderService{renderContext, renderBatch};
  renderService.setForegroundColor(pref(Preferences::InfoOverlayTextColor));
  renderService.setBackgroundColor(pref(Preferences::InfoOverlayBackgroundColor));
  renderService.renderHeadsUp(buildHeadsUpText(hoverValid));
}

std::vector<mdl::BrushNode*> BooleanTool::selectedEligibleBrushes() const
{
  const auto& map = m_document.map();
  const auto& selected = map.selection().brushes;
  auto result = std::vector<mdl::BrushNode*>{};
  result.reserve(selected.size());

  for (auto* brushNode : selected)
  {
    if (isTargetBrushValid(brushNode))
    {
      result.push_back(brushNode);
    }
  }
  return result;
}

mdl::BrushNode* BooleanTool::pickFrontmostEligibleBrushNoCsg(
  const mdl::PickResult& pickResult) const
{
  const auto& editorContext = m_document.map().editorContext();
  using namespace mdl::HitFilters;
  const mdl::HitFilter isSelectable = [&](const mdl::Hit& hit) {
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

  const auto& hit = pickResult.first(type(mdl::nodeHitType()) && isSelectable);
  if (!hit.isMatch())
  {
    return nullptr;
  }

  auto* hitNode = mdl::hitToNode(hit);
  auto* outermost = hitNode ? mdl::findOutermostClosedGroupOrNode(hitNode) : nullptr;
  auto* brushNode = dynamic_cast<mdl::BrushNode*>(outermost);
  if (brushNode == nullptr || brushNode->selected() || !isTargetBrushValid(brushNode))
  {
    return nullptr;
  }

  return brushNode;
}

bool BooleanTool::isTargetBrushValid(const mdl::BrushNode* target) const
{
  if (target == nullptr)
  {
    return false;
  }
  const auto& map = m_document.map();
  if (!target->isDescendantOf(map.worldNode()))
  {
    return false;
  }
  const auto& editorContext = map.editorContext();
  return !target->locked() && editorContext.visible(*target)
         && editorContext.selectable(*target)
         && mdl::findOutermostClosedGroup(target) == nullptr;
}

bool BooleanTool::resetHoverPreviewState()
{
  const bool hadState = m_hoveredTarget != nullptr || !m_overlapPreviewNodes.empty();
  m_hoveredTarget = nullptr;
  m_lastPickBrush = nullptr;
  if (m_overlapRenderer)
  {
    m_overlapRenderer->clear();
  }
  m_overlapPreviewNodes.clear();
  return hadState;
}

std::string BooleanTool::buildHeadsUpText(const bool hoverValid) const
{
  const auto label = operationLabel(m_operation);
  if (hoverValid)
  {
    switch (m_operation)
    {
    case mdl::BrushBooleanOp::Subtract:
      return fmt::format(
        "{}: Click highlighted brush to carve | Enter = Carve all overlapping | Esc = Exit",
        label);
    case mdl::BrushBooleanOp::Union:
      return fmt::format(
        "{}: Click highlighted brush to union | Enter = Union selected | Esc = Exit",
        label);
    case mdl::BrushBooleanOp::Intersect:
      return fmt::format(
        "{}: Click highlighted brush to intersect | Enter = Intersect selected | Esc = Exit",
        label);
    }
  }

  if (!m_statusMessage.empty())
  {
    return fmt::format("{}: {} | Esc = Exit", label, m_statusMessage);
  }

  const size_t count = selectedBrushCount();
  if (count == 0u)
  {
    switch (m_operation)
    {
    case mdl::BrushBooleanOp::Subtract:
      return fmt::format(
        "{}: Select cutter brush(es), then click overlapping brush or press Enter | Esc = Exit",
        label);
    case mdl::BrushBooleanOp::Union:
      return fmt::format(
        "{}: Select 2+ brushes and press Enter, or select 1 and click overlapping brush | Esc = Exit",
        label);
    case mdl::BrushBooleanOp::Intersect:
      return fmt::format(
        "{}: Select 2+ brushes and press Enter, or select 1 and click overlapping brush | Esc = Exit",
        label);
    }
  }

  switch (m_operation)
  {
  case mdl::BrushBooleanOp::Subtract:
    return fmt::format(
      "{}: {} cutter{} selected | Click overlapping brush to carve or Enter for all | Esc = Exit",
      label,
      count,
      count == 1u ? "" : "s");
  case mdl::BrushBooleanOp::Union:
    return fmt::format(
      "{}: {} brush{} selected | Click overlapping brush{} | Esc = Exit",
      label,
      count,
      count == 1u ? "" : "es",
      count >= 2u ? " or press Enter to union" : "");
  case mdl::BrushBooleanOp::Intersect:
    return fmt::format(
      "{}: {} brush{} selected | Click overlapping brush{} | Esc = Exit",
      label,
      count,
      count == 1u ? "" : "es",
      count >= 2u ? " or press Enter to intersect" : "");
  }

  return std::string{label};
}

void BooleanTool::connectObservers()
{
  m_notifierConnection += m_document.documentWasLoadedNotifier.connect(
    this, &BooleanTool::documentWasLoaded);
  m_notifierConnection += m_document.selectionDidChangeNotifier.connect(
    this, &BooleanTool::selectionDidChange);
  m_notifierConnection += m_document.nodesWillBeRemovedNotifier.connect(
    this, &BooleanTool::nodesWillBeRemoved);
  m_notifierConnection += m_document.nodesWereRemovedNotifier.connect(
    this, &BooleanTool::nodesWereRemoved);
  m_notifierConnection +=
    m_document.nodesDidChangeNotifier.connect(this, &BooleanTool::nodesDidChange);
  m_notifierConnection += m_document.nodeVisibilityDidChangeNotifier.connect(
    this, &BooleanTool::nodeStateDidChange);
  m_notifierConnection += m_document.nodeLockingDidChangeNotifier.connect(
    this, &BooleanTool::nodeStateDidChange);
  m_notifierConnection += m_document.editorContextDidChangeNotifier.connect(
    this, &BooleanTool::editorContextDidChange);
}

void BooleanTool::documentWasLoaded()
{
  resetHoverPreviewState();
  m_statusMessage.clear();
  parametersDidChangeNotifier();
  refreshViews();
}

void BooleanTool::selectionDidChange(const mdl::SelectionChange&)
{
  resetHoverPreviewState();
  m_statusMessage.clear();
  parametersDidChangeNotifier();
  refreshViews();
}

void BooleanTool::nodesWillBeRemoved(const std::vector<mdl::Node*>&)
{
  if (resetHoverPreviewState())
  {
    refreshViews();
  }
  parametersDidChangeNotifier();
}

void BooleanTool::nodesWereRemoved(const std::vector<mdl::Node*>&)
{
  if (resetHoverPreviewState())
  {
    refreshViews();
  }
  parametersDidChangeNotifier();
}

void BooleanTool::nodesDidChange(const std::vector<mdl::Node*>&)
{
  if (resetHoverPreviewState())
  {
    refreshViews();
  }
}

void BooleanTool::nodeStateDidChange(const std::vector<mdl::Node*>&)
{
  if (resetHoverPreviewState())
  {
    refreshViews();
  }
  parametersDidChangeNotifier();
}

void BooleanTool::editorContextDidChange()
{
  if (resetHoverPreviewState())
  {
    refreshViews();
  }
  parametersDidChangeNotifier();
}

} // namespace tb::ui
