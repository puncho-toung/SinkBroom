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

#include "ui/MarqueeSelectToolController.h"

#include "base/NotifierConnection.h"
#include "base/PreferenceManager.h"
#include "gl/Camera.h"
#include "mdl/BrushNode.h"
#include "mdl/EditorContext.h"
#include "mdl/EntityNode.h"
#include "mdl/GroupNode.h"
#include "mdl/Hit.h"
#include "mdl/HitAdapter.h"
#include "mdl/HitFilter.h"
#include "mdl/LayerNode.h"
#include "mdl/Map.h"
#include "mdl/Map_Selection.h"
#include "mdl/ModelUtils.h"
#include "mdl/Node.h"
#include "mdl/NodeTree.h"
#include "mdl/PatchNode.h"
#include "mdl/PickResult.h"
#include "mdl/Selection.h"
#include "mdl/Transaction.h"
#include "mdl/WorldNode.h"
#include "prefs/Preferences.h"
#include "render/MapRenderer.h"
#include "render/RenderBatch.h"
#include "render/RenderContext.h"
#include "render/RenderService.h"
#include "ui/GestureTracker.h"
#include "ui/InputState.h"
#include "ui/MapDocument.h"
#include "ui/MarqueeSelectTool.h"

#include "kd/overload.h"

#include "vm/bbox.h"
#include "vm/vec.h"

#include <algorithm>
#include <chrono>
#include <optional>
#include <string>
#include <unordered_set>
#include <vector>

namespace tb::ui
{
namespace
{

constexpr auto FrameEvalBudget = std::chrono::microseconds{3000};
constexpr size_t EvalBatchSize = 1024u;

std::optional<MarqueeOp> marqueeOpFromModifiers(const ModifierKeyState modifiers)
{
  if (modifiers == ModifierKeys::None)
  {
    return MarqueeOp::Replace;
  }
  if (modifiers == ModifierKeys::Shift || modifiers == ModifierKeys::CtrlCmd)
  {
    return MarqueeOp::Add;
  }
  if (modifiers == ModifierKeys::Alt)
  {
    return MarqueeOp::Subtract;
  }
  return std::nullopt;
}

std::string formatCount(const size_t value)
{
  auto str = std::to_string(value);
  if (str.size() <= 3u)
  {
    return str;
  }
  auto out = std::string{};
  out.reserve(str.size() + (str.size() - 1u) / 3u);
  for (size_t i = 0u; i < str.size(); ++i)
  {
    if (i > 0u && ((str.size() - i) % 3u) == 0u)
    {
      out.push_back(',');
    }
    out.push_back(str[i]);
  }
  return out;
}

const char* opLabel(const MarqueeOp op)
{
  switch (op)
  {
  case MarqueeOp::Replace:
    return "Replace";
  case MarqueeOp::Add:
    return "Add";
  case MarqueeOp::Subtract:
    return "Subtract";
  }
  return "Replace";
}

void appendBoxEdges(const vm::bbox3d& bounds, std::vector<vm::vec3f>& out)
{
  const auto mn = vm::vec3f{bounds.min};
  const auto mx = vm::vec3f{bounds.max};
  const auto p0 = vm::vec3f{mn.x(), mn.y(), mn.z()};
  const auto p1 = vm::vec3f{mn.x(), mn.y(), mx.z()};
  const auto p2 = vm::vec3f{mn.x(), mx.y(), mn.z()};
  const auto p3 = vm::vec3f{mn.x(), mx.y(), mx.z()};
  const auto p4 = vm::vec3f{mx.x(), mn.y(), mn.z()};
  const auto p5 = vm::vec3f{mx.x(), mn.y(), mx.z()};
  const auto p6 = vm::vec3f{mx.x(), mx.y(), mn.z()};
  const auto p7 = vm::vec3f{mx.x(), mx.y(), mx.z()};

  out.insert(
    out.end(),
    {
      p0, p1, p0, p2, p0, p4, p1, p3, p1, p5, p2, p3,
      p2, p6, p3, p7, p4, p5, p4, p6, p5, p7, p6, p7,
    });
}

class MarqueeDragTracker : public GestureTracker
{
private:
  MarqueeSelectTool& m_tool;
  MapDocument& m_document;
  const gl::Camera* m_sourceCamera = nullptr;
  vm::vec2f m_startPos;
  vm::vec2f m_currentPos;
  MarqueeOp m_op;
  bool m_lockAdditiveOp = false;

