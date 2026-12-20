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

#include "mdl/BrushBooleanOps.h"

#include "gl/Material.h"
#include "mdl/Brush.h"
#include "mdl/BrushBuilder.h"
#include "mdl/BrushFace.h"
#include "mdl/BrushGeometry.h"
#include "mdl/BrushNode.h"
#include "mdl/EditorContext.h"
#include "mdl/GameConfig.h"
#include "mdl/GameInfo.h"
#include "mdl/GroupNode.h"
#include "mdl/HotspotFitter.h"
#include "mdl/Map.h"
#include "mdl/Map_Nodes.h"
#include "mdl/Map_Selection.h"
#include "mdl/ModelUtils.h"
#include "mdl/Node.h"
#include "mdl/NodeTree.h"
#include "mdl/Polyhedron3.h"
#include "mdl/Transaction.h"
#include "mdl/UvCoordSystem.h"
#include "mdl/WorldNode.h"

#include "kd/flat_map.h"

#include "vm/bbox.h"
#include "vm/constants.h"
#include "vm/scalar.h"
#include "vm/vec.h"

#include <fmt/format.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <memory>
#include <queue>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

namespace tb::mdl
{
namespace
{

constexpr double AabbOverlapEpsilon = 1e-4;
constexpr double MinBrushVolume = 1e-4;

bool aabbStrictlyOverlaps(const vm::bbox3d& a, const vm::bbox3d& b)
{
  for (size_t k = 0u; k < 3u; ++k)
  {
    if (
      !(a.min[k] < b.max[k] - AabbOverlapEpsilon
        && b.min[k] < a.max[k] - AabbOverlapEpsilon))
    {
      return false;
    }
  }
  return true;
}

struct PendingBrushAddition
{
  Node* parent = nullptr;
  std::unique_ptr<BrushNode> node;
};

bool isEligibleBrushNode(const Map& map, const BrushNode* node)
{
  if (node == nullptr || node->parent() == nullptr)
  {
    return false;
  }
  if (!node->isDescendantOf(map.worldNode()))
  {
    return false;
  }

  const auto& editorContext = map.editorContext();
  return !node->locked() && editorContext.visible(*node)
         && editorContext.selectable(*node) && findOutermostClosedGroup(node) == nullptr;
}

std::vector<BrushNode*> filterAndDeduplicateBrushes(
  const Map& map,
  const std::vector<BrushNode*>& input,
  const std::unordered_set<const BrushNode*>* exclude = nullptr)
{
  auto result = std::vector<BrushNode*>{};
  result.reserve(input.size());
  auto seen = std::unordered_set<const BrushNode*>{};
  seen.reserve(input.size());

  for (auto* node : input)
  {
    if (!isEligibleBrushNode(map, node))
    {
      continue;
    }
    if (exclude != nullptr && exclude->contains(node))
    {
      continue;
    }
    if (seen.insert(node).second)
    {
      result.push_back(node);
    }
  }

  return result;
}

void copyExactFaceAttributesAndUv(BrushFace& dstFace, const BrushFace& srcFace)
{
  dstFace.copyAttributes(srcFace);
  if (const auto snapshot = srcFace.takeUvCoordSystemSnapshot())
  {
    dstFace.restoreUvCoordSystemSnapshot(*snapshot);
  }
  else
  {
    (void)dstFace.setUvAttributes(srcFace.uvAttributes());
  }
  if (srcFace.material() != nullptr)
  {
    dstFace.setMaterial(const_cast<gl::Material*>(srcFace.material()));
  }
}

void projectFallbackFaceAttributesAndUv(BrushFace& dstFace, const BrushFace& refFace)
{
  dstFace.setMaterialName(refFace.materialName());
  dstFace.setSurfaceAttributes(refFace.surfaceAttributes());
  dstFace.resetUvAxes();
  if (const auto snapshot = refFace.takeUvCoordSystemSnapshot())
  {
    dstFace.copyAttributes(refFace);
    dstFace.copyUvCoordSystemFromFace(
      *snapshot, refFace.uvAttributes(), refFace.boundary(), WrapStyle::Projection);
  }
  else if (dstFace.setUvAttributes(refFace.uvAttributes()).is_error())
  {
    dstFace.copyAttributes(refFace);
  }
  if (refFace.material() != nullptr)
  {
    dstFace.setMaterial(const_cast<gl::Material*>(refFace.material()));
  }
}

void preserveFaceAttributesFromSources(
  Brush& resultBrush, const std::vector<const Brush*>& sourceBrushes)
{
  auto validSources = std::vector<const Brush*>{};
  validSources.reserve(sourceBrushes.size());
  for (const auto* src : sourceBrushes)
  {
    if (src != nullptr && src->faceCount() > 0u)
    {
      validSources.push_back(src);
    }
  }
  if (validSources.empty())
  {
    return;
  }

  resultBrush.cloneFaceAttributesFrom(validSources);

  for (size_t i = 0u; i < resultBrush.faceCount(); ++i)
  {
    auto& dstFace = resultBrush.face(i);

    // 1. Exact boundary plane match across sources in priority order
    const BrushFace* exactMatch = nullptr;
    for (const auto* src : validSources)
    {
      if (const auto exactIdx = src->findFace(dstFace.boundary()))
      {
        exactMatch = &src->face(*exactIdx);
        break;
      }
    }
    if (exactMatch != nullptr)
    {
      copyExactFaceAttributesAndUv(dstFace, *exactMatch);
      continue;
    }

    // 2. Same-normal match across sources in priority order
    const BrushFace* sameNormalMatch = nullptr;
    for (const auto* src : validSources)
    {
      for (const auto& srcFace : src->faces())
      {
        if (vm::is_equal(
              srcFace.boundary().normal, dstFace.boundary().normal, vm::Cd::almost_zero()))
        {
          sameNormalMatch = &srcFace;
          break;
        }
      }
      if (sameNormalMatch != nullptr)
      {
        break;
      }
    }
    if (sameNormalMatch != nullptr)
    {
      copyExactFaceAttributesAndUv(dstFace, *sameNormalMatch);
      continue;
    }

    // 3. Projection fallback from the closest-normal face of the primary source
    const BrushFace* refFace = nullptr;
    double bestDot = -std::numeric_limits<double>::max();
    for (const auto& srcFace : validSources.front()->faces())
    {
      const double d = vm::dot(srcFace.boundary().normal, dstFace.boundary().normal);
      if (d > bestDot)
      {
        bestDot = d;
        refFace = &srcFace;
      }
    }
    if (refFace == nullptr)
    {
      refFace = &validSources.front()->face(0u);
    }
    projectFallbackFaceAttributesAndUv(dstFace, *refFace);
  }
}

std::vector<std::optional<HotspotFittedFaceRecord>> captureCombinedHotspotFits(
  const Map& map, const std::vector<BrushNode*>& brushes)
{
  auto combined = std::vector<std::optional<HotspotFittedFaceRecord>>{};
  for (const auto* brushNode : brushes)
  {
    auto fits = captureBrushHotspotFits(map, brushNode->brush());
    for (auto& rec : fits)
    {
      if (rec.has_value())
      {
        combined.push_back(std::move(rec));
      }
    }
  }
  return combined;
}

std::vector<Node*> commitPendingAdditions(
  Map& map, std::vector<PendingBrushAddition>& pending)
{
  if (pending.empty())
  {
    return {};
  }

  auto toAdd = kdl::flat_map<Node*, std::vector<Node*>>{};
  for (auto& item : pending)
  {
    if (item.parent != nullptr && item.node != nullptr)
    {
      toAdd[item.parent].push_back(item.node.release());
    }
  }

  return addNodes(map, toAdd);
}

BrushBooleanResult executeSubtract(
  Map& map,
  const std::vector<BrushNode*>& sources,
  const std::vector<BrushNode*>& targets,
  const BrushBooleanOptions& options)
{
  if (sources.empty())
  {
    return {false, 0u, 0u, "Select at least one cutter brush"};
  }

  const auto& worldBounds = map.worldBounds();
  const auto mapFormat = map.worldNode().mapFormat();
  const auto& materialName = map.currentMaterialName();

  auto pendingAdditions = std::vector<PendingBrushAddition>{};
  auto toRemove = std::vector<Node*>{};
  toRemove.reserve(targets.size() + (options.keepSource ? 0u : sources.size()));

  size_t modifiedTargetsCount = 0u;
  size_t skippedErrorCount = 0u;
  std::string lastErrorMsg;

  for (auto* targetNode : targets)
  {
    const auto& origBrush = targetNode->brush();
    const auto& origBounds = origBrush.bounds();

    const bool anySourceAabbOverlaps = std::ranges::any_of(sources, [&](const auto* src) {
      return aabbStrictlyOverlaps(src->brush().bounds(), origBounds);
    });
    if (!anySourceAabbOverlaps)
    {
      continue;
    }

    auto fragments = std::vector<Brush>{origBrush};
    bool targetModified = false;
    bool targetHadError = false;

    for (const auto* srcNode : sources)
    {
      const auto& cutter = srcNode->brush();
      if (!aabbStrictlyOverlaps(cutter.bounds(), origBounds))
      {
        continue;
      }

      auto nextFragments = std::vector<Brush>{};
      for (auto& frag : fragments)
      {
        if (
          !aabbStrictlyOverlaps(frag.bounds(), cutter.bounds())
          || !brushesVolumetricallyOverlap(frag, cutter, worldBounds))
        {
          nextFragments.push_back(std::move(frag));
          continue;
        }

        targetModified = true;
        auto subResults = frag.subtract(mapFormat, worldBounds, materialName, cutter);
        for (auto& res : subResults)
        {
          if (res.is_error())
          {
            targetHadError = true;
            lastErrorMsg = std::get<Error>(res.error()).msg;
            break;
          }

          auto piece = std::move(res).value();
          if (
            piece.faceCount() >= 4u && piece.vertexCount() >= 4u
            && brushVolume(piece) > MinBrushVolume)
          {
            nextFragments.push_back(std::move(piece));
          }
        }

        if (targetHadError)
        {
          break;
        }
      }

      if (targetHadError)
      {
        break;
      }

      fragments = std::move(nextFragments);
      if (fragments.empty())
      {
        break;
      }
    }

    if (targetHadError)
    {
      ++skippedErrorCount;
      continue;
    }

    if (!targetModified)
    {
      continue;
    }

    const auto beforeFits = captureBrushHotspotFits(map, origBrush);
    for (auto& frag : fragments)
    {
      preserveBrushAttributesAndScale(frag, origBrush);
      refitBrushHotspotFits(map, frag, beforeFits, true, true, false);
      pendingAdditions.push_back(
        PendingBrushAddition{targetNode->parent(), std::make_unique<BrushNode>(std::move(frag))});
    }

    toRemove.push_back(targetNode);
    ++modifiedTargetsCount;
  }

  if (modifiedTargetsCount == 0u)
  {
    if (skippedErrorCount > 0u)
    {
      return {
        false,
        0u,
        0u,
        fmt::format("Boolean subtract failed: {}", lastErrorMsg)};
    }
    return {false, 0u, 0u, "No overlapping brushes to subtract from"};
  }

  if (!options.keepSource)
  {
    for (auto* srcNode : sources)
    {
      toRemove.push_back(srcNode);
    }
  }

  const size_t expectedAdded = pendingAdditions.size();
  auto transaction = Transaction{map, "Boolean Subtract"};
  deselectAll(map);

  const auto added = commitPendingAdditions(map, pendingAdditions);
  if (added.size() != expectedAdded)
  {
    transaction.cancel();
    return {false, 0u, 0u, "Boolean subtract failed"};
  }

  removeNodes(map, toRemove);

  if (options.keepSource)
  {
    auto sourcesAsNodes = std::vector<Node*>{sources.begin(), sources.end()};
    selectNodes(map, sourcesAsNodes);
  }
  else if (!added.empty())
  {
    selectNodes(map, added);
  }

  if (!transaction.commit())
  {
    return {false, 0u, 0u, "Boolean subtract failed"};
  }

  const auto message = fmt::format(
    "Subtracted from {} brush{} ({} fragment{} created)",
    modifiedTargetsCount,
    modifiedTargetsCount == 1u ? "" : "es",
    added.size(),
    added.size() == 1u ? "" : "s");
  return {true, modifiedTargetsCount, added.size(), message};
}

BrushBooleanResult executeUnion(
  Map& map,
  const std::vector<BrushNode*>& sources,
  const std::vector<BrushNode*>& targets,
  const BrushBooleanOptions& options)
{
  auto operands = std::vector<BrushNode*>{};
  operands.reserve(sources.size() + targets.size());
  operands.insert(operands.end(), sources.begin(), sources.end());
  operands.insert(operands.end(), targets.begin(), targets.end());

  if (operands.size() < 2u)
  {
    return {false, 0u, 0u, "Select at least two brushes for union"};
  }

  const auto& worldBounds = map.worldBounds();
  const auto mapFormat = map.worldNode().mapFormat();
  const auto& materialName = map.currentMaterialName();
  const auto& faceAttribsConfig = map.gameInfo().gameConfig.faceAttribsConfig;

  auto components = std::vector<std::vector<BrushNode*>>{};
  if (options.convexHullUnion)
  {
    components.push_back(operands);
  }
  else
  {
    const size_t n = operands.size();
    auto operandBounds = std::vector<vm::bbox3d>{};
    operandBounds.reserve(n);
    for (const auto* opNode : operands)
    {
      operandBounds.push_back(opNode->brush().bounds());
    }

    auto operandIndex = std::unordered_map<const Node*, size_t>{};
    const bool useSpatialIndex = n > 32u;
    if (useSpatialIndex)
    {
      operandIndex.reserve(n);
      for (size_t i = 0u; i < n; ++i)
      {
        operandIndex.emplace(operands[i], i);
      }
    }

    auto visited = std::vector<bool>(n, false);

    for (size_t i = 0u; i < n; ++i)
    {
      if (visited[i])
      {
        continue;
      }

      auto comp = std::vector<BrushNode*>{};
      auto q = std::queue<size_t>{};
      visited[i] = true;
      q.push(i);

      while (!q.empty())
      {
        const size_t u = q.front();
        q.pop();
        comp.push_back(operands[u]);

        if (useSpatialIndex)
        {
          const auto nearby = map.worldNode().nodeTree().find_intersectors(operandBounds[u]);
          for (const auto* cand : nearby)
          {
            const auto it = operandIndex.find(cand);
            if (it == operandIndex.end())
            {
              continue;
            }
            const size_t v = it->second;
            if (
              !visited[v] && aabbStrictlyOverlaps(operandBounds[u], operandBounds[v])
              && brushesVolumetricallyOverlap(
                operands[u]->brush(), operands[v]->brush(), worldBounds))
            {
              visited[v] = true;
              q.push(v);
            }
          }
        }
        else
        {
          for (size_t v = 0u; v < n; ++v)
          {
            if (
              !visited[v] && aabbStrictlyOverlaps(operandBounds[u], operandBounds[v])
              && brushesVolumetricallyOverlap(
                operands[u]->brush(), operands[v]->brush(), worldBounds))
            {
              visited[v] = true;
              q.push(v);
            }
          }
        }
      }

      if (comp.size() >= 2u)
      {
        components.push_back(std::move(comp));
      }
    }

    if (components.empty())
    {
      return {
        false,
        0u,
        0u,
        "Selected brushes do not overlap - check Convex Hull Merge to merge "
        "touching/disjoint brushes"};
    }
  }

  auto pendingAdditions = std::vector<PendingBrushAddition>{};
  auto toRemove = std::vector<Node*>{};

  for (const auto& component : components)
  {
    auto brushPtrs = std::vector<const Brush*>{};
    brushPtrs.reserve(component.size());
    for (const auto* node : component)
    {
      brushPtrs.push_back(&node->brush());
    }

    auto* firstParent = component.front()->parent();
    const bool allSameParent = std::ranges::all_of(
      component, [&](const auto* node) { return node->parent() == firstParent; });
    const bool allowConvexCollapse = options.convexHullUnion || allSameParent;

    auto unionResult = computeBrushUnionPieces(
      brushPtrs,
      mapFormat,
      worldBounds,
      materialName,
      faceAttribsConfig.defaultUvAttributes,
      faceAttribsConfig.defaultSurfaceAttributes,
      options.convexHullUnion,
      allowConvexCollapse);

    if (unionResult.is_error())
    {
      return {false, 0u, 0u, std::get<Error>(unionResult.error()).msg};
    }

    auto resultPieces = std::move(unionResult).value();
    if (resultPieces.empty())
    {
      return {false, 0u, 0u, "Boolean union produced no valid brushes"};
    }

    auto combinedBeforeFits = std::vector<std::optional<HotspotFittedFaceRecord>>{};
    bool capturedCombined = false;
    auto perOperandBeforeFits =
      std::vector<std::vector<std::optional<HotspotFittedFaceRecord>>>(component.size());
    auto capturedPerOperand = std::vector<bool>(component.size(), false);

    for (auto& piece : resultPieces)
    {
      Node* targetParent = firstParent;
      if (piece.mergedAll)
      {
        if (!capturedCombined)
        {
          combinedBeforeFits = captureCombinedHotspotFits(map, component);
          capturedCombined = true;
        }
        if (!combinedBeforeFits.empty())
        {
          refitBrushHotspotFits(map, piece.brush, combinedBeforeFits, true, true, false);
        }
      }
      else
      {
        const size_t idx =
          piece.sourceIndex < component.size() ? piece.sourceIndex : 0u;
        targetParent = component[idx]->parent();
        if (!capturedPerOperand[idx])
        {
          perOperandBeforeFits[idx] =
            captureBrushHotspotFits(map, component[idx]->brush());
          capturedPerOperand[idx] = true;
        }
        if (!perOperandBeforeFits[idx].empty())
        {
          refitBrushHotspotFits(
            map, piece.brush, perOperandBeforeFits[idx], true, true, false);
        }
      }

      pendingAdditions.push_back(PendingBrushAddition{
        targetParent, std::make_unique<BrushNode>(std::move(piece.brush))});
    }

    for (auto* node : component)
    {
      toRemove.push_back(node);
    }
  }

  const size_t expectedAdded = pendingAdditions.size();
  auto transaction = Transaction{map, "Boolean Union"};
  deselectAll(map);

  const auto added = commitPendingAdditions(map, pendingAdditions);
  if (added.size() != expectedAdded)
  {
    transaction.cancel();
    return {false, 0u, 0u, "Boolean union failed"};
  }

  removeNodes(map, toRemove);
  selectNodes(map, added);

  if (!transaction.commit())
  {
    return {false, 0u, 0u, "Boolean union failed"};
  }

  const auto message = fmt::format(
    "Unioned {} brushes into {} brush{}",
    toRemove.size(),
    added.size(),
    added.size() == 1u ? "" : "es");
  return {true, toRemove.size(), added.size(), message};
}

BrushBooleanResult executeIntersect(
  Map& map,
  const std::vector<BrushNode*>& sources,
  const std::vector<BrushNode*>& targets,
  const BrushBooleanOptions& options)
{
  const auto& worldBounds = map.worldBounds();
  const auto mapFormat = map.worldNode().mapFormat();
  const auto& materialName = map.currentMaterialName();

  auto pendingAdditions = std::vector<PendingBrushAddition>{};
  auto involvedOperands = std::vector<Node*>{};

  if (!targets.empty())
  {
    if (sources.empty())
    {
      return {false, 0u, 0u, "Select at least one brush to intersect"};
    }

    auto involvedSet = std::unordered_set<Node*>{};
    for (auto* targetNode : targets)
    {
      auto acceptedForTarget = std::vector<Brush>{};

      for (auto* srcNode : sources)
      {
        if (!aabbStrictlyOverlaps(srcNode->brush().bounds(), targetNode->brush().bounds()))
        {
          continue;
        }

        auto overlap =
          computeBrushOverlap(srcNode->brush(), targetNode->brush(), worldBounds);
        if (!overlap)
        {
          continue;
        }

        // Deduplicate against previously accepted overlaps for this target when multiple
        // sources overlap each other inside the same target.
        auto frags = std::vector<Brush>{std::move(*overlap)};
        for (const auto& prev : acceptedForTarget)
        {
          auto nextFrags = std::vector<Brush>{};
          for (auto& f : frags)
          {
            if (
              !aabbStrictlyOverlaps(f.bounds(), prev.bounds())
              || !brushesVolumetricallyOverlap(f, prev, worldBounds))
            {
              nextFrags.push_back(std::move(f));
              continue;
            }

            auto subResults = f.subtract(mapFormat, worldBounds, materialName, prev);
            for (auto& res : subResults)
            {
              if (res.is_error())
              {
                return {false, 0u, 0u, std::get<Error>(res.error()).msg};
              }
              auto piece = std::move(res).value();
              if (
                piece.faceCount() >= 4u && piece.vertexCount() >= 4u
                && brushVolume(piece) > MinBrushVolume)
              {
                nextFrags.push_back(std::move(piece));
              }
            }
          }
          frags = std::move(nextFrags);
          if (frags.empty())
          {
            break;
          }
        }

        const auto combinedBeforeFits =
          captureCombinedHotspotFits(map, std::vector<BrushNode*>{targetNode, srcNode});
        for (auto& piece : frags)
        {
          preserveFaceAttributesFromSources(
            piece, std::vector<const Brush*>{&targetNode->brush(), &srcNode->brush()});
          if (!combinedBeforeFits.empty())
          {
            refitBrushHotspotFits(map, piece, combinedBeforeFits, true, false, false);
          }
          acceptedForTarget.push_back(std::move(piece));
        }

        if (involvedSet.insert(targetNode).second)
        {
          involvedOperands.push_back(targetNode);
        }
        if (involvedSet.insert(srcNode).second)
        {
          involvedOperands.push_back(srcNode);
        }
      }

      for (auto& brush : acceptedForTarget)
      {
        pendingAdditions.push_back(PendingBrushAddition{
          targetNode->parent(), std::make_unique<BrushNode>(std::move(brush))});
      }
    }

    if (pendingAdditions.empty())
    {
      return {false, 0u, 0u, "Brushes do not overlap"};
    }
  }
  else
  {
    if (sources.size() < 2u)
    {
      return {false, 0u, 0u, "Select at least two brushes to intersect"};
    }

    auto current = sources.front()->brush();
    bool valid = true;
    for (size_t i = 1u; i < sources.size(); ++i)
    {
      auto next = computeBrushOverlap(current, sources[i]->brush(), worldBounds);
      if (!next)
      {
        valid = false;
        break;
      }
      current = std::move(*next);
    }

    if (!valid || brushVolume(current) <= MinBrushVolume)
    {
      return {false, 0u, 0u, "Brushes do not overlap"};
    }

    auto sourceBrushPtrs = std::vector<const Brush*>{};
    sourceBrushPtrs.reserve(sources.size());
    for (auto* srcNode : sources)
    {
      sourceBrushPtrs.push_back(&srcNode->brush());
      involvedOperands.push_back(srcNode);
    }

    preserveFaceAttributesFromSources(current, sourceBrushPtrs);

    const auto combinedBeforeFits = captureCombinedHotspotFits(map, sources);
    if (!combinedBeforeFits.empty())
    {
      refitBrushHotspotFits(map, current, combinedBeforeFits, true, false, false);
    }

    // Preserve brush entity / group / layer parent of the first source brush
    auto* parentNode = sources.front()->parent();
    pendingAdditions.push_back(
      PendingBrushAddition{parentNode, std::make_unique<BrushNode>(std::move(current))});
  }

  const size_t expectedAdded = pendingAdditions.size();
  auto transaction = Transaction{map, "Boolean Intersect"};
  deselectAll(map);

  const auto added = commitPendingAdditions(map, pendingAdditions);
  if (added.size() != expectedAdded)
  {
    transaction.cancel();
    return {false, 0u, 0u, "Boolean intersect failed"};
  }

  size_t modifiedCount = 0u;
  if (!options.keepSource)
  {
    removeNodes(map, involvedOperands);
    modifiedCount = involvedOperands.size();
  }

  selectNodes(map, added);

  if (!transaction.commit())
  {
    return {false, 0u, 0u, "Boolean intersect failed"};
  }

  const auto message = fmt::format(
    "Created {} intersection brush{}", added.size(), added.size() == 1u ? "" : "es");
  return {true, modifiedCount, added.size(), message};
}

} // namespace

void preserveBrushAttributesAndScale(
  Brush& fragBrush, const Brush& origBrush, const BrushFace* primaryRefFace)
{
  fragBrush.cloneFaceAttributesFrom(origBrush);
  if (origBrush.faceCount() == 0u)
  {
    return;
  }

  for (size_t i = 0u; i < fragBrush.faceCount(); ++i)
  {
    auto& fragFace = fragBrush.face(i);

    if (const auto exactIdx = origBrush.findFace(fragFace.boundary()))
    {
      copyExactFaceAttributesAndUv(fragFace, origBrush.face(*exactIdx));
      continue;
    }

    const BrushFace* sameNormalFace = nullptr;
    for (const auto& origFace : origBrush.faces())
    {
      if (vm::is_equal(
            origFace.boundary().normal, fragFace.boundary().normal, vm::Cd::almost_zero()))
      {
        sameNormalFace = &origFace;
        break;
      }
    }

    if (sameNormalFace != nullptr)
    {
      copyExactFaceAttributesAndUv(fragFace, *sameNormalFace);
      continue;
    }

    const BrushFace* refFace = primaryRefFace;
    if (refFace == nullptr)
    {
      double bestDot = -std::numeric_limits<double>::max();
      for (const auto& origFace : origBrush.faces())
      {
        const double d = vm::dot(origFace.boundary().normal, fragFace.boundary().normal);
        if (d > bestDot)
        {
          bestDot = d;
          refFace = &origFace;
        }
      }
      if (refFace == nullptr)
      {
        refFace = &origBrush.face(0u);
      }
    }

    projectFallbackFaceAttributesAndUv(fragFace, *refFace);
  }
}

double brushVolume(const Brush& brush)
{
  if (brush.faceCount() < 4u || brush.vertexCount() < 4u)
  {
    return 0.0;
  }

  const auto origin = brush.bounds().center();
  double sixTimes = 0.0;
  for (const auto& face : brush.faces())
  {
    const auto polygon = face.vertexPositions();
    if (polygon.size() < 3u)
    {
      continue;
    }
    for (size_t i = 1u; i + 1u < polygon.size(); ++i)
    {
      sixTimes += vm::dot(
        polygon[0u] - origin, vm::cross(polygon[i] - origin, polygon[i + 1u] - origin));
    }
  }

  return std::abs(sixTimes) / 6.0;
}

std::optional<Brush> computeBrushOverlap(
  const Brush& a, const Brush& b, const vm::bbox3d& worldBounds)
{
  if (!aabbStrictlyOverlaps(a.bounds(), b.bounds()))
  {
    return std::nullopt;
  }

  auto inter = a;
  const auto res = inter.intersect(worldBounds, b);
  if (
    res.is_success() && inter.faceCount() >= 4u && inter.vertexCount() >= 4u
    && brushVolume(inter) > MinBrushVolume)
  {
    return inter;
  }

  return std::nullopt;
}

bool brushesVolumetricallyOverlap(
  const Brush& a, const Brush& b, const vm::bbox3d& worldBounds)
{
  return computeBrushOverlap(a, b, worldBounds).has_value();
}

std::vector<BrushNode*> findOverlappingBrushes(
  const Map& map, const std::vector<BrushNode*>& sources)
{
  const auto eligibleSources = filterAndDeduplicateBrushes(map, sources);
  if (eligibleSources.empty())
  {
    return {};
  }

  auto sourceSet = std::unordered_set<const BrushNode*>{
    eligibleSources.begin(), eligibleSources.end()};

  auto combinedBounds = eligibleSources.front()->logicalBounds();
  for (size_t i = 1u; i < eligibleSources.size(); ++i)
  {
    combinedBounds = vm::merge(combinedBounds, eligibleSources[i]->logicalBounds());
  }

  const auto candidates = map.worldNode().nodeTree().find_intersectors(combinedBounds);
  const auto& worldBounds = map.worldBounds();

  auto result = std::vector<BrushNode*>{};
  auto seen = std::unordered_set<const BrushNode*>{};
  for (auto* node : candidates)
  {
    auto* brushNode = dynamic_cast<BrushNode*>(node);
    if (
      brushNode == nullptr || sourceSet.contains(brushNode)
      || !seen.insert(brushNode).second)
    {
      continue;
    }

    if (!isEligibleBrushNode(map, brushNode))
    {
      continue;
    }

    const bool overlapsAny = std::ranges::any_of(eligibleSources, [&](const auto* src) {
      return brushesVolumetricallyOverlap(src->brush(), brushNode->brush(), worldBounds);
    });
    if (overlapsAny)
    {
      result.push_back(brushNode);
    }
  }

  return result;
}

Result<std::vector<UnionBrushPiece>> computeBrushUnionPieces(
  const std::vector<const Brush*>& operands,
  const MapFormat mapFormat,
  const vm::bbox3d& worldBounds,
  const std::string& materialName,
  const UvAttributes& defaultUvAttribs,
  const SurfaceAttributes& defaultSurfaceAttribs,
  const bool convexHullMode,
  const bool allowConvexCollapse)
{
  auto validOperands = std::vector<const Brush*>{};
  auto validSourceIndices = std::vector<size_t>{};
  validOperands.reserve(operands.size());
  validSourceIndices.reserve(operands.size());
  for (size_t i = 0u; i < operands.size(); ++i)
  {
    const auto* operand = operands[i];
    if (operand != nullptr && operand->faceCount() >= 4u && operand->vertexCount() >= 4u)
    {
      validOperands.push_back(operand);
      validSourceIndices.push_back(i);
    }
  }

  if (validOperands.size() < 2u)
  {
    return Error{"Need at least two brushes for union"};
  }

  if (convexHullMode || allowConvexCollapse)
  {
    auto points = std::vector<vm::vec3d>{};
    for (const auto* operand : validOperands)
    {
      for (const auto* vertex : operand->vertices())
      {
        points.push_back(vertex->position());
      }
    }

    auto hullPoly = Polyhedron3{std::move(points)};
    if (!hullPoly.polyhedron() || !hullPoly.closed())
    {
      return Error{"Could not construct convex hull for union"};
    }

    const auto builder = BrushBuilder{
      mapFormat, worldBounds, defaultUvAttribs, defaultSurfaceAttribs};
    auto hullResult = builder.createBrush(hullPoly, materialName);

    if (hullResult.is_error())
    {
      if (convexHullMode)
      {
        return std::get<Error>(hullResult.error());
      }
    }
    else
    {
      auto hullBrush = std::move(hullResult).value();
      if (convexHullMode)
      {
        preserveFaceAttributesFromSources(hullBrush, validOperands);
        auto out = std::vector<UnionBrushPiece>{};
        out.push_back(
          UnionBrushPiece{std::move(hullBrush), validSourceIndices.front(), true});
        return out;
      }

      // Exact convexity test: union is convex iff H \ (U B_i) is empty and error-free.
      // Any subtraction error is treated conservatively as non-convex so concave cavities
      // are never silently filled in.
      auto residuals =
        hullBrush.subtract(mapFormat, worldBounds, materialName, validOperands);
      bool hasResidualVolume = false;
      for (const auto& res : residuals)
      {
        if (res.is_error())
        {
          hasResidualVolume = true;
          break;
        }
        const auto& piece = res.value();
        if (
          piece.faceCount() >= 4u && piece.vertexCount() >= 4u
          && brushVolume(piece) > MinBrushVolume)
        {
          hasResidualVolume = true;
          break;
        }
      }

      if (!hasResidualVolume)
      {
        preserveFaceAttributesFromSources(hullBrush, validOperands);
        auto out = std::vector<UnionBrushPiece>{};
        out.push_back(
          UnionBrushPiece{std::move(hullBrush), validSourceIndices.front(), true});
        return out;
      }
    }
  }

  // Concave (or mixed-parent) union: keep B_0 intact and successively carve overlaps out
  // of B_k, tracking each fragment's originating operand index.
  auto accepted = std::vector<UnionBrushPiece>{};
  accepted.reserve(validOperands.size());
  accepted.push_back(
    UnionBrushPiece{*validOperands.front(), validSourceIndices.front(), false});

  for (size_t k = 1u; k < validOperands.size(); ++k)
  {
    const auto& bk = *validOperands[k];
    auto frags = std::vector<Brush>{bk};

    for (const auto& acc : accepted)
    {
      auto nextFrags = std::vector<Brush>{};
      for (auto& f : frags)
      {
        if (
          !aabbStrictlyOverlaps(f.bounds(), acc.brush.bounds())
          || !brushesVolumetricallyOverlap(f, acc.brush, worldBounds))
        {
          nextFrags.push_back(std::move(f));
          continue;
        }

        auto subResults = f.subtract(mapFormat, worldBounds, materialName, acc.brush);
        for (auto& res : subResults)
        {
          if (res.is_error())
          {
            return std::get<Error>(res.error());
          }
          auto piece = std::move(res).value();
          if (
            piece.faceCount() >= 4u && piece.vertexCount() >= 4u
            && brushVolume(piece) > MinBrushVolume)
          {
            nextFrags.push_back(std::move(piece));
          }
        }
      }

      frags = std::move(nextFrags);
      if (frags.empty())
      {
        break;
      }
    }

    for (auto& f : frags)
    {
      preserveBrushAttributesAndScale(f, bk);
      accepted.push_back(UnionBrushPiece{std::move(f), validSourceIndices[k], false});
    }
  }

  return accepted;
}

Result<std::vector<Brush>> computeBrushUnion(
  const std::vector<const Brush*>& operands,
  const MapFormat mapFormat,
  const vm::bbox3d& worldBounds,
  const std::string& materialName,
  const UvAttributes& defaultUvAttribs,
  const SurfaceAttributes& defaultSurfaceAttribs,
  const bool convexHullMode)
{
  auto piecesResult = computeBrushUnionPieces(
    operands,
    mapFormat,
    worldBounds,
    materialName,
    defaultUvAttribs,
    defaultSurfaceAttribs,
    convexHullMode,
    true);
  if (piecesResult.is_error())
  {
    return std::get<Error>(piecesResult.error());
  }

  auto pieces = std::move(piecesResult).value();
  auto brushes = std::vector<Brush>{};
  brushes.reserve(pieces.size());
  for (auto& piece : pieces)
  {
    brushes.push_back(std::move(piece.brush));
  }
  return brushes;
}

BrushBooleanResult executeBrushBoolean(
  Map& map,
  const BrushBooleanOp op,
  const std::vector<BrushNode*>& sources,
  const std::vector<BrushNode*>& targets,
  const BrushBooleanOptions& options)
{
  const auto eligibleSources = filterAndDeduplicateBrushes(map, sources);
  const auto sourceSet = std::unordered_set<const BrushNode*>{
    eligibleSources.begin(), eligibleSources.end()};
  const auto eligibleTargets = filterAndDeduplicateBrushes(map, targets, &sourceSet);

  switch (op)
  {
  case BrushBooleanOp::Subtract:
    return executeSubtract(map, eligibleSources, eligibleTargets, options);
  case BrushBooleanOp::Union:
    return executeUnion(map, eligibleSources, eligibleTargets, options);
  case BrushBooleanOp::Intersect:
    return executeIntersect(map, eligibleSources, eligibleTargets, options);
  }

  return {false, 0u, 0u, "Unknown boolean operation"};
}

} // namespace tb::mdl
