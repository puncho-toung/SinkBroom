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

#include "mdl/WorldNode.h"

#include "mdl/BrushFace.h"
#include "mdl/BrushNode.h"
#include "mdl/EntityNode.h"
#include "mdl/GroupNode.h"
#include "mdl/LayerNode.h"
#include "mdl/Octree.h"
#include "mdl/PatchNode.h"
#include "mdl/TagVisitor.h"
#include "mdl/Validator.h"
#include "mdl/ValidatorRegistry.h"

#include "kd/const_overload.h"
#include "kd/contracts.h"
#include "kd/k.h"
#include "kd/overload.h"

#include "vm/bbox_io.h" // IWYU pragma: keep

#include <string>
#include <vector>

namespace tb::mdl
{
namespace
{

// the size of the smallest cell of the node tree
constexpr auto NodeTreeMinSize = 256.0;

} // namespace

WorldNode::WorldNode(
  EntityPropertyConfig entityPropertyConfig, Entity entity, const MapFormat mapFormat)
  : m_entityPropertyConfig{std::move(entityPropertyConfig)}
  , m_mapFormat{mapFormat}
  , m_defaultLayer{nullptr}
  , m_validatorRegistry{std::make_unique<ValidatorRegistry>()}
  , m_nodeTree{std::make_unique<NodeTree>(NodeTreeMinSize)}
  , m_updateNodeTree{true}
{
  entity.addOrUpdateProperty(
    EntityPropertyKeys::Classname, EntityPropertyValues::WorldspawnClassname);
  entity.setPointEntity(false);
  setEntity(std::move(entity));
  createDefaultLayer();
}

WorldNode::WorldNode(
  EntityPropertyConfig entityPropertyConfig,
  std::initializer_list<EntityProperty> properties,
  const MapFormat mapFormat)
  : WorldNode{entityPropertyConfig, Entity{std::move(properties)}, mapFormat}
{
}

WorldNode::~WorldNode() = default;

EntityPropertyConfig& WorldNode::entityPropertyConfig()
{
  return m_entityPropertyConfig;
}

MapFormat WorldNode::mapFormat() const
{
  return m_mapFormat;
}

const NodeTree& WorldNode::nodeTree() const
{
  return *m_nodeTree;
}

size_t WorldNode::groupCount() const
{
  return m_groupCount;
}

size_t WorldNode::entityCount() const
{
  return 1u + m_entityCount;
}

size_t WorldNode::structuralBrushCount() const
{
  return m_worldBrushCount;
}

std::vector<GroupNode*> WorldNode::groupsWithLinkId(const std::string& linkId) const
{
  if (const auto it = m_groupsByLinkId.find(linkId); it != m_groupsByLinkId.end())
  {
    return it->second;
  }
  return {};
}

size_t WorldNode::linkedGroupCount(const std::string& linkId) const
{
  if (const auto it = m_groupsByLinkId.find(linkId); it != m_groupsByLinkId.end())
  {
    return it->second.size();
  }
  return 0u;
}

void WorldNode::updateGroupLinkId(
  GroupNode& groupNode, const std::string& oldLinkId, const std::string& newLinkId)
{
  if (oldLinkId == newLinkId)
  {
    return;
  }

  if (const auto it = m_groupsByLinkId.find(oldLinkId); it != m_groupsByLinkId.end())
  {
    auto& bucket = it->second;
    const auto gIt = std::ranges::find(bucket, &groupNode);
    if (gIt != bucket.end())
    {
      *gIt = bucket.back();
      bucket.pop_back();
      if (bucket.empty())
      {
        m_groupsByLinkId.erase(it);
      }
    }
  }

  auto& dest = m_groupsByLinkId[newLinkId];
  if (std::ranges::find(dest, &groupNode) == dest.end())
  {
    dest.push_back(&groupNode);
  }
}

std::vector<GroupNode*> WorldNode::groupsWithPendingChanges() const
{
  if (m_groupsWithPendingChanges.empty())
  {
    return {};
  }
  return {m_groupsWithPendingChanges.begin(), m_groupsWithPendingChanges.end()};
}

void WorldNode::updateGroupPendingChanges(
  GroupNode& groupNode, const bool hasPendingChanges)
{
  if (hasPendingChanges)
  {
    m_groupsWithPendingChanges.insert(&groupNode);
  }
  else
  {
    m_groupsWithPendingChanges.erase(&groupNode);
  }
}

LayerNode* WorldNode::defaultLayer()
{
  contract_pre(m_defaultLayer != nullptr);

  return m_defaultLayer;
}

const LayerNode* WorldNode::defaultLayer() const
{
  contract_pre(m_defaultLayer != nullptr);

  return m_defaultLayer;
}

std::vector<LayerNode*> WorldNode::allLayers()
{
  return KDL_CONST_OVERLOAD(allLayers());
}

std::vector<const LayerNode*> WorldNode::allLayers() const
{
  auto layers = std::vector<const LayerNode*>{};
  visitChildren(kdl::overload(
    [](const WorldNode&) {},
    [&](const LayerNode& layerNode) { layers.push_back(&layerNode); },
    [](const GroupNode&) {},
    [](const EntityNode&) {},
    [](const BrushNode&) {},
    [](const PatchNode&) {}));
  return layers;
}

std::vector<LayerNode*> WorldNode::customLayers()
{
  return KDL_CONST_OVERLOAD(customLayers());
}

std::vector<const LayerNode*> WorldNode::customLayers() const
{
  auto layers = std::vector<const LayerNode*>{};

  const auto& children = Node::children();
  for (auto it = std::next(std::begin(children)); it != std::end(children); ++it)
  {
    (*it)->accept(kdl::overload(
      [](const WorldNode&) {},
      [&](const LayerNode& layerNode) { layers.push_back(&layerNode); },
      [](const GroupNode&) {},
      [](const EntityNode&) {},
      [](const BrushNode&) {},
      [](const PatchNode&) {}));
  }

  return layers;
}

std::vector<LayerNode*> WorldNode::allLayersUserSorted()
{
  return KDL_CONST_OVERLOAD(allLayersUserSorted());
}

std::vector<const LayerNode*> WorldNode::allLayersUserSorted() const
{
  auto result = allLayers();
  LayerNode::sortLayers(result);
  return result;
}

std::vector<LayerNode*> WorldNode::customLayersUserSorted()
{
  return KDL_CONST_OVERLOAD(customLayersUserSorted());
}

std::vector<const LayerNode*> WorldNode::customLayersUserSorted() const
{
  auto result = customLayers();
  LayerNode::sortLayers(result);
  return result;
}

void WorldNode::createDefaultLayer()
{
  m_defaultLayer = new LayerNode{Layer{"Default Layer", K(defaultLayer)}};
  addChild(m_defaultLayer);

  contract_post(m_defaultLayer->layer().sortIndex() == Layer::defaultLayerSortIndex());
}

std::vector<const Validator*> WorldNode::registeredValidators() const
{
  return m_validatorRegistry->registeredValidators();
}

std::vector<const IssueQuickFix*> WorldNode::quickFixes(const IssueType issueTypes) const
{
  return m_validatorRegistry->quickFixes(issueTypes);
}

void WorldNode::registerValidator(std::unique_ptr<Validator> validator)
{
  m_validatorRegistry->registerValidator(std::move(validator));
  invalidateAllIssues();
}

void WorldNode::unregisterAllValidators()
{
  m_validatorRegistry->unregisterAllValidators();
  invalidateAllIssues();
}

void WorldNode::disableNodeTreeUpdates()
{
  m_updateNodeTree = false;
}

void WorldNode::enableNodeTreeUpdates()
{
  m_updateNodeTree = true;
}

void WorldNode::rebuildNodeTree()
{
  auto items = std::vector<std::pair<vm::bbox3d, Node*>>{};
  const auto addNode = [&](auto& node) {
    if (node.shouldAddToSpacialIndex())
    {
      items.emplace_back(node.physicalBounds(), &node);
    }
  };

  accept(kdl::overload(
    [&](auto&& thisLambda, WorldNode& worldNode) {
      addNode(worldNode);
      worldNode.visitChildren(thisLambda);
    },
    [&](auto&& thisLambda, LayerNode& layerNode) {
      addNode(layerNode);
      layerNode.visitChildren(thisLambda);
    },
    [&](auto&& thisLambda, GroupNode& groupNode) {
      addNode(groupNode);
      groupNode.visitChildren(thisLambda);
    },
    [&](auto&& thisLambda, EntityNode& entityNode) {
      addNode(entityNode);
      entityNode.visitChildren(thisLambda);
    },
    [&](BrushNode& brushNode) { addNode(brushNode); },
    [&](PatchNode& patchNode) { addNode(patchNode); }));

  m_nodeTree->build(std::move(items));
}

void WorldNode::rebuildNodeTree(kdl::task_manager& taskManager)
{
  auto items = std::vector<std::pair<vm::bbox3d, Node*>>{};
  const auto addNode = [&](auto& node) {
    if (node.shouldAddToSpacialIndex())
    {
      items.emplace_back(node.physicalBounds(), &node);
    }
  };

  accept(kdl::overload(
    [&](auto&& thisLambda, WorldNode& worldNode) {
      addNode(worldNode);
      worldNode.visitChildren(thisLambda);
    },
    [&](auto&& thisLambda, LayerNode& layerNode) {
      addNode(layerNode);
      layerNode.visitChildren(thisLambda);
    },
    [&](auto&& thisLambda, GroupNode& groupNode) {
      addNode(groupNode);
      groupNode.visitChildren(thisLambda);
    },
    [&](auto&& thisLambda, EntityNode& entityNode) {
      addNode(entityNode);
      entityNode.visitChildren(thisLambda);
    },
    [&](BrushNode& brushNode) { addNode(brushNode); },
    [&](PatchNode& patchNode) { addNode(patchNode); }));

  m_nodeTree->build(std::move(items), taskManager);
}

void WorldNode::invalidateAllIssues()
{
  accept([](auto&& thisLambda, Node& node) {
    node.invalidateIssues();
    node.visitChildren(thisLambda);
  });
}

const vm::bbox3d& WorldNode::doGetLogicalBounds() const
{
  // TODO: this should probably return the world bounds, as it does in
  // Layer::doGetLogicalBounds
  static const vm::bbox3d bounds;
  return bounds;
}

const vm::bbox3d& WorldNode::doGetPhysicalBounds() const
{
  return logicalBounds();
}

double WorldNode::doGetProjectedArea(const vm::axis::type) const
{
  return static_cast<double>(0);
}

Node* WorldNode::doClone(const vm::bbox3d& /* worldBounds */) const
{
  auto result =
    std::make_unique<WorldNode>(entityPropertyConfig(), entity(), mapFormat());
  cloneAttributes(*result);
  return result.release();
}

Node* WorldNode::doCloneRecursively(const vm::bbox3d& worldBounds) const
{
  contract_pre(children().front() == m_defaultLayer);

  const auto& myChildren = children();
  auto* worldNode = static_cast<WorldNode*>(clone(worldBounds));
  worldNode->defaultLayer()->addChildren(
    cloneRecursively(worldBounds, m_defaultLayer->children()));

  if (myChildren.size() > 1)
  {
    auto childClones = std::vector<Node*>{};
    childClones.reserve(myChildren.size() - 1);
    cloneRecursively(
      worldBounds,
      std::next(std::begin(myChildren)),
      std::end(myChildren),
      std::back_inserter(childClones));
    worldNode->addChildren(childClones);
  }

  return worldNode;
}

bool WorldNode::doCanAddChild(const Node& child) const
{
  return child.accept(kdl::overload(
    [](const WorldNode&) { return false; },
    [](const LayerNode&) { return true; },
    [](const GroupNode&) { return false; },
    [](const EntityNode&) { return false; },
    [](const BrushNode&) { return false; },
    [](const PatchNode&) { return false; }));
}

bool WorldNode::doCanRemoveChild(const Node& child) const
{
  return child.accept(kdl::overload(
    [](const WorldNode&) { return false; },
    [&](const LayerNode& layerNode) { return (&layerNode != defaultLayer()); },
    [](const GroupNode&) { return false; },
    [](const EntityNode&) { return false; },
    [](const BrushNode&) { return false; },
    [](const PatchNode&) { return false; }));
}

bool WorldNode::doRemoveIfEmpty() const
{
  return false;
}

bool WorldNode::doShouldAddToSpacialIndex() const
{
  return false;
}

void WorldNode::doDescendantWasAdded(Node& node, const size_t /* depth */)
{
  // NOTE: `node` is just the root of a subtree that is being connected to this World.
  // In some cases, (e.g. if `node` is a Group), `node` will not be added to the spatial
  // index, but some of its descendants may be. We need to recursively search the `node`
  // being connected and add it or any descendants that need to be added.
  if (m_updateNodeTree)
  {
    node.accept(kdl::overload(
      [&](
        auto&& thisLambda, WorldNode& worldNode) { worldNode.visitChildren(thisLambda); },
      [&](
        auto&& thisLambda, LayerNode& layerNode) { layerNode.visitChildren(thisLambda); },
      [&](
        auto&& thisLambda, GroupNode& groupNode) { groupNode.visitChildren(thisLambda); },
      [&](auto&& thisLambda, EntityNode& entityNode) {
        contract_assert(m_nodeTree->insert(entityNode.physicalBounds(), &entityNode));
        entityNode.visitChildren(thisLambda);
      },
      [&](BrushNode& brushNode) {
        contract_assert(m_nodeTree->insert(brushNode.physicalBounds(), &brushNode));
      },
      [&](PatchNode& patchNode) {
        contract_assert(m_nodeTree->insert(patchNode.physicalBounds(), &patchNode));
      }));
  }

  const auto updatePersistentId = [&](auto& persistentNode) {
    if (const auto persistentNodeId = persistentNode.persistentId())
    {
      contract_assert(*persistentNodeId < std::numeric_limits<IdType>::max());
      m_nextPersistentId = std::max(m_nextPersistentId, *persistentNodeId + 1u);
    }
    else
    {
      persistentNode.setPersistentId(m_nextPersistentId++);
    }
  };

  node.accept(kdl::overload(
    [&](auto&& thisLambda, WorldNode& worldNode) { worldNode.visitChildren(thisLambda); },
    [&](auto&& thisLambda, LayerNode& layerNode) {
      layerNode.visitChildren(thisLambda);
      if (&layerNode != defaultLayer())
      {
        updatePersistentId(layerNode);
      }
    },
    [&](auto&& thisLambda, GroupNode& groupNode) {
      ++m_groupCount;
      auto& bucket = m_groupsByLinkId[groupNode.linkId()];
      if (std::ranges::find(bucket, &groupNode) == bucket.end())
      {
        bucket.push_back(&groupNode);
      }
      if (groupNode.hasPendingChanges())
      {
        m_groupsWithPendingChanges.insert(&groupNode);
      }
      groupNode.visitChildren(thisLambda);
      updatePersistentId(groupNode);
    },
    [&](auto&& thisLambda, EntityNode& entityNode) {
      ++m_entityCount;
      entityNode.visitChildren(thisLambda);
    },
    [&](BrushNode& brushNode) {
      if (brushNode.entity() == this)
      {
        ++m_worldBrushCount;
      }
    },
    [&](PatchNode&) {}));
}

void WorldNode::doDescendantWillBeRemoved(Node& node, const size_t /* depth */)
{
  node.accept(kdl::overload(
    [&](auto&& thisLambda, WorldNode& worldNode) { worldNode.visitChildren(thisLambda); },
    [&](auto&& thisLambda, LayerNode& layerNode) { layerNode.visitChildren(thisLambda); },
    [&](auto&& thisLambda, GroupNode& groupNode) {
      contract_assert(m_groupCount > 0);
      --m_groupCount;
      m_groupsWithPendingChanges.erase(&groupNode);
      if (const auto it = m_groupsByLinkId.find(groupNode.linkId());
          it != m_groupsByLinkId.end())
      {
        auto& bucket = it->second;
        const auto gIt = std::ranges::find(bucket, &groupNode);
        if (gIt != bucket.end())
        {
          *gIt = bucket.back();
          bucket.pop_back();
          if (bucket.empty())
          {
            m_groupsByLinkId.erase(it);
          }
        }
      }
      groupNode.visitChildren(thisLambda);
    },
    [&](auto&& thisLambda, EntityNode& entityNode) {
      contract_assert(m_entityCount > 0);
      --m_entityCount;
      entityNode.visitChildren(thisLambda);
    },
    [&](BrushNode& brushNode) {
      if (brushNode.entity() == this)
      {
        contract_assert(m_worldBrushCount > 0);
        --m_worldBrushCount;
      }
    },
    [&](PatchNode&) {}));

  if (m_updateNodeTree)
  {
    node.accept(kdl::overload(
      [&](
        auto&& thisLambda, WorldNode& worldNode) { worldNode.visitChildren(thisLambda); },
      [&](
        auto&& thisLambda, LayerNode& layerNode) { layerNode.visitChildren(thisLambda); },
      [&](
        auto&& thisLambda, GroupNode& groupNode) { groupNode.visitChildren(thisLambda); },
      [&](auto&& thisLambda, EntityNode& entityNode) {
        contract_assert(m_nodeTree->remove(&entityNode));
        entityNode.visitChildren(thisLambda);
      },
      [&](BrushNode& brushNode) { contract_assert(m_nodeTree->remove(&brushNode)); },
      [&](PatchNode& patchNode) { contract_assert(m_nodeTree->remove(&patchNode)); }));
  }
}

void WorldNode::doDescendantPhysicalBoundsDidChange(Node& node)
{
  if (m_updateNodeTree)
  {
    node.accept(kdl::overload(
      [](WorldNode&) {},
      [](LayerNode&) {},
      [](GroupNode&) {},
      [&](EntityNode& entityNode) {
        m_nodeTree->update(entityNode.physicalBounds(), &entityNode);
      },
      [&](BrushNode& brushNode) {
        m_nodeTree->update(brushNode.physicalBounds(), &brushNode);
      },
      [&](PatchNode& patchNode) {
        m_nodeTree->update(patchNode.physicalBounds(), &patchNode);
      }));
  }
}

bool WorldNode::doSelectable() const
{
  return false;
}

void WorldNode::doPick(
  const EditorContext& editorContext, const vm::ray3d& ray, PickResult& pickResult)
{
  for (auto* node : m_nodeTree->find_intersectors(ray))
  {
    node->pick(editorContext, ray, pickResult);
  }
}

void WorldNode::doFindNodesContaining(const vm::vec3d& point, std::vector<Node*>& result)
{
  for (auto* node : m_nodeTree->find_containers(point))
  {
    node->findNodesContaining(point, result);
  }
}

void WorldNode::doAccept(NodeVisitor& visitor)
{
  visitor.visit(*this);
}

void WorldNode::doAccept(ConstNodeVisitor& visitor) const
{
  visitor.visit(*this);
}

const EntityPropertyConfig& WorldNode::doGetEntityPropertyConfig() const
{
  return m_entityPropertyConfig;
}

void WorldNode::doPropertiesDidChange(const vm::bbox3d& /* oldBounds */) {}

vm::vec3d WorldNode::doGetLinkSourceAnchor() const
{
  return vm::vec3d{0, 0, 0};
}

vm::vec3d WorldNode::doGetLinkTargetAnchor() const
{
  return vm::vec3d{0, 0, 0};
}

void WorldNode::doAcceptTagVisitor(TagVisitor& visitor)
{
  visitor.visit(*this);
}

void WorldNode::doAcceptTagVisitor(ConstTagVisitor& visitor) const
{
  visitor.visit(*this);
}

} // namespace tb::mdl