  mutable ScreenMarqueeFrustum m_frustum;
  mutable mdl::NodeTree::ClassifiedCursor m_cursor;
  mutable bool m_dirty = true;
  mutable std::unordered_set<mdl::Node*> m_pendingSet;
  mutable std::vector<mdl::Node*> m_pendingList;
  mutable std::unordered_set<const mdl::GroupNode*> m_visitedGroups;
  mutable vm::bbox3d m_pendingBounds;
  mutable bool m_hasPendingBounds = false;

  mutable std::vector<mdl::Node*> m_liveNodes;
  mutable vm::bbox3d m_liveBounds;
  mutable bool m_hasLiveBounds = false;
  mutable bool m_overThreshold = false;
  mutable std::vector<vm::vec3f> m_cachedHighlightLines;
  mutable bool m_highlightLinesDirty = false;
  mutable std::unordered_set<const mdl::BrushNode*> m_highlightedBrushes;
  mutable std::vector<const mdl::Node*> m_nonBrushHighlightNodes;
  mutable std::optional<MarqueeOp> m_lastHighlightOp;
  NotifierConnection m_notifierConnection;

public:
  MarqueeDragTracker(
    MarqueeSelectTool& tool,
    MapDocument& document,
    const InputState& inputState,
    const MarqueeOp op,
    const bool lockAdditiveOp = false)
    : m_tool{tool}
    , m_document{document}
    , m_sourceCamera{&inputState.camera()}
    , m_startPos{inputState.mouseX(), inputState.mouseY()}
    , m_currentPos{m_startPos}
    , m_op{op}
    , m_lockAdditiveOp{lockAdditiveOp}
  {
    const auto purgeCachedNodes = [this]() {
      clearB9Highlights();
      m_nonBrushHighlightNodes.clear();
      m_cachedHighlightLines.clear();
      m_liveNodes.clear();
      m_pendingSet.clear();
      m_pendingList.clear();
      m_visitedGroups.clear();
      m_hasLiveBounds = false;
      m_hasPendingBounds = false;
      m_overThreshold = false;
      m_highlightLinesDirty = false;
      m_cursor.finished = true;
      m_dirty = true;
    };

    m_notifierConnection += m_document.nodesWereAddedNotifier.connect(
      [this](const auto&) { m_dirty = true; });
    m_notifierConnection += m_document.nodesWillBeRemovedNotifier.connect(
      [purgeCachedNodes](const auto&) { purgeCachedNodes(); });
    m_notifierConnection += m_document.nodesDidChangeNotifier.connect(
      [this](const auto&) { m_dirty = true; });
    m_notifierConnection += m_document.documentWasLoadedNotifier.connect(
      [purgeCachedNodes]() { purgeCachedNodes(); });
    m_tool.refreshViews();
  }

  ~MarqueeDragTracker() override { clearB9Highlights(); }

  void modifierKeyChange(const InputState& inputState) override
  {
    if (m_lockAdditiveOp)
    {
      return;
    }
    if (const auto nextOp = marqueeOpFromModifiers(inputState.modifierKeys());
        nextOp && *nextOp != m_op)
    {
      m_op = *nextOp;
      m_dirty = true;
      m_highlightLinesDirty = true;
      m_tool.refreshViews();
    }
  }

  bool update(const InputState& inputState) override
  {
    const auto nextPos = vm::vec2f{inputState.mouseX(), inputState.mouseY()};
    if (nextPos != m_currentPos)
    {
      m_currentPos = nextPos;
      m_dirty = true;
      m_tool.refreshViews();
    }
    return true;
  }

