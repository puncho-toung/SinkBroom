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

#include "mdl/SwapNodeContentsCommand.h"

#include "base/Logger.h"
#include "base/Notifier.h"
#include "mdl/Brush.h"
#include "mdl/BrushNode.h"
#include "mdl/CompactBrushState.h"
#include "mdl/GameInfo.h"
#include "mdl/Map.h"
#include "mdl/Map_Assets.h"
#include "mdl/Map_World.h"
#include "mdl/Node.h"
#include "mdl/NodeQueries.h"

#include "kd/contracts.h"
#include "kd/ranges/to.h"
#include "kd/result_fold.h"
#include "kd/task_manager.h"

#include <algorithm>
#include <functional>
#include <ranges>
#include <string_view>

namespace tb::mdl
{
namespace
{

auto notifySpecialWorldProperties(
  const std::vector<std::pair<Node*, NodeContents>>& nodesToSwap)
{
  for (const auto& [node, contents] : nodesToSwap)
  {
    if (const auto* worldNode = dynamic_cast<const WorldNode*>(node))
    {
      const auto& oldEntity = worldNode->entity();
      const auto& newEntity = std::get<Entity>(contents.get());

      const auto* oldWads = oldEntity.property(EntityPropertyKeys::Wad);
      const auto* newWads = newEntity.property(EntityPropertyKeys::Wad);

      const bool notifyWadsChange =
        (oldWads == nullptr) != (newWads == nullptr)
        || (oldWads != nullptr && newWads != nullptr && *oldWads != *newWads);

      const auto oldEntityDefinitionSpec = entityDefinitionFile(oldEntity);
      const auto newEntityDefinitionSpec = entityDefinitionFile(newEntity);
      const bool notifyEntityDefinitionsChange =
        oldEntityDefinitionSpec != newEntityDefinitionSpec;

      const auto oldMods = enabledMods(oldEntity);
      const auto newMods = enabledMods(newEntity);
      const bool notifyModsChange = oldMods != newMods;

      return std::tuple{
        notifyWadsChange, notifyEntityDefinitionsChange, notifyModsChange};
    }
  }

  return std::tuple{false, false, false};
}

bool brushMaterialNamesMatch(const Brush& lhs, const Brush& rhs)
{
  if (lhs.faceCount() != rhs.faceCount())
  {
    return false;
  }
  const auto n = lhs.faceCount();
  bool exactOrder = true;
  for (size_t i = 0u; i < n; ++i)
  {
    if (lhs.face(i).materialName() != rhs.face(i).materialName())
    {
      exactOrder = false;
      break;
    }
  }
  if (exactOrder)
  {
    return true;
  }

  auto lhsNames = std::vector<std::string_view>{};
  auto rhsNames = std::vector<std::string_view>{};
  lhsNames.reserve(n);
  rhsNames.reserve(n);
  for (size_t i = 0u; i < n; ++i)
  {
    lhsNames.push_back(lhs.face(i).materialName());
    rhsNames.push_back(rhs.face(i).materialName());
  }
  std::ranges::sort(lhsNames);
  std::ranges::sort(rhsNames);
  return lhsNames == rhsNames;
}

bool doSwapNodeContents(
  std::vector<std::pair<Node*, NodeContents>>& nodesToSwap,
  std::vector<std::pair<BrushNode*, CompactBrushState>>& compactNodesToSwap,
  std::vector<CompactTransformSwap>& compactTransformNodes,
  Map& map)
{
  std::vector<std::pair<Brush, CompactBrushState>> rebuiltTransformBrushes;
  if (!compactTransformNodes.empty())
  {
    const bool initialDo = compactTransformNodes.front().initialNewBrush.has_value();
    if (!initialDo)
    {
      // Undo / Redo: rebuild all BrushGeometry in parallel before mutating scene nodes
      // or swapping saved CompactBrushStates.
      auto tasks = std::vector<std::function<Result<std::pair<Brush, CompactBrushState>>()>>{};
      tasks.reserve(compactTransformNodes.size());
      const auto& worldBounds = map.worldBounds();
      for (const auto& entry : compactTransformNodes)
      {
        contract_pre(!entry.initialNewBrush.has_value());
        const auto* entryPtr = &entry;
        tasks.emplace_back([entryPtr, worldBounds]() {
          return entryPtr->brushNode->brush().buildCompactTransformSwapBrush(
            worldBounds, entryPtr->state);
        });
      }

      auto built = map.taskManager().run_tasks_and_wait(std::move(tasks)) | kdl::fold;
      if (built.is_error())
      {
        std::visit(
          [&](const auto& err) {
            map.logger().error() << "Compact transform swap failed: " << err.msg;
          },
          built.error());
        return false;
      }
      rebuiltTransformBrushes = std::move(built.value());
      contract_assert(rebuiltTransformBrushes.size() == compactTransformNodes.size());
    }
  }

  auto nodes = nodesToSwap | std::views::keys | kdl::ranges::to<std::vector<Node*>>();
  nodes.reserve(nodes.size() + compactNodesToSwap.size() + compactTransformNodes.size());
  for (auto& [brushNode, state] : compactNodesToSwap)
  {
    nodes.push_back(brushNode);
  }
  for (auto& entry : compactTransformNodes)
  {
    nodes.push_back(entry.brushNode);
  }

  bool preserveNodeIndex = true;
  for (const auto& [node, contents] : nodesToSwap)
  {
    const auto* brushNode = dynamic_cast<const BrushNode*>(node);
    const auto* newBrush = std::get_if<Brush>(&contents.get());
    if (
      !brushNode || !newBrush
      || !brushMaterialNamesMatch(brushNode->brush(), *newBrush))
    {
      preserveNodeIndex = false;
      break;
    }
  }
  // If any compactTransformNodes lost/reordered faces, make sure its rebuilt brush matches too:
  if (preserveNodeIndex && !rebuiltTransformBrushes.empty())
  {
    for (size_t i = 0u; i < compactTransformNodes.size(); ++i)
    {
      if (!brushMaterialNamesMatch(
            compactTransformNodes[i].brushNode->brush(),
            rebuiltTransformBrushes[i].first))
      {
        preserveNodeIndex = false;
        break;
      }
    }
  }

  Map::ScopedPreserveNodeIndex preserveNodeIndexScope{map, preserveNodeIndex};

  auto notifyNodes =
    NotifyBeforeAndAfter{map.nodesWillChangeNotifier, map.nodesDidChangeNotifier, nodes};

  const auto [notifyWadsChange, notifyEntityDefinitionsChange, notifyModsChange] =
    notifySpecialWorldProperties(nodesToSwap);
  auto notifyWads = NotifyBeforeAndAfter{
    notifyWadsChange,
    map.materialCollectionsWillChangeNotifier,
    map.materialCollectionsDidChangeNotifier};
  auto notifyEntityDefinitions = NotifyBeforeAndAfter{
    notifyEntityDefinitionsChange,
    map.entityDefinitionsWillChangeNotifier,
    map.entityDefinitionsDidChangeNotifier};
  auto notifyMods = NotifyBeforeAndAfter{
    notifyModsChange, map.modsWillChangeNotifier, map.modsDidChangeNotifier};

  for (auto& pair : nodesToSwap)
  {
    auto* node = pair.first;
    auto& contents = pair.second.get();

    pair.second = node->accept(kdl::overload(
      [&](WorldNode& worldNode) {
        return NodeContents{worldNode.setEntity(std::get<Entity>(std::move(contents)))};
      },
      [&](LayerNode& layerNode) {
        return NodeContents(layerNode.setLayer(std::get<Layer>(std::move(contents))));
      },
      [&](GroupNode& groupNode) {
        return NodeContents{groupNode.setGroup(std::get<Group>(std::move(contents)))};
      },
      [&](EntityNode& entityNode) {
        return NodeContents{entityNode.setEntity(std::get<Entity>(std::move(contents)))};
      },
      [&](BrushNode& brushNode) {
        return NodeContents{brushNode.setBrush(std::get<Brush>(std::move(contents)))};
      },
      [&](PatchNode& patchNode) {
        return NodeContents{
          patchNode.setPatch(std::get<BezierPatch>(std::move(contents)))};
      }));
  }

  // the compact move section: swap each record with its brush in place (the swap writes the
  // old state back into the record, so do, undo and redo are the same call), inside the same
  // nodesWillChange/DidChange batch above.
  for (auto& [brushNode, state] : compactNodesToSwap)
  {
    brushNode->swapBrushTranslation(state);
  }

  if (!compactTransformNodes.empty())
  {
    if (!rebuiltTransformBrushes.empty())
    {
      for (size_t i = 0u; i < compactTransformNodes.size(); ++i)
      {
        compactTransformNodes[i].state = std::move(rebuiltTransformBrushes[i].second);
        (void)compactTransformNodes[i].brushNode->setBrush(
          std::move(rebuiltTransformBrushes[i].first));
      }
    }
    else
    {
      for (auto& entry : compactTransformNodes)
      {
        contract_assert(entry.initialNewBrush.has_value());
        (void)entry.brushNode->setBrush(std::move(*entry.initialNewBrush));
        entry.initialNewBrush.reset(); // free BrushGeometry immediately on first Do
      }
    }
  }
  return true;
}

} // namespace

SwapNodeContentsCommand::SwapNodeContentsCommand(
  std::string name,
  std::vector<std::pair<Node*, NodeContents>> nodes,
  std::vector<std::pair<BrushNode*, CompactBrushState>> compactNodes,
  std::vector<CompactTransformSwap> compactTransformNodes)
  : UpdateLinkedGroupsCommandBase{std::move(name), true}
  , m_nodes{std::move(nodes)}
  , m_compactNodes{std::move(compactNodes)}
  , m_compactTransformNodes{std::move(compactTransformNodes)}
{
}

SwapNodeContentsCommand::~SwapNodeContentsCommand() = default;

bool SwapNodeContentsCommand::doPerformDo(Map& map)
{
  return doSwapNodeContents(m_nodes, m_compactNodes, m_compactTransformNodes, map);
}

bool SwapNodeContentsCommand::doPerformUndo(Map& map)
{
  return doSwapNodeContents(m_nodes, m_compactNodes, m_compactTransformNodes, map);
}

bool SwapNodeContentsCommand::doCollateWith(UndoableCommand& command)
{
  if (auto* other = dynamic_cast<SwapNodeContentsCommand*>(&command))
  {
    if (!m_compactTransformNodes.empty() || !other->m_compactTransformNodes.empty())
    {
      return false;
    }
    // Collate only when BOTH sections cover the same node sets. A successful collate
    // discards the other command and keeps this one's stored old state, so every node must
    // sit in the same section (full vs compact) in both, or the kept record could not swap
    // the other command's live state back. A brush that is compact in one move and full in
    // the next (e.g. it moved near the world edge and fell back) therefore does not collate.
    const auto sortedKeys = [](const auto& pairs) {
      auto keys = pairs | std::views::keys | kdl::ranges::to<std::vector>();
      std::ranges::sort(keys);
      return keys;
    };

    return sortedKeys(m_nodes) == sortedKeys(other->m_nodes)
           && sortedKeys(m_compactNodes) == sortedKeys(other->m_compactNodes);
  }

  return false;
}

} // namespace tb::mdl
