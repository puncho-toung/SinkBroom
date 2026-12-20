/*
 Copyright (C) 2025 Kristian Duske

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

#include "mdl/Map_Geometry.h"

#include "base/Logger.h"
#include "gl/Material.h"
#include "mdl/AddRemoveNodesCommand.h"
#include "mdl/ApplyAndSwap.h"
#include "mdl/Brush.h"
#include "mdl/BrushBuilder.h"
#include "mdl/BrushFace.h"
#include "mdl/BrushGeometry.h"
#include "mdl/BrushNode.h"
#include "mdl/BrushSnap.h"
#include "mdl/BrushVertexIndex.h"
#include "mdl/CompactBrushState.h"
#include "mdl/BrushVertexCommands.h"
#include "mdl/EditorContext.h"
#include "mdl/EntityNode.h"
#include "mdl/GameConfig.h"
#include "mdl/GameInfo.h"
#include "mdl/Grid.h"
#include "mdl/GroupNode.h"
#include "mdl/HotspotFitter.h"
#include "mdl/HotspotLibrary.h"
#include "mdl/LayerNode.h"
#include "mdl/LinkedGroupUtils.h"
#include "mdl/Map.h"
#include "mdl/Map_Groups.h"
#include "mdl/Map_Hotspots.h"
#include "mdl/Map_Nodes.h"
#include "mdl/Map_Selection.h"
#include "mdl/ModelUtils.h"
#include "mdl/Node.h"
#include "mdl/NodeHandles.h"
#include "mdl/ParallelUvCoordSystem.h"
#include "mdl/PatchGeometryOps.h"
#include "mdl/PatchNode.h"
#include "mdl/Polyhedron3.h"
#include "mdl/SetLinkIdsCommand.h"
#include "mdl/SwapNodeContentsCommand.h"
#include "mdl/Transaction.h"
#include "mdl/WorldNode.h"

#include "kd/flat_map.h"
#include "kd/overload.h"
#include "kd/ranges/as_rvalue_view.h"
#include "kd/ranges/to.h"
#include "kd/reflection_impl.h"
#include "kd/result_fold.h"
#include "kd/string_format.h"
#include "kd/task_manager.h"
#include "kd/vector_utils.h"

#include "vm/constants.h"
#include "vm/mat_ext.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <ranges>
#include <set>
#include <string>
#include <variant>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace tb::mdl
{

bool csgConvexMerge(Map& map)
{
  const bool patchNodesSelected =
    map.selection().hasOnlyPatches() && map.selection().patches.size() > 1u;
  const bool patchFacesSelected =
    !map.selection().hasNodes() && map.selection().brushFaces.empty()
    && map.selection().patchFaces.size() > 1u;
  if (patchNodesSelected || patchFacesSelected)
  {
    const auto sourceNodes =
      patchNodesSelected ? map.selection().patches : map.selection().patchFaces;
    auto sourcePatches = std::vector<const BezierPatch*>{};
    sourcePatches.reserve(sourceNodes.size());
    for (const auto* patchNode : sourceNodes)
    {
      sourcePatches.push_back(&patchNode->patch());
    }

    auto mergedClusters = mergePatches(sourcePatches);
    if (mergedClusters.size() >= sourceNodes.size())
    {
      map.logger().warn()
        << "Could not merge patches: selected patches do not share a compatible "
           "boundary edge.";
      return false;
    }

    auto nodesToAdd = kdl::flat_map<Node*, std::vector<Node*>>{};
    auto nodesToRemove = std::vector<Node*>{};
    auto keptNodes = std::vector<PatchNode*>{};
    size_t expectedAdded = 0u;

    for (auto& cluster : mergedClusters)
    {
      if (cluster.sourceIndices.size() <= 1u)
      {
        keptNodes.push_back(sourceNodes[cluster.sourceIndices.front()]);
        continue;
      }

      auto* parentNode = sourceNodes[cluster.sourceIndices.front()]->parent();
      auto* mergedNode = new PatchNode{std::move(cluster.patch)};
      nodesToAdd[parentNode].push_back(mergedNode);
      ++expectedAdded;

      for (const auto idx : cluster.sourceIndices)
      {
        nodesToRemove.push_back(sourceNodes[idx]);
      }
    }

    auto transaction = Transaction{map, "Merge Patches"};
    deselectAll(map);
    const auto addedNodes = addNodes(map, nodesToAdd);
    if (addedNodes.size() != expectedAdded)
    {
      transaction.cancel();
      return false;
    }
    removeNodes(map, nodesToRemove);

    if (patchFacesSelected)
    {
      auto facesToSelect = keptNodes;
      for (auto* node : addedNodes)
      {
        if (auto* patchNode = dynamic_cast<PatchNode*>(node))
        {
          facesToSelect.push_back(patchNode);
        }
      }
      selectPatchFaces(map, facesToSelect);
    }
    else
    {
      auto selectionNodes = addedNodes;
      for (auto* kept : keptNodes)
      {
        selectionNodes.push_back(kept);
      }
      selectNodes(map, selectionNodes);
    }
    return transaction.commit();
  }

  if (!map.selection().hasBrushFaces() && !map.selection().hasOnlyBrushes())
  {
    return false;
  }

  auto points = std::vector<vm::vec3d>{};

  if (map.selection().hasBrushFaces())
  {
    for (const auto& handle : map.selection().brushFaces)
    {
      for (const auto* vertex : handle.face().vertices())
      {
        points.push_back(vertex->position());
      }
    }
  }
  else if (map.selection().hasOnlyBrushes())
  {
    for (const auto* brushNode : map.selection().brushes)
    {
      for (const auto* vertex : brushNode->brush().vertices())
      {
        points.push_back(vertex->position());
      }
    }
  }

  auto polyhedron = Polyhedron3{std::move(points)};
  if (!polyhedron.polyhedron() || !polyhedron.closed())
  {
    return false;
  }

  const auto builder = BrushBuilder{
    map.worldNode().mapFormat(),
    map.worldBounds(),
    map.gameInfo().gameConfig.faceAttribsConfig.defaultUvAttributes,
    map.gameInfo().gameConfig.faceAttribsConfig.defaultSurfaceAttributes};
  return builder.createBrush(polyhedron, map.currentMaterialName())
         | kdl::transform([&](auto b) {
             b.cloneFaceAttributesFrom(
               map.selection().brushes | std::views::transform([](const auto* brushNode) {
                 return &brushNode->brush();
               })
               | kdl::ranges::to<std::vector>());

             // The nodelist is either empty or contains only brushes.
             const auto toRemove = map.selection().nodes;

             // We could be merging brushes that have different parents; use the parent
             // of the first brush.
             auto& parentNode = !map.selection().brushes.empty()
                                  ? *map.selection().brushes.front()->parent()
                                : !map.selection().brushFaces.empty()
                                  ? *map.selection().brushFaces.front().node()->parent()
                                  : parentForNodes(map);

             auto* brushNode = new BrushNode{std::move(b)};

             auto transaction = Transaction{map, "CSG Convex Merge"};
             deselectAll(map);
             if (addNodes(map, {{&parentNode, {brushNode}}}).empty())
             {
               transaction.cancel();
               return;
             }
             removeNodes(map, toRemove);
             selectNodes(map, {brushNode});
             transaction.commit();
           })
         | kdl::if_error(
           [&](auto e) { map.logger().error() << "Could not create brush: " << e.msg; })
         | kdl::is_success();
}

bool csgSubtract(Map& map)
{
  const auto subtrahendNodes = std::vector<BrushNode*>{map.selection().brushes};
  if (subtrahendNodes.empty())
  {
    return false;
  }

  auto transaction = Transaction{map, "CSG Subtract"};
  // Select touching, but don't delete the subtrahends yet
  selectTouchingNodes(map, false);

  const auto minuendNodes = std::vector<BrushNode*>{map.selection().brushes};
  const auto subtrahends = subtrahendNodes
                           | std::views::transform([](const auto* subtrahendNode) {
                               return &subtrahendNode->brush();
                             })
                           | kdl::ranges::to<std::vector>();

  auto toAdd = kdl::flat_map<Node*, std::vector<Node*>>{};
  auto toRemove =
    std::vector<Node*>{std::begin(subtrahendNodes), std::end(subtrahendNodes)};

  return minuendNodes | std::views::transform([&](auto* minuendNode) {
           const auto& minuend = minuendNode->brush();
           const auto beforeFits = captureBrushHotspotFits(map, minuend);
           auto currentSubtractionResults = minuend.subtract(
             map.worldNode().mapFormat(),
             map.worldBounds(),
             map.currentMaterialName(),
             subtrahends);

           return currentSubtractionResults
                  | std::views::filter([](const auto r) { return r | kdl::is_success(); })
                  | kdl::views::as_rvalue | kdl::fold
                  | kdl::transform([&](auto currentBrushes) {
                      if (!currentBrushes.empty())
                      {
                        auto resultNodes = currentBrushes | kdl::views::as_rvalue
                                           | std::views::transform([&](auto b) {
                                               refitBrushHotspotFits(
                                                 map, b, beforeFits, true, true, false);
                                               return new BrushNode{std::move(b)};
                                             })
                                           | kdl::ranges::to<std::vector>();
                        auto& toAddForParent = toAdd[minuendNode->parent()];
                        kdl::vec_append(toAddForParent, std::move(resultNodes));
                      }

                      toRemove.push_back(minuendNode);
                    });
         })
         | kdl::fold | kdl::transform([&]() {
             deselectAll(map);
             const auto added = addNodes(map, toAdd);
             removeNodes(map, toRemove);
             selectNodes(map, added);

             return transaction.commit();
           })
         | kdl::transform_error([&](const auto& e) {
             map.logger().error() << "Could not subtract brushes: " << e;
             transaction.cancel();
             return false;
           })
         | kdl::value();
}

bool csgIntersect(Map& map)
{
  const auto brushes = map.selection().brushes;
  if (brushes.size() < 2u)
  {
    return false;
  }

  auto intersection = brushes.front()->brush();
  auto combinedBeforeFits = std::vector<std::optional<HotspotFittedFaceRecord>>{};
  for (const auto* brushNode : brushes)
  {
    auto fits = captureBrushHotspotFits(map, brushNode->brush());
    for (auto& rec : fits)
    {
      if (rec.has_value() && rec->fitted)
      {
        combinedBeforeFits.push_back(std::move(rec));
      }
    }
  }

  bool valid = true;
  for (auto it = std::next(std::begin(brushes)), end = std::end(brushes);
       it != end && valid;
       ++it)
  {
    auto* brushNode = *it;
    const auto& brush = brushNode->brush();
    valid = intersection.intersect(map.worldBounds(), brush) | kdl::if_error([&](auto e) {
              map.logger().error() << "Could not intersect brushes: " << e.msg;
            })
            | kdl::is_success();
  }

  const auto toRemove = std::vector<Node*>{std::begin(brushes), std::end(brushes)};

  auto transaction = Transaction{map, "CSG Intersect"};
  deselectNodes(map, toRemove);

  if (valid)
  {
    if (!combinedBeforeFits.empty())
    {
      refitBrushHotspotFits(map, intersection, combinedBeforeFits, true, false, false);
    }
    auto* intersectionNode = new BrushNode{std::move(intersection)};
    if (addNodes(map, {{&parentForNodes(map, toRemove), {intersectionNode}}}).empty())
    {
      transaction.cancel();
      return false;
    }
    removeNodes(map, toRemove);
    selectNodes(map, {intersectionNode});
  }
  else
  {
    removeNodes(map, toRemove);
  }

  return transaction.commit();
}

bool csgHollow(Map& map)
{
  const auto brushNodes = map.selection().brushes;
  if (brushNodes.empty())
  {
    return false;
  }

  bool didHollowAnything = false;
  auto toAdd = kdl::flat_map<Node*, std::vector<Node*>>{};
  auto toRemove = std::vector<Node*>{};

  for (auto* brushNode : brushNodes)
  {
    const auto& originalBrush = brushNode->brush();
    const auto beforeFits = captureBrushHotspotFits(map, originalBrush);

    auto shrunkenBrush = originalBrush;
    shrunkenBrush.expand(map.worldBounds(), -double(map.grid().actualSize()), true)
      | kdl::and_then([&]() {
          didHollowAnything = true;

          return originalBrush.subtract(
                   map.worldNode().mapFormat(),
                   map.worldBounds(),
                   map.currentMaterialName(),
                   shrunkenBrush)
                 | kdl::fold | kdl::transform([&](auto fragments) {
                     auto fragmentNodes =
                       fragments | kdl::views::as_rvalue
                       | std::views::transform([&](auto&& b) {
                           refitBrushHotspotFits(map, b, beforeFits, true, true, false);
                           return new BrushNode{std::forward<decltype(b)>(b)};
                         })
                       | kdl::ranges::to<std::vector>();

                     auto& toAddForParent = toAdd[brushNode->parent()];
                     kdl::vec_append(toAddForParent, fragmentNodes);
                     toRemove.push_back(brushNode);
                   });
        })
      | kdl::transform_error(
        [&](const auto& e) { map.logger().error() << "Could not hollow brush: " << e; });
  }

  if (!didHollowAnything)
  {
    return false;
  }

  auto transaction = Transaction{map, "CSG Hollow"};
  deselectAll(map);
  const auto added = addNodes(map, toAdd);
  if (added.empty())
  {
    transaction.cancel();
    return false;
  }
  removeNodes(map, toRemove);
  selectNodes(map, added);

  return transaction.commit();
}

bool extrudeBrushes(
  Map& map, const std::vector<vm::polygon3d>& faces, const vm::vec3d& delta)
{
  const auto nodes = map.selection().nodes;
  return applyAndSwap(
    map,
    "Resize Brushes",
    nodes,
    collectContainingGroups(nodes),
    kdl::overload(
      [](Layer&) { return true; },
      [](Group&) { return true; },
      [](Entity&) { return true; },
      [&](Brush& brush) {
        const auto faceIndex = brush.findFace(faces);
        if (!faceIndex)
        {
          // we allow resizing only some of the brushes
          return true;
        }

        const auto beforeFits = captureBrushHotspotFits(map, brush);
        const bool lockAlignment = map.editorContext().alignmentLock();
        return brush.moveBoundary(
                 map.worldBounds(),
                 *faceIndex,
                 delta,
                 lockAlignment)
               | kdl::transform([&]() {
                   if (!beforeFits.empty())
                   {
                     refitBrushHotspotFits(
                       map, brush, beforeFits, !map.editorContext().hotspotDragInProgress(), false, false);
                     if (map.editorContext().hotspotDragInProgress())
                     {
                       map.editorContext().setHotspotGeometryEditedDuringDrag(true);
                     }
                   }
                   return map.worldBounds().contains(brush.bounds());
                 })
               | kdl::transform_error([&](auto e) {
                   map.logger().error() << "Could not resize brush: " << e.msg;
                   return false;
                 })
               | kdl::value();
      },
      [](BezierPatch&) { return true; }));
}

} // namespace tb::mdl
