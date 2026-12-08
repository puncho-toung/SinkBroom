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

#include "base/Notifier.h"
#include "mdl/BrushNode.h"
#include "mdl/CompactBrushState.h"
#include "mdl/GameInfo.h"
#include "mdl/Map.h"
#include "mdl/Map_Assets.h"
#include "mdl/Map_World.h"
#include "mdl/Node.h"
#include "mdl/NodeQueries.h"

#include "kd/ranges/to.h"

#include <ranges>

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

void doSwapNodeContents(
  std::vector<std::pair<Node*, NodeContents>>& nodesToSwap,
  std::vector<std::pair<BrushNode*, CompactBrushState>>& compactNodesToSwap,
  Map& map)
{
  auto nodes = nodesToSwap | std::views::keys | kdl::ranges::to<std::vector<Node*>>();
  for (auto& [brushNode, state] : compactNodesToSwap)
  {
    nodes.push_back(brushNode);
  }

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
}

} // namespace

SwapNodeContentsCommand::SwapNodeContentsCommand(
  std::string name,
  std::vector<std::pair<Node*, NodeContents>> nodes,
  std::vector<std::pair<BrushNode*, CompactBrushState>> compactNodes)
  : UpdateLinkedGroupsCommandBase{std::move(name), true}
  , m_nodes{std::move(nodes)}
  , m_compactNodes{std::move(compactNodes)}
{
}

SwapNodeContentsCommand::~SwapNodeContentsCommand() = default;

bool SwapNodeContentsCommand::doPerformDo(Map& map)
{
  doSwapNodeContents(m_nodes, m_compactNodes, map);
  return true;
}

bool SwapNodeContentsCommand::doPerformUndo(Map& map)
{
  doSwapNodeContents(m_nodes, m_compactNodes, map);
  return true;
}

bool SwapNodeContentsCommand::doCollateWith(UndoableCommand& command)
{
  if (auto* other = dynamic_cast<SwapNodeContentsCommand*>(&command))
  {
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
