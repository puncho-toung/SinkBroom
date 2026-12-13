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

#include "mdl/Selection.h"

#include "mdl/Brush.h"
#include "mdl/BrushFace.h" // IWYU pragma: keep
#include "mdl/BrushNode.h"
#include "mdl/EntityNode.h"
#include "mdl/GroupNode.h"
#include "mdl/LayerNode.h"
#include "mdl/LinkedGroupUtils.h"
#include "mdl/Map.h"
#include "mdl/ModelUtils.h"
#include "mdl/Node.h"
#include "mdl/NodeQueries.h"
#include "mdl/PatchNode.h"
#include "mdl/SelectionChange.h"
#include "mdl/WorldNode.h"

#include "kd/overload.h"
#include "kd/ranges/to.h"
#include "kd/reflection_impl.h"

#include <algorithm>
#include <bit>
#include <ranges>
#include <type_traits>
#include <unordered_set>

namespace tb::mdl
{
namespace
{

template <typename MapT, typename KeyT>
void incCount(MapT& map, KeyT&& key)
{
  ++map[std::forward<KeyT>(key)];
}

template <typename MapT, typename KeyT>
void decCount(MapT& map, const KeyT& key)
{
  if (const auto it = map.find(key); it != map.end())
  {
    if (--it->second == 0u)
    {
      map.erase(it);
    }
  }
}

FaceAttribsSummary::ColorKey toColorKey(const std::optional<Color>& color)
{
  if (!color)
  {
    return FaceAttribsSummary::ColorKey{};
  }
  const auto vec = color->to<RgbaF>().toVec();
  return FaceAttribsSummary::ColorKey{
    true,
    FaceAttribsSummary::floatToBits(vec[0]),
    FaceAttribsSummary::floatToBits(vec[1]),
    FaceAttribsSummary::floatToBits(vec[2]),
    FaceAttribsSummary::floatToBits(vec[3])};
}

template <typename Visitor>
void visitSelectedBrushSubtree(const std::vector<Node*>& roots, Visitor&& visitor)
{
  for (auto* root : roots)
  {
    root->accept(kdl::overload(
      [](WorldNode&) {},
      [](LayerNode&) {},
      [](
        auto&& thisLambda, GroupNode& groupNode) { groupNode.visitChildren(thisLambda); },
      [](auto&& thisLambda, EntityNode& entityNode) {
        entityNode.visitChildren(thisLambda);
      },
      [&](BrushNode& brushNode) { visitor(brushNode); },
      [](PatchNode&) {}));
  }
}

std::vector<EntityNodeBase*> computeAllEntities(
  const Selection& selection, WorldNode& worldNode)
{
  if (!selection.hasAny())
  {
    return {&worldNode};
  }

  auto result = std::vector<EntityNodeBase*>{};
  auto seen = std::unordered_set<EntityNodeBase*>{};
  EntityNodeBase* lastEntity = nullptr;
  const auto addEntity = [&](EntityNodeBase* entityNode) {
    if (entityNode != nullptr && entityNode != lastEntity)
    {
      lastEntity = entityNode;
      if (seen.insert(entityNode).second)
      {
        result.push_back(entityNode);
      }
    }
  };

  for (auto* node : selection.nodes)
  {
    node->accept(kdl::overload(
      [](WorldNode&) {},
      [](LayerNode&) {},
      [](
        auto&& thisLambda, GroupNode& groupNode) { groupNode.visitChildren(thisLambda); },
      [&](EntityNode& entityNode) { addEntity(&entityNode); },
      [&](BrushNode& brushNode) { addEntity(brushNode.entity()); },
      [&](PatchNode& patchNode) { addEntity(patchNode.entity()); }));
  }

  if (result.empty())
  {
    return {&worldNode};
  }

  std::ranges::sort(result);
  if (result.size() > 1)
  {
    // filter out worldspawn
    result = result | std::views::filter([](const auto* entityNode) {
               return entityNode->entity().classname()
                      != EntityPropertyValues::WorldspawnClassname;
             })
             | kdl::ranges::to<std::vector>();
  }

  return result;
}

std::vector<BrushNode*> computeAllBrushes(const Selection& selection)
{
  auto result = std::vector<BrushNode*>{};

  for (auto* node : selection.nodes)
  {
    node->accept(kdl::overload(
      [](WorldNode&) {},
      [](LayerNode&) {},
      [](
        auto&& thisLambda, GroupNode& groupNode) { groupNode.visitChildren(thisLambda); },
      [](auto&& thisLambda, EntityNode& entityNode) {
        entityNode.visitChildren(thisLambda);
      },
      [&](BrushNode& brushNode) { result.push_back(&brushNode); },
      [&](PatchNode&) {}));
  }

  return result;
}

std::vector<PatchNode*> computeAllPatches(const Selection& selection)
{
  if (selection.hasPatchFaces())
  {
    return selection.patchFaces;
  }

  auto result = std::vector<PatchNode*>{};

  for (auto* node : selection.nodes)
  {
    node->accept(kdl::overload(
      [](WorldNode&) {},
      [](LayerNode&) {},
      [](
        auto&& thisLambda, GroupNode& groupNode) { groupNode.visitChildren(thisLambda); },
      [](auto&& thisLambda, EntityNode& entityNode) {
        entityNode.visitChildren(thisLambda);
      },
      [](BrushNode&) {},
      [&](PatchNode& patchNode) { result.push_back(&patchNode); }));
  }

  return result;
}

std::vector<BrushFaceHandle> computeAllBrushFaces(
  const Selection& selection, WorldNode& worldNode)
{
  if (selection.hasBrushFaces())
  {
    return selection.brushFaces;
  }

  auto faces = collectBrushFaces(selection.nodes);
  if (worldNode.groupCount() < 2)
  {
    return faces;
  }
  return faceSelectionWithLinkedGroupConstraints(worldNode, faces).facesToSelect;
}

template <typename T, std::ranges::range S>
auto applyChange(std::vector<T>& s1, S&& remove, S&& add)
{
  // removing the deselected objects one at a time scanned the whole selection each time,
  // so deselecting a large selection was quadratic (ES1). For the node lists (T is a
  // pointer) take them out in one stable pass; the kept objects keep their order, so the
  // selection reads exactly as before. The brush-face list is small and keeps the loop.
  if constexpr (std::is_pointer_v<T>)
  {
    auto removed = std::unordered_set<T>{};
    for (const auto& x : remove)
    {
      removed.insert(x);
    }
    if (!removed.empty())
    {
      std::erase_if(s1, [&](const auto& x) { return removed.contains(x); });
    }
  }
  else if (remove.size() > 16u)
  {
    if constexpr (std::is_same_v<T, BrushFaceHandle>)
    {
      struct HandleHash
      {
        size_t operator()(const BrushFaceHandle& h) const noexcept
        {
          size_t seed = std::hash<const BrushNode*>{}(h.node());
          seed ^= std::hash<size_t>{}(h.faceIndex()) + 0x9e3779b97f4a7c15ULL
                  + (seed << 6) + (seed >> 2);
          return seed;
        }
      };
      auto removed = std::unordered_set<BrushFaceHandle, HandleHash>{};
      removed.reserve(remove.size());
      for (const auto& x : remove)
      {
        removed.insert(x);
      }
      std::erase_if(s1, [&](const auto& x) { return removed.contains(x); });
    }
    else
    {
      for (const auto& x : remove)
      {
        std::erase(s1, x);
      }
    }
  }
  else
  {
    for (const auto& x : remove)
    {
      std::erase(s1, x);
    }
  }
  s1.insert(s1.end(), add.begin(), add.end());
}

template <typename T>
auto makeNodeFilter()
{
  return std::views::transform([](auto* n) { return dynamic_cast<T*>(n); })
         | std::views::filter([](auto* n) { return n != nullptr; });
}

} // namespace

size_t FaceAttribsSummary::ColorKeyHash::operator()(const ColorKey& key) const noexcept
{
  size_t h = key.hasValue ? 0x9e3779b97f4a7c15ULL : 0ULL;
  h ^= static_cast<size_t>(key.r) + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
  h ^= static_cast<size_t>(key.g) + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
  h ^= static_cast<size_t>(key.b) + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
  h ^= static_cast<size_t>(key.a) + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
  return h;
}

uint32_t FaceAttribsSummary::floatToBits(float v)
{
  if (v == 0.0f)
  {
    v = 0.0f;
  }
  return std::bit_cast<uint32_t>(v);
}

float FaceAttribsSummary::bitsToFloat(const uint32_t bits)
{
  return std::bit_cast<float>(bits);
}

void FaceAttribsSummary::clear()
{
  totalFaces = 0u;
  materialNameCounts.clear();
  xOffsetCounts.clear();
  yOffsetCounts.clear();
  rotationCounts.clear();
  xScaleCounts.clear();
  yScaleCounts.clear();
  surfaceValueCounts.clear();
  optionalColorCounts.clear();
  hasSurfaceValueCount = 0u;
  hasSurfaceFlagsAttrCount = 0u;
  hasSurfaceContentsAttrCount = 0u;
  hasColorValueCount = 0u;
  surfaceFlagsBitCounts.fill(0u);
  surfaceContentsBitCounts.fill(0u);
}

void FaceAttribsSummary::addFace(const BrushFace& face)
{
  ++totalFaces;
  incCount(materialNameCounts, face.materialName());

  const auto& uv = face.uvAttributes();
  const auto& sa = face.surfaceAttributes();
  incCount(xOffsetCounts, floatToBits(uv.offset.x()));
  incCount(yOffsetCounts, floatToBits(uv.offset.y()));
  incCount(rotationCounts, floatToBits(uv.rotation));
  incCount(xScaleCounts, floatToBits(uv.scale.x()));
  incCount(yScaleCounts, floatToBits(uv.scale.y()));
  incCount(surfaceValueCounts, floatToBits(face.resolvedSurfaceValue()));

  const auto colorKey = toColorKey(sa.color);
  auto [it, inserted] =
    optionalColorCounts.try_emplace(colorKey, std::pair{size_t{0u}, sa.color});
  ++it->second.first;

  if (sa.value.has_value())
  {
    ++hasSurfaceValueCount;
  }
  if (sa.flags.has_value())
  {
    ++hasSurfaceFlagsAttrCount;
  }
  if (sa.contents.has_value())
  {
    ++hasSurfaceContentsAttrCount;
  }
  if (sa.color.has_value())
  {
    ++hasColorValueCount;
  }

  const uint32_t sf = static_cast<uint32_t>(face.resolvedSurfaceFlags());
  const uint32_t sc = static_cast<uint32_t>(face.resolvedSurfaceContents());
  for (size_t b = 0u; b < 32u; ++b)
  {
    if ((sf & (1u << b)) != 0u)
    {
      ++surfaceFlagsBitCounts[b];
    }
    if ((sc & (1u << b)) != 0u)
    {
      ++surfaceContentsBitCounts[b];
    }
  }
}

void FaceAttribsSummary::removeFace(const BrushFace& face)
{
  if (totalFaces == 0u)
  {
    return;
  }
  --totalFaces;
  decCount(materialNameCounts, face.materialName());

  const auto& uv = face.uvAttributes();
  const auto& sa = face.surfaceAttributes();
  decCount(xOffsetCounts, floatToBits(uv.offset.x()));
  decCount(yOffsetCounts, floatToBits(uv.offset.y()));
  decCount(rotationCounts, floatToBits(uv.rotation));
  decCount(xScaleCounts, floatToBits(uv.scale.x()));
  decCount(yScaleCounts, floatToBits(uv.scale.y()));
  decCount(surfaceValueCounts, floatToBits(face.resolvedSurfaceValue()));

  const auto colorKey = toColorKey(sa.color);
  if (const auto it = optionalColorCounts.find(colorKey);
      it != optionalColorCounts.end())
  {
    if (--it->second.first == 0u)
    {
      optionalColorCounts.erase(it);
    }
  }

  if (sa.value.has_value() && hasSurfaceValueCount > 0u)
  {
    --hasSurfaceValueCount;
  }
  if (sa.flags.has_value() && hasSurfaceFlagsAttrCount > 0u)
  {
    --hasSurfaceFlagsAttrCount;
  }
  if (sa.contents.has_value() && hasSurfaceContentsAttrCount > 0u)
  {
    --hasSurfaceContentsAttrCount;
  }
  if (sa.color.has_value() && hasColorValueCount > 0u)
  {
    --hasColorValueCount;
  }

  const uint32_t sf = static_cast<uint32_t>(face.resolvedSurfaceFlags());
  const uint32_t sc = static_cast<uint32_t>(face.resolvedSurfaceContents());
  for (size_t b = 0u; b < 32u; ++b)
  {
    if ((sf & (1u << b)) != 0u && surfaceFlagsBitCounts[b] > 0u)
    {
      --surfaceFlagsBitCounts[b];
    }
    if ((sc & (1u << b)) != 0u && surfaceContentsBitCounts[b] > 0u)
    {
      --surfaceContentsBitCounts[b];
    }
  }
}

std::pair<int, int> FaceAttribsSummary::surfaceFlagsState() const
{
  uint32_t setFlags = 0u;
  uint32_t mixedFlags = 0u;
  if (totalFaces > 0u)
  {
    for (size_t b = 0u; b < 32u; ++b)
    {
      const auto cnt = surfaceFlagsBitCounts[b];
      if (cnt == totalFaces)
      {
        setFlags |= (1u << b);
      }
      else if (cnt > 0u)
      {
        mixedFlags |= (1u << b);
      }
    }
  }
  return {static_cast<int>(setFlags), static_cast<int>(mixedFlags)};
}

std::pair<int, int> FaceAttribsSummary::surfaceContentsState() const
{
  uint32_t setFlags = 0u;
  uint32_t mixedFlags = 0u;
  if (totalFaces > 0u)
  {
    for (size_t b = 0u; b < 32u; ++b)
    {
      const auto cnt = surfaceContentsBitCounts[b];
      if (cnt == totalFaces)
      {
        setFlags |= (1u << b);
      }
      else if (cnt > 0u)
      {
        mixedFlags |= (1u << b);
      }
    }
  }
  return {static_cast<int>(setFlags), static_cast<int>(mixedFlags)};
}

kdl_reflect_impl(Selection);

Selection::Selection(Map& map)
  : m_map{&map}
{
}

void Selection::update(const SelectionChange& selectionChange)
{
  applyChange(nodes, selectionChange.deselectedNodes, selectionChange.selectedNodes);
  applyChange(
    groups,
    selectionChange.deselectedNodes | makeNodeFilter<GroupNode>(),
    selectionChange.selectedNodes | makeNodeFilter<GroupNode>());
  applyChange(
    entities,
    selectionChange.deselectedNodes | makeNodeFilter<EntityNode>(),
    selectionChange.selectedNodes | makeNodeFilter<EntityNode>());
  applyChange(
    brushes,
    selectionChange.deselectedNodes | makeNodeFilter<BrushNode>(),
    selectionChange.selectedNodes | makeNodeFilter<BrushNode>());
  applyChange(
    patches,
    selectionChange.deselectedNodes | makeNodeFilter<PatchNode>(),
    selectionChange.selectedNodes | makeNodeFilter<PatchNode>());

  applyChange(
    brushFaces, selectionChange.deselectedBrushFaces, selectionChange.selectedBrushFaces);
  applyChange(
    patchFaces, selectionChange.deselectedPatchFaces, selectionChange.selectedPatchFaces);

  if (nodes.empty())
  {
    m_brushEntityCounts.clear();
    m_patchEntityCounts.clear();
    m_containingLayerCounts.clear();
    m_containingGroupCounts.clear();
    m_aggregatesDirty = false;
    invalidateFaceSummary();
  }
  else if (!m_aggregatesDirty)
  {
    for (auto* node : selectionChange.deselectedNodes)
    {
      if (node->parent() == nullptr)
      {
        m_aggregatesDirty = true;
        break;
      }
      if (auto* layer = findContainingLayer(node))
      {
        decCount(m_containingLayerCounts, layer);
      }
      if (auto* group = findContainingGroup(node))
      {
        decCount(m_containingGroupCounts, group);
      }
      if (auto* brushNode = dynamic_cast<BrushNode*>(node))
      {
        decCount(m_brushEntityCounts, brushNode->entity());
      }
      else if (auto* patchNode = dynamic_cast<PatchNode*>(node))
      {
        decCount(m_patchEntityCounts, patchNode->entity());
      }
    }

    if (!m_aggregatesDirty)
    {
      for (auto* node : selectionChange.selectedNodes)
      {
        if (auto* layer = findContainingLayer(node))
        {
          incCount(m_containingLayerCounts, layer);
        }
        if (auto* group = findContainingGroup(node))
        {
          incCount(m_containingGroupCounts, group);
        }
        if (auto* brushNode = dynamic_cast<BrushNode*>(node))
        {
          incCount(m_brushEntityCounts, brushNode->entity());
        }
        else if (auto* patchNode = dynamic_cast<PatchNode*>(node))
        {
          incCount(m_patchEntityCounts, patchNode->entity());
        }
      }
    }
  }

  if (m_faceSummaryValid)
  {
    if (!selectionChange.selectedBrushFaces.empty()
        || !selectionChange.deselectedBrushFaces.empty() || nodes.empty())
    {
      invalidateFaceSummary();
    }
    else
    {
      visitSelectedBrushSubtree(
        selectionChange.deselectedNodes, [&](BrushNode& brushNode) {
          for (const auto& face : brushNode.brush().faces())
          {
            m_faceSummary.removeFace(face);
          }
        });
      visitSelectedBrushSubtree(selectionChange.selectedNodes, [&](BrushNode& brushNode) {
        for (const auto& face : brushNode.brush().faces())
        {
          m_faceSummary.addFace(face);
        }
      });
    }
  }

  invalidate();
}

void Selection::clear()
{
  nodes.clear();
  groups.clear();
  entities.clear();
  brushes.clear();
  patches.clear();
  patchFaces.clear();

  m_brushEntityCounts.clear();
  m_patchEntityCounts.clear();
  m_containingLayerCounts.clear();
  m_containingGroupCounts.clear();
  m_aggregatesDirty = false;
  invalidateFaceSummary();

  invalidate();
}

void Selection::invalidate()
{
  m_cachedAllEntities = std::nullopt;
  m_cachedAllBrushes = std::nullopt;
  m_cachedAllPatches = std::nullopt;
  m_cachedAllBrushFaces = std::nullopt;
}

void Selection::willChangeNodes(const std::vector<Node*>& changedNodes)
{
  if (!m_willChangeSelectedBrushes.empty())
  {
    invalidateFaceSummary();
    m_willChangeSelectedBrushes.clear();
  }
  if (!m_faceSummaryValid)
  {
    return;
  }

  for (auto* node : changedNodes)
  {
    if (auto* brushNode = dynamic_cast<BrushNode*>(node);
        brushNode != nullptr && brushNode->transitivelySelected())
    {
      if (m_willChangeSelectedBrushes.insert(brushNode).second)
      {
        for (const auto& face : brushNode->brush().faces())
        {
          m_faceSummary.removeFace(face);
        }
      }
    }
    else if (node->transitivelySelected())
    {
      invalidateFaceSummary();
      m_willChangeSelectedBrushes.clear();
      return;
    }
  }
}

void Selection::didChangeGeometryNodes(
  const std::vector<Node*>& changedNodes, const bool faceCountsChanged)
{
  if (faceCountsChanged)
  {
    m_cachedAllBrushFaces = std::nullopt;
  }

  if (!m_faceSummaryValid)
  {
    m_willChangeSelectedBrushes.clear();
    return;
  }

  for (auto* node : changedNodes)
  {
    if (auto* brushNode = dynamic_cast<BrushNode*>(node);
        brushNode != nullptr && m_willChangeSelectedBrushes.erase(brushNode) > 0u)
    {
      for (const auto& face : brushNode->brush().faces())
      {
        m_faceSummary.addFace(face);
      }
    }
  }
  if (!m_willChangeSelectedBrushes.empty())
  {
    invalidateFaceSummary();
    m_willChangeSelectedBrushes.clear();
  }
}

void Selection::invalidateFaceSummary()
{
  m_faceSummaryValid = false;
  m_faceSummary.clear();
  m_willChangeSelectedBrushes.clear();
}

bool Selection::hasAny() const
{
  return hasNodes() || hasBrushFaces() || hasPatchFaces();
}

bool Selection::hasNodes() const
{
  return !nodes.empty();
}

bool Selection::hasGroups() const
{
  return !groups.empty();
}

bool Selection::hasOnlyGroups() const
{
  return hasNodes() && nodes.size() == groups.size();
}

bool Selection::hasEntities() const
{
  return !entities.empty();
}

bool Selection::hasOnlyEntities() const
{
  return hasNodes() && nodes.size() == entities.size();
}

bool Selection::hasBrushes() const
{
  return !brushes.empty();
}

bool Selection::hasOnlyBrushes() const
{
  return hasNodes() && nodes.size() == brushes.size();
}

bool Selection::hasPatches() const
{
  return !patches.empty();
}

bool Selection::hasOnlyPatches() const
{
  return hasNodes() && nodes.size() == patches.size();
}

bool Selection::hasOnlyGeometryNodes() const
{
  return hasNodes() && nodes.size() == brushes.size() + patches.size();
}

bool Selection::hasBrushFaces() const
{
  return !brushFaces.empty();
}

bool Selection::hasAnyBrushFaces() const
{
  if (hasBrushFaces() || hasBrushes())
  {
    return true;
  }
  if (!hasGroups() && !hasEntities())
  {
    return false;
  }
  if (m_cachedAllBrushes)
  {
    return !m_cachedAllBrushes->empty();
  }
  bool found = false;
  auto check = [&](auto&& self, const Node& node) -> void {
    if (found)
    {
      return;
    }
    node.accept(kdl::overload(
      [](const WorldNode&) {},
      [](const LayerNode&) {},
      [&](const GroupNode& g) { g.visitChildren(self); },
      [&](const EntityNode& e) { e.visitChildren(self); },
      [&](const BrushNode&) { found = true; },
      [](const PatchNode&) {}));
  };
  for (const auto* g : groups)
  {
    check(check, *g);
    if (found)
    {
      return true;
    }
  }
  for (const auto* e : entities)
  {
    check(check, *e);
    if (found)
    {
      return true;
    }
  }
  return false;
}

bool Selection::hasPatchFaces() const
{
  return !patchFaces.empty();
}

bool Selection::hasAnyFaces() const
{
  return hasBrushFaces() || hasPatchFaces();
}

void Selection::ensureAggregates() const
{
  if (!m_aggregatesDirty)
  {
    return;
  }

  m_brushEntityCounts.clear();
  m_patchEntityCounts.clear();
  m_containingLayerCounts.clear();
  m_containingGroupCounts.clear();

  for (auto* node : nodes)
  {
    if (auto* layer = findContainingLayer(node))
    {
      incCount(m_containingLayerCounts, layer);
    }
    if (auto* group = findContainingGroup(node))
    {
      incCount(m_containingGroupCounts, group);
    }
  }
  for (auto* brushNode : brushes)
  {
    incCount(m_brushEntityCounts, brushNode->entity());
  }
  for (auto* patchNode : patches)
  {
    incCount(m_patchEntityCounts, patchNode->entity());
  }
  m_aggregatesDirty = false;
}

void Selection::ensureFaceSummary() const
{
  if (m_faceSummaryValid)
  {
    return;
  }
  m_faceSummary.clear();
  for (const auto* brushNode : allBrushes())
  {
    for (const auto& face : brushNode->brush().faces())
    {
      m_faceSummary.addFace(face);
    }
  }
  m_faceSummaryValid = true;
}

EntityNodeBase* Selection::commonBrushEntity() const
{
  ensureAggregates();
  return !brushes.empty() && m_brushEntityCounts.size() == 1u
           ? m_brushEntityCounts.begin()->first
           : nullptr;
}

EntityNodeBase* Selection::commonPatchEntity() const
{
  ensureAggregates();
  return !patches.empty() && m_patchEntityCounts.size() == 1u
           ? m_patchEntityCounts.begin()->first
           : nullptr;
}

std::vector<LayerNode*> Selection::containingLayersUserSorted() const
{
  ensureAggregates();
  auto result = std::vector<LayerNode*>{};
  result.reserve(m_containingLayerCounts.size());
  for (const auto& [layer, count] : m_containingLayerCounts)
  {
    if (count > 0u)
    {
      result.push_back(layer);
    }
  }
  LayerNode::sortLayers(result);
  return result;
}

GroupNode* Selection::singleContainingGroup() const
{
  ensureAggregates();
  return m_containingGroupCounts.size() == 1u ? m_containingGroupCounts.begin()->first
                                              : nullptr;
}

const FaceAttribsSummary& Selection::faceAttribsSummary() const
{
  ensureFaceSummary();
  return m_faceSummary;
}

bool Selection::hasValidFaceAttribsSummary() const
{
  return m_faceSummaryValid;
}

const std::vector<EntityNodeBase*>& Selection::allEntities() const
{
  if (!m_cachedAllEntities)
  {
    m_cachedAllEntities = computeAllEntities(*this, m_map->worldNode());
  }

  return *m_cachedAllEntities;
}

const std::vector<BrushNode*>& Selection::allBrushes() const
{
  if (!m_cachedAllBrushes)
  {
    m_cachedAllBrushes = computeAllBrushes(*this);
  }

  return *m_cachedAllBrushes;
}

const std::vector<PatchNode*>& Selection::allPatches() const
{
  if (!m_cachedAllPatches)
  {
    m_cachedAllPatches = computeAllPatches(*this);
  }

  return *m_cachedAllPatches;
}

const std::vector<BrushFaceHandle>& Selection::allBrushFaces() const
{
  if (!m_cachedAllBrushFaces)
  {
    m_cachedAllBrushFaces = computeAllBrushFaces(*this, m_map->worldNode());
  }

  return *m_cachedAllBrushFaces;
}

} // namespace tb::mdl