  void end(const InputState& inputState) override
  {
    const auto endPos = vm::vec2f{inputState.mouseX(), inputState.mouseY()};
    if (endPos != m_currentPos)
    {
      m_currentPos = endPos;
      m_dirty = true;
    }
    if (m_dirty || !m_cursor.finished)
    {
      stepEvaluation(std::chrono::microseconds{0});
    }

    (void)clearB9Highlights();

    auto& map = m_document.map();
    if (m_op == MarqueeOp::Replace)
    {
      if (m_liveNodes.empty())
      {
        if (map.selection().hasAny())
        {
          mdl::deselectAll(map);
        }
      }
      else
      {
        auto transaction = mdl::Transaction{map, "Select Objects"};
        mdl::deselectAll(map);
        mdl::selectNodes(map, m_liveNodes);
        transaction.commit();
      }
    }
    else if (m_op == MarqueeOp::Add)
    {
      auto toAdd = std::vector<mdl::Node*>{};
      toAdd.reserve(m_liveNodes.size());
      for (auto* node : m_liveNodes)
      {
        if (!node->selected())
        {
          toAdd.push_back(node);
        }
      }
      if (!toAdd.empty())
      {
        auto transaction = mdl::Transaction{map, "Add to Selection"};
        if (map.selection().hasAnyFaces())
        {
          mdl::deselectAll(map);
        }
        mdl::selectNodes(map, toAdd);
        transaction.commit();
      }
    }
    else
    {
      auto toRemove = std::vector<mdl::Node*>{};
      toRemove.reserve(m_liveNodes.size());
      for (auto* node : m_liveNodes)
      {
        if (node->selected())
        {
          toRemove.push_back(node);
        }
      }
      if (!toRemove.empty())
      {
        auto transaction = mdl::Transaction{map, "Subtract from Selection"};
        mdl::deselectNodes(map, toRemove);
        transaction.commit();
      }
    }

    m_tool.refreshViews();
  }

  void cancel() override
  {
    m_pendingSet.clear();
    m_pendingList.clear();
    m_visitedGroups.clear();
    m_hasPendingBounds = false;
    m_liveNodes.clear();
    m_hasLiveBounds = false;
    m_overThreshold = false;
    m_cachedHighlightLines.clear();
    m_nonBrushHighlightNodes.clear();
    m_highlightLinesDirty = false;
    (void)clearB9Highlights();
    m_cursor.finished = true;
    m_tool.refreshViews();
  }

  void render(
    const InputState&,
    render::RenderContext& renderContext,
    render::RenderBatch& renderBatch) const override
  {
    const bool isSourceView = &renderContext.camera() == m_sourceCamera;
    if (isSourceView && (m_dirty || !m_cursor.finished))
    {
      stepEvaluation(FrameEvalBudget);
    }

    auto renderService = render::RenderService{renderContext, renderBatch};
    const auto highlightColor = m_op == MarqueeOp::Subtract
                                  ? RgbaF{1.0f, 0.35f, 0.15f, 0.9f}
                                  : RgbaF{1.0f, 0.85f, 0.25f, 0.9f};

    if (m_overThreshold && m_hasLiveBounds)
    {
      renderService.setShowOccludedObjectsTransparent();
      renderService.setForegroundColor(highlightColor);
      renderService.setLineWidth(2.0f);
      renderService.renderBounds(vm::bbox3f{m_liveBounds});
    }
    else if (!m_nonBrushHighlightNodes.empty())
    {
      if (m_highlightLinesDirty)
      {
        m_cachedHighlightLines.clear();
        m_cachedHighlightLines.reserve(m_nonBrushHighlightNodes.size() * 24u);
        for (const auto* node : m_nonBrushHighlightNodes)
        {
          appendBoxEdges(node->physicalBounds(), m_cachedHighlightLines);
        }
        m_highlightLinesDirty = false;
      }

      if (!m_cachedHighlightLines.empty())
      {
        renderService.setShowOccludedObjectsTransparent();
        renderService.setForegroundColor(highlightColor);
        renderService.setLineWidth(1.5f);
        renderService.renderLines(m_cachedHighlightLines);
      }
    }

    if (isSourceView)
    {
      const auto& camera = renderContext.camera();
      const auto& vp = camera.viewport();
      if (vp.width > 0 && vp.height > 0)
      {
        const auto minX = std::min(m_startPos.x(), m_currentPos.x());
        const auto maxX = std::max(m_startPos.x(), m_currentPos.x());
        const auto minY = std::min(m_startPos.y(), m_currentPos.y());
        const auto maxY = std::max(m_startPos.y(), m_currentPos.y());

        constexpr float ScreenOverlayDepth = 0.01f;
        const auto corners = std::vector<vm::vec3f>{
          camera.unproject(minX, minY, ScreenOverlayDepth),
          camera.unproject(maxX, minY, ScreenOverlayDepth),
          camera.unproject(maxX, maxY, ScreenOverlayDepth),
          camera.unproject(minX, maxY, ScreenOverlayDepth),
        };

        const auto enclose = m_tool.mode() == MarqueeMode::Enclose;
        const auto outlineColor = m_op == MarqueeOp::Subtract
                                    ? RgbaF{1.0f, 0.35f, 0.25f, 0.95f}
                                    : enclose ? RgbaF{0.35f, 0.95f, 0.45f, 0.95f}
                                              : RgbaF{0.4f, 0.75f, 1.0f, 0.95f};
        const auto fillColor = m_op == MarqueeOp::Subtract
                                 ? RgbaF{1.0f, 0.35f, 0.25f, 0.14f}
                                 : enclose ? RgbaF{0.35f, 0.95f, 0.45f, 0.14f}
                                           : RgbaF{0.4f, 0.75f, 1.0f, 0.14f};

        renderService.setShowOccludedObjects();
        renderService.setShowBackfaces();
        renderService.setForegroundColor(fillColor);
        renderService.renderFilledPolygon(corners);

        renderService.setForegroundColor(outlineColor);
        renderService.setLineWidth(1.5f);
        renderService.renderPolygonOutline(corners);

        const auto count = m_cursor.finished ? m_liveNodes.size() : m_pendingList.size();
        const auto noun = count == 1u ? "object" : "objects";
        const auto modeLabel = enclose ? "Enclose" : "Touch";
        const auto visibleSuffix =
          m_tool.visibleOnly() && camera.perspectiveProjection() ? ", Visible" : "";
        const auto hudText = formatCount(count) + " " + noun + " (" + opLabel(m_op) + ", "
                             + modeLabel + visibleSuffix
                             + (m_cursor.finished ? ")" : "...)");
        renderService.setForegroundColor(RgbaF{1.0f, 1.0f, 1.0f, 1.0f});
        renderService.renderHeadsUp(hudText);
      }
    }
  }

private:
  bool clearB9Highlights() const
  {
    const bool any = !m_highlightedBrushes.empty();
    if (any)
    {
      m_document.mapRenderer().clearBrushHighlights();
      m_highlightedBrushes.clear();
    }
    m_lastHighlightOp = std::nullopt;
    return any;
  }

  bool syncB9Highlights() const
  {
    if (m_overThreshold)
    {
      m_nonBrushHighlightNodes.clear();
      m_cachedHighlightLines.clear();
      m_highlightLinesDirty = false;
      return clearB9Highlights();
    }

    auto& mapRenderer = m_document.mapRenderer();
    bool changed = false;

    if (m_lastHighlightOp != m_op)
    {
      const auto edgeCol = m_op == MarqueeOp::Subtract
                             ? Color{RgbaF{1.0f, 0.35f, 0.15f, 0.95f}}
                             : Color{RgbaF{1.0f, 0.85f, 0.25f, 0.95f}};
      const auto tintCol = m_op == MarqueeOp::Subtract
                             ? Color{RgbaF{1.0f, 0.35f, 0.15f, 0.45f}}
                             : Color{RgbaF{1.0f, 0.85f, 0.25f, 0.45f}};
      mapRenderer.setBrushHighlightColors(edgeCol, tintCol);
      m_lastHighlightOp = m_op;
      if (!m_highlightedBrushes.empty())
      {
        changed = true;
      }
    }

    std::unordered_set<const mdl::BrushNode*> nextBrushes;
    nextBrushes.reserve(m_liveNodes.size());
    std::vector<const mdl::Node*> nonBrushes;

    const auto collectGroupBrushes = kdl::overload(
      [](const mdl::WorldNode&) {},
      [](const mdl::LayerNode&) {},
      [](auto&& self, const mdl::GroupNode& g) { g.visitChildren(self); },
      [](auto&& self, const mdl::EntityNode& e) { e.visitChildren(self); },
      [&](const mdl::BrushNode& b) { nextBrushes.insert(&b); },
      [](const mdl::PatchNode&) {});

    for (const auto* node : m_liveNodes)
    {
      if (const auto* brushNode = dynamic_cast<const mdl::BrushNode*>(node))
      {
        nextBrushes.insert(brushNode);
      }
      else if (const auto* groupNode = dynamic_cast<const mdl::GroupNode*>(node))
      {
        groupNode->visitChildren(collectGroupBrushes);
      }
      else
      {
        nonBrushes.push_back(node);
      }
    }

    for (const auto* b : m_highlightedBrushes)
    {
      if (!nextBrushes.contains(b))
      {
        mapRenderer.setBrushHighlighted(*b, false);
        changed = true;
      }
    }
    for (const auto* b : nextBrushes)
    {
      if (!m_highlightedBrushes.contains(b))
      {
        mapRenderer.setBrushHighlighted(*b, true);
        changed = true;
      }
    }

    m_highlightedBrushes = std::move(nextBrushes);
    m_nonBrushHighlightNodes = std::move(nonBrushes);
    m_highlightLinesDirty = true;
    return changed;
  }

  void stepEvaluation(const std::chrono::microseconds budget) const
  {
    const auto& map = m_document.map();
    const auto& tree = map.worldNode().nodeTree();
    const auto& editorContext = map.editorContext();
    const auto mode = m_tool.mode();

    if (m_dirty)
    {
      m_frustum = ScreenMarqueeFrustum{*m_sourceCamera, m_startPos, m_currentPos};
      m_pendingSet.clear();
      m_pendingList.clear();
      m_visitedGroups.clear();
      m_hasPendingBounds = false;
      m_dirty = false;

      if (!m_frustum.valid())
      {
        m_cursor.finished = true;
        m_liveNodes.clear();
        m_hasLiveBounds = false;
        m_overThreshold = false;
        m_highlightLinesDirty = true;
        if (syncB9Highlights())
        {
          m_tool.refreshViews();
        }
        return;
      }

      m_cursor = tree.begin_classified();
    }

    const auto startTime = std::chrono::steady_clock::now();
    const bool visibleOnly =
      m_tool.visibleOnly() && m_sourceCamera->perspectiveProjection();
    const auto classifier = [&](const vm::bbox3d& bounds) {
      return m_frustum.classifyBounds(bounds);
    };
    const auto onLeaf = [&](mdl::Node* leaf, const bool fullyInside) {
      if (
        auto* matched = evaluateMarqueeLeafCandidate(
          leaf,
          fullyInside,
          m_frustum,
          mode,
          m_op,
          editorContext,
          m_visitedGroups,
          m_pendingSet))
      {
        if (
          visibleOnly
          && !isNodeVisibleInMarquee(
            *matched, *m_sourceCamera, m_frustum, map.worldNode(), editorContext))
        {
          return;
        }
        m_pendingList.push_back(matched);
        const auto& b = matched->physicalBounds();
        if (!m_hasPendingBounds)
        {
          m_pendingBounds = b;
          m_hasPendingBounds = true;
        }
        else
        {
          m_pendingBounds = vm::merge(m_pendingBounds, b);
        }
      }
    };

    if (budget.count() <= 0)
    {
      tree.step_classified(m_cursor, classifier, onLeaf, 0u);
    }
    else
    {
      const size_t batchSize = visibleOnly ? 64u : EvalBatchSize;
      while (!m_cursor.finished)
      {
        tree.step_classified(m_cursor, classifier, onLeaf, batchSize);
        if (m_cursor.finished)
        {
          break;
        }
        const auto elapsed = std::chrono::steady_clock::now() - startTime;
        if (elapsed >= budget)
        {
          break;
        }
      }
    }

    if (m_cursor.finished)
    {
      m_liveNodes = std::move(m_pendingList);
      m_pendingList.clear();
      m_liveBounds = m_pendingBounds;
      m_hasLiveBounds = m_hasPendingBounds;
      const auto threshold =
        static_cast<size_t>(std::max(1, pref(Preferences::PictureDragThreshold)));
      const auto countBrushes = [&](auto&& self, const mdl::Node* n) -> size_t {
        if (dynamic_cast<const mdl::BrushNode*>(n) != nullptr)
        {
          return 1u;
        }
        size_t total = 0u;
        for (const auto* child : n->children())
        {
          total += self(self, child);
          if (total > threshold)
          {
            return total;
          }
        }
        return total;
      };
      size_t matchedBrushCount = 0u;
      for (const auto* n : m_liveNodes)
      {
        matchedBrushCount += countBrushes(countBrushes, n);
        if (matchedBrushCount > threshold)
        {
          break;
        }
      }
      m_overThreshold = matchedBrushCount > threshold;
      m_highlightLinesDirty = true;
      if (syncB9Highlights())
      {
        m_tool.refreshViews();
      }
    }
    else
    {
      m_tool.refreshViews();
    }
  }
};

} // namespace

MarqueeSelectToolController::MarqueeSelectToolController(
  MarqueeSelectTool& tool,
  MapDocument& document,
  ToolInteractionPolicyQuery policyQuery)
  : m_tool{tool}
  , m_document{document}
  , m_policyQuery{std::move(policyQuery)}
{
}

Tool& MarqueeSelectToolController::tool()
{
  return m_tool;
}

const Tool& MarqueeSelectToolController::tool() const
{
  return m_tool;
}

std::unique_ptr<GestureTracker> MarqueeSelectToolController::acceptMouseDrag(
  const InputState& inputState)
{
  if (!m_tool.active() || !inputState.mouseButtonsPressed(MouseButtons::Left))
  {
    return nullptr;
  }

  const auto policy = m_policyQuery
                        ? m_policyQuery()
                        : ToolInteractionPolicy{
                            EmptySpaceClickPolicy::DeselectAll,
                            EmptySpaceDragPolicy::BrushMarquee,
                            true,
                            false};

  const auto& map = m_document.map();
  const auto& editorContext = map.editorContext();

  const bool ctrlOnly = inputState.modifierKeysPressed(ModifierKeys::CtrlCmd);
  if (ctrlOnly)
  {
    // Ctrl+drag starting on a selectable node belongs to SelectionTool paint-select (or
    // MoveObjectsTool duplicate); Ctrl+drag starting on empty space starts additive
    // brush marquee even inside armed manipulation or creation tools.
    using namespace mdl::HitFilters;
    const auto isSelectableNode = [&](const mdl::Hit& hit) {
      if (const auto* node = mdl::hitToNode(hit))
      {
        return editorContext.selectable(*mdl::findOutermostClosedGroupOrNode(node));
      }
      return false;
    };
    if (inputState.pickResult().first(type(mdl::nodeHitType()) && isSelectableNode).isMatch())
    {
      return nullptr;
    }
    if (!editorContext.canChangeSelection() && !policy.blocksPlainViewportSelection)
    {
      return nullptr;
    }
    const bool lockAdditiveOp =
      !editorContext.canChangeSelection()
      || policy.emptyDrag == EmptySpaceDragPolicy::ToolHandled
      || (policy.emptyClick == EmptySpaceClickPolicy::NoOpKeepArmed
          && map.selection().hasNodes());
    return std::make_unique<MarqueeDragTracker>(
      m_tool, m_document, inputState, MarqueeOp::Add, lockAdditiveOp);
  }

  if (!editorContext.canChangeSelection())
  {
    return nullptr;
  }

  if (policy.emptyDrag == EmptySpaceDragPolicy::ToolHandled)
  {
    return nullptr;
  }

  // When a manipulation/component tool is armed and brush(es) are already selected, plain
  // drag on empty space must NOT marquee-select other brushes (back out with Esc or use
  // Ctrl+drag on empty space).
  if (
    policy.emptyClick == EmptySpaceClickPolicy::NoOpKeepArmed
    && map.selection().hasNodes())
  {
    return nullptr;
  }

  const auto op = marqueeOpFromModifiers(inputState.modifierKeys());
  if (!op)
  {
    return nullptr;
  }

  return std::make_unique<MarqueeDragTracker>(m_tool, m_document, inputState, *op);
}

bool MarqueeSelectToolController::cancel()
{
  return false;
}

} // namespace tb::ui
