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

kdl_reflect_impl(TransformVerticesResult);


namespace
{

struct BboxBuilder
{
  std::optional<vm::bbox3d> m_bounds;

  void add(const vm::vec3d& point)
  {
    m_bounds = m_bounds ? vm::merge(*m_bounds, point) : vm::bbox3d{point, point};
  }

  std::optional<vm::bbox3d> bounds() const { return m_bounds; }
};

template <typename AddPointFn>
std::optional<vm::bbox3d> buildHandleQueryBounds(
  const size_t count, AddPointFn&& addPointsAt)
{
  if (count == 0u)
  {
    return std::nullopt;
  }
  BboxBuilder builder;
  for (size_t i = 0u; i < count; ++i)
  {
    addPointsAt(i, builder);
  }
  return builder.bounds() ? std::optional<vm::bbox3d>{builder.bounds()->expand(1e-3)}
                          : std::nullopt;
}

std::vector<BrushNode*> collectCandidateSelectedBrushes(
  Map& map, const vm::bbox3d& queryBounds)
{
  auto result = std::vector<BrushNode*>{};
  for (auto* brushNode : map.selection().brushes)
  {
    if (brushNode->logicalBounds().intersects(queryBounds))
    {
      result.push_back(brushNode);
    }
  }
  return result;
}

std::vector<BrushNode*> collectCandidateSelectedBrushesForVertices(
  Map& map, const std::vector<vm::vec3d>& vertexPositions)
{
  constexpr size_t VertexIndexSelectionThreshold = 256u;
  constexpr size_t MaxVertexIndexQueries = 64u;

  if (vertexPositions.empty())
  {
    return {};
  }

  if (
    map.selection().nodes.size() > VertexIndexSelectionThreshold
    && vertexPositions.size() <= MaxVertexIndexQueries)
  {
    const auto& vertexIndex = map.brushVertexIndex();
    auto seen = std::unordered_set<BrushNode*>{};
    auto result = std::vector<BrushNode*>{};
    for (const auto& pos : vertexPositions)
    {
      for (auto* brushNode : vertexIndex.findBrushesAtVertex(pos, 0.0))
      {
        if (brushNode->selected() && seen.insert(brushNode).second)
        {
          result.push_back(brushNode);
        }
      }
    }
    return result;
  }

  const auto queryBounds =
    buildHandleQueryBounds(vertexPositions.size(), [&](const size_t i, auto& builder) {
      builder.add(vertexPositions[i]);
    });
  return queryBounds ? collectCandidateSelectedBrushes(map, *queryBounds)
                     : std::vector<BrushNode*>{};
}

} // namespace

TransformVerticesResult transformVertices(
  Map& map,
  const std::vector<vm::vec3d>& vertexPositions,
  const vm::mat4x4d& transform,
  const std::string& commandName)
{
  const auto candidates = collectCandidateSelectedBrushesForVertices(map, vertexPositions);
  auto newVertexPositions = std::vector<vm::vec3d>{};
  auto newNodes = std::vector<std::pair<Node*, NodeContents>>{};
  newNodes.reserve(candidates.size());

  for (auto* brushNode : candidates)
  {
    const auto verticesToMove = vertexPositions
                                | std::views::filter([&](const auto& vertex) {
                                    return brushNode->brush().hasVertex(vertex);
                                  })
                                | kdl::ranges::to<std::vector>();
    if (verticesToMove.empty())
    {
      continue;
    }

    auto brush = brushNode->brush();
    if (!brush.canTransformVertices(map.worldBounds(), verticesToMove, transform))
    {
      return TransformVerticesResult{false, false};
    }

    const auto beforeFits = captureBrushHotspotFits(map, brush);
    const bool ok =
      brush.transformVertices(
        map.worldBounds(), verticesToMove, transform, map.editorContext().uvLock())
      | kdl::transform([&]() {
          if (!beforeFits.empty())
          {
            refitBrushHotspotFits(
              map, brush, beforeFits, !map.editorContext().hotspotDragInProgress(), false, false);
            if (map.editorContext().hotspotDragInProgress())
            {
              map.markHotspotDragBrushEdited(brushNode);
            }
          }
          auto newPositions =
            brush.findClosestVertexPositions(transform * verticesToMove);
          kdl::vec_append(newVertexPositions, std::move(newPositions));
        })
      | kdl::if_error([&](auto e) {
          map.logger().error() << "Could not move brush vertices: " << e.msg;
        })
      | kdl::is_success();
    if (!ok)
    {
      return TransformVerticesResult{false, false};
    }

    newNodes.emplace_back(brushNode, NodeContents{std::move(brush)});
  }

  kdl::vec_sort_and_remove_duplicates(newVertexPositions);
  const auto hasRemainingVertices = !newVertexPositions.empty();

  if (newNodes.empty())
  {
    return {true, hasRemainingVertices};
  }

  auto actualCommandName =
    commandName.empty()
      ? kdl::str_plural(
          vertexPositions.size(), "Move Brush Vertex", "Move Brush Vertices")
      : commandName;
  auto transaction = Transaction{map, actualCommandName};

  const auto changedLinkedGroups = collectContainingGroups(
    newNodes | std::views::keys | kdl::ranges::to<std::vector>());

  auto command = std::make_unique<BrushVertexCommand>(
    std::move(actualCommandName),
    std::move(newNodes),
    vertexPositions,
    newVertexPositions);

  if (!map.executeAndStore(std::move(command)))
  {
    transaction.cancel();
    return TransformVerticesResult{false, false};
  }

  setHasPendingChanges(changedLinkedGroups, true);

  if (!transaction.commit())
  {
    return TransformVerticesResult{false, false};
  }

  return {true, hasRemainingVertices};
}

TransformVerticesResult mergeVertices(
  Map& map,
  const std::vector<vm::vec3d>& vertexPositions,
  const vm::vec3d& target,
  const std::string& commandName)
{
  if (vertexPositions.size() < 2u)
  {
    return TransformVerticesResult{false, false};
  }

  // Singular on purpose: maps every point to `target` so all selected vertices collapse
  // onto it under the same brush rules as a vertex move.
  const auto collapse =
    vm::translation_matrix(target) * vm::scaling_matrix(vm::vec3d{0, 0, 0});
  const auto name =
    commandName.empty() ? std::string{"Merge Brush Vertices"} : commandName;

  // A merge is one deliberate step: do not let it join a vertex move or another merge of
  // the same brush that was committed a moment before.
  const auto wasCollationEnabled = map.isCommandCollationEnabled();
  map.setIsCommandCollationEnabled(false);
  const auto result = transformVertices(map, vertexPositions, collapse, name);
  map.setIsCommandCollationEnabled(wasCollationEnabled);
  return result;
}

bool transformEdges(
  Map& map,
  const std::vector<vm::segment3d>& edgePositions,
  const vm::mat4x4d& transform,
  const std::string& commandName)
{
  auto anchorVertices = std::vector<vm::vec3d>{};
  anchorVertices.reserve(edgePositions.size());
  for (const auto& edge : edgePositions)
  {
    anchorVertices.push_back(edge.start());
  }
  if (anchorVertices.empty())
  {
    return true;
  }

  const auto candidates = collectCandidateSelectedBrushesForVertices(map, anchorVertices);
  auto newEdgePositions = std::vector<vm::segment3d>{};
  auto newNodes = std::vector<std::pair<Node*, NodeContents>>{};
  newNodes.reserve(candidates.size());

  for (auto* brushNode : candidates)
  {
    const auto edgesToMove =
      edgePositions
      | std::views::filter([&](const auto& edge) { return brushNode->brush().hasEdge(edge); })
      | kdl::ranges::to<std::vector>();
    if (edgesToMove.empty())
    {
      continue;
    }

    auto brush = brushNode->brush();
    if (!brush.canTransformEdges(map.worldBounds(), edgesToMove, transform))
    {
      return false;
    }

    const auto beforeFits = captureBrushHotspotFits(map, brush);
    const bool ok =
      brush.transformEdges(
        map.worldBounds(), edgesToMove, transform, map.editorContext().uvLock())
      | kdl::transform([&]() {
          if (!beforeFits.empty())
          {
            refitBrushHotspotFits(
              map, brush, beforeFits, !map.editorContext().hotspotDragInProgress(), false, false);
            if (map.editorContext().hotspotDragInProgress())
            {
              map.markHotspotDragBrushEdited(brushNode);
            }
          }
          auto newPositions = brush.findClosestEdgePositions(
            edgesToMove | std::views::transform([&](const auto& edge) {
              return edge.transform(transform);
            })
            | kdl::ranges::to<std::vector>());
          kdl::vec_append(newEdgePositions, std::move(newPositions));
        })
      | kdl::if_error([&](auto e) {
          map.logger().error() << "Could not move brush edges: " << e.msg;
        })
      | kdl::is_success();
    if (!ok)
    {
      return false;
    }

    newNodes.emplace_back(brushNode, NodeContents{std::move(brush)});
  }

  if (newNodes.empty())
  {
    return true;
  }

  kdl::vec_sort_and_remove_duplicates(newEdgePositions);

  const auto actualCommandName =
    commandName.empty()
      ? kdl::str_plural(edgePositions.size(), "Move Brush Edge", "Move Brush Edges")
      : commandName;
  auto transaction = Transaction{map, actualCommandName};

  const auto changedLinkedGroups = collectContainingGroups(
    newNodes | std::views::keys | kdl::ranges::to<std::vector>());

  const auto result = map.executeAndStore(std::make_unique<BrushEdgeCommand>(
    actualCommandName, std::move(newNodes), edgePositions, newEdgePositions));

  if (!result)
  {
    transaction.cancel();
    return false;
  }

  setHasPendingChanges(changedLinkedGroups, true);
  return transaction.commit();
}

bool transformFaces(
  Map& map,
  const std::vector<vm::polygon3d>& facePositions,
  const vm::mat4x4d& transform,
  const std::string& commandName)
{
  auto anchorVertices = std::vector<vm::vec3d>{};
  anchorVertices.reserve(facePositions.size());
  for (const auto& face : facePositions)
  {
    if (!face.vertices().empty())
    {
      anchorVertices.push_back(face.vertices().front());
    }
  }
  if (anchorVertices.empty())
  {
    return true;
  }

  const auto candidates = collectCandidateSelectedBrushesForVertices(map, anchorVertices);
  auto newFacePositions = std::vector<vm::polygon3d>{};
  auto newNodes = std::vector<std::pair<Node*, NodeContents>>{};
  newNodes.reserve(candidates.size());

  for (auto* brushNode : candidates)
  {
    const auto facesToMove =
      facePositions
      | std::views::filter([&](const auto& face) { return brushNode->brush().hasFace(face); })
      | kdl::ranges::to<std::vector>();
    if (facesToMove.empty())
    {
      continue;
    }

    auto brush = brushNode->brush();
    if (!brush.canTransformFaces(map.worldBounds(), facesToMove, transform))
    {
      return false;
    }

    const auto beforeFits = captureBrushHotspotFits(map, brush);
    const bool ok =
      brush.transformFaces(
        map.worldBounds(), facesToMove, transform, map.editorContext().uvLock())
      | kdl::transform([&]() {
          if (!beforeFits.empty())
          {
            refitBrushHotspotFits(
              map, brush, beforeFits, !map.editorContext().hotspotDragInProgress(), false, false);
            if (map.editorContext().hotspotDragInProgress())
            {
              map.markHotspotDragBrushEdited(brushNode);
            }
          }
          auto newPositions = brush.findClosestFacePositions(
            facesToMove | std::views::transform([&](const auto& face) {
              return face.transform(transform);
            })
            | kdl::ranges::to<std::vector>());
          kdl::vec_append(newFacePositions, std::move(newPositions));
        })
      | kdl::if_error([&](auto e) {
          map.logger().error() << "Could not move brush faces: " << e.msg;
        })
      | kdl::is_success();
    if (!ok)
    {
      return false;
    }

    newNodes.emplace_back(brushNode, NodeContents{std::move(brush)});
  }

  if (newNodes.empty())
  {
    return true;
  }

  kdl::vec_sort_and_remove_duplicates(newFacePositions);

  const auto actualCommandName =
    commandName.empty()
      ? kdl::str_plural(facePositions.size(), "Move Brush Face", "Move Brush Faces")
      : commandName;
  auto transaction = Transaction{map, actualCommandName};

  auto changedLinkedGroups = collectContainingGroups(
    newNodes | std::views::keys | kdl::ranges::to<std::vector>());

  const auto result = map.executeAndStore(std::make_unique<BrushFaceCommand>(
    actualCommandName, std::move(newNodes), facePositions, newFacePositions));

  if (!result)
  {
    transaction.cancel();
    return false;
  }

  setHasPendingChanges(changedLinkedGroups, true);
  return transaction.commit();
}

std::optional<vm::vec3d> brushesCenterOfMass(const std::vector<BrushNode*>& brushes)
{
  if (brushes.empty())
  {
    return std::nullopt;
  }

  auto totalVol6 = 0.0;
  auto totalWeightedSum = vm::vec3d{0, 0, 0};
  auto mergedBounds = std::optional<vm::bbox3d>{};

  for (const auto* brushNode : brushes)
  {
    if (!brushNode)
    {
      continue;
    }

    const auto& brush = brushNode->brush();
    mergedBounds = mergedBounds ? vm::merge(*mergedBounds, brush.bounds()) : brush.bounds();

    const auto origin = brush.bounds().center();
    auto brushSignedVol6 = 0.0;
    auto brushWeightedOffset = vm::vec3d{0, 0, 0};

    for (const auto& face : brush.faces())
    {
      const auto* faceGeometry = face.geometry();
      if (!faceGeometry)
      {
        continue;
      }

      const auto& boundary = faceGeometry->boundary();
      if (boundary.size() < 3u)
      {
        continue;
      }

      const auto* first = boundary.front();
      const auto a = first->origin()->position() - origin;
      for (const auto* cur = first->next(); cur->next() != first; cur = cur->next())
      {
        const auto b = cur->origin()->position() - origin;
        const auto c = cur->next()->origin()->position() - origin;
        const auto signedVol6 = vm::dot(a, vm::cross(b, c));
        brushSignedVol6 += signedVol6;
        brushWeightedOffset =
          brushWeightedOffset + signedVol6 * 0.25 * (a + b + c);
      }
    }

    if (std::abs(brushSignedVol6) > vm::Cd::almost_zero())
    {
      const auto absVol6 = std::abs(brushSignedVol6);
      const auto brushCenter = origin + brushWeightedOffset / brushSignedVol6;
      totalVol6 += absVol6;
      totalWeightedSum = totalWeightedSum + absVol6 * brushCenter;
    }
  }

  if (totalVol6 > vm::Cd::almost_zero())
  {
    return totalWeightedSum / totalVol6;
  }

  if (mergedBounds)
  {
    return mergedBounds->center();
  }

  return std::nullopt;
}

bool addVertex(Map& map, const vm::vec3d& vertexPosition)
{
  auto newNodes = applyToNodeContents(
    map.selection().nodes,
    kdl::overload(
      [](Layer&) { return true; },
      [](Group&) { return true; },
      [](Entity&) { return true; },
      [&](Brush& brush) {
        if (!brush.canAddVertex(map.worldBounds(), vertexPosition))
        {
          return false;
        }

        const auto beforeFits = captureBrushHotspotFits(map, brush);
        return brush.addVertex(map.worldBounds(), vertexPosition)
               | kdl::transform([&]() {
                   if (!beforeFits.empty())
                   {
                     refitBrushHotspotFits(map, brush, beforeFits, true, false, false);
                   }
                 })
               | kdl::if_error([&](auto e) {
                   map.logger().error() << "Could not add brush vertex: " << e.msg;
                 })
               | kdl::is_success();
      },
      [](BezierPatch&) { return true; }));

  if (newNodes)
  {
    const auto commandName = "Add Brush Vertex";
    auto transaction = Transaction{map, commandName};

    const auto changedLinkedGroups = collectContainingGroups(
      *newNodes | std::views::keys | kdl::ranges::to<std::vector>());

    const auto result = map.executeAndStore(std::make_unique<BrushVertexCommand>(
      commandName,
      std::move(*newNodes),
      std::vector<vm::vec3d>{},
      std::vector<vm::vec3d>{vertexPosition}));

    if (!result)
    {
      transaction.cancel();
      return false;
    }

    setHasPendingChanges(changedLinkedGroups, true);
    return transaction.commit();
  }

  return false;
}

bool removeVertices(
  Map& map, const std::string& commandName, std::vector<vm::vec3d> vertexPositions)
{
  const auto candidates = collectCandidateSelectedBrushesForVertices(map, vertexPositions);
  auto newNodes = std::vector<std::pair<Node*, NodeContents>>{};
  newNodes.reserve(candidates.size());

  for (auto* brushNode : candidates)
  {
    const auto verticesToRemove = vertexPositions
                                  | std::views::filter([&](const auto& vertex) {
                                      return brushNode->brush().hasVertex(vertex);
                                    })
                                  | kdl::ranges::to<std::vector>();
    if (verticesToRemove.empty())
    {
      continue;
    }

    auto brush = brushNode->brush();
    if (!brush.canRemoveVertices(map.worldBounds(), verticesToRemove))
    {
      return false;
    }

    const auto beforeFits = captureBrushHotspotFits(map, brush);
    const bool ok =
      brush.removeVertices(map.worldBounds(), verticesToRemove)
      | kdl::transform([&]() {
          if (!beforeFits.empty())
          {
            refitBrushHotspotFits(map, brush, beforeFits, true, false, false);
          }
        })
      | kdl::if_error([&](auto e) {
          map.logger().error() << "Could not remove brush vertices: " << e.msg;
        })
      | kdl::is_success();
    if (!ok)
    {
      return false;
    }

    newNodes.emplace_back(brushNode, NodeContents{std::move(brush)});
  }

  if (newNodes.empty())
  {
    return true;
  }

  auto transaction = Transaction{map, commandName};

  auto changedLinkedGroups = collectContainingGroups(
    newNodes | std::views::keys | kdl::ranges::to<std::vector>());

  const auto result = map.executeAndStore(std::make_unique<BrushVertexCommand>(
    commandName, std::move(newNodes), vertexPositions, std::vector<vm::vec3d>{}));

  if (!result)
  {
    transaction.cancel();
    return false;
  }

  setHasPendingChanges(changedLinkedGroups, true);
  return transaction.commit();
}

bool snapVertices(Map& map, const double snapTo)
{
  size_t succeededBrushCount = 0;
  size_t failedBrushCount = 0;
  size_t succeededPatchCount = 0;
  size_t failedPatchCount = 0;

  const auto allSelectedBrushes = map.selection().allBrushes();
  const auto allSelectedPatches = map.selection().allPatches();
  auto nodesToSnap = kdl::vec_static_cast<Node*>(allSelectedBrushes);
  kdl::vec_append(nodesToSnap, kdl::vec_static_cast<Node*>(allSelectedPatches));

  const bool applyAndSwapSuccess = applyAndSwap(
    map,
    "Snap Vertices",
    nodesToSnap,
    collectContainingGroups(nodesToSnap),
    kdl::overload(
      [](Layer&) { return true; },
      [](Group&) { return true; },
      [](Entity&) { return true; },
      [&](Brush& originalBrush) {
        if (originalBrush.canSnapVertices(map.worldBounds(), snapTo))
        {
          const auto beforeFits = captureBrushHotspotFits(map, originalBrush);
          originalBrush.snapVertices(
            map.worldBounds(), snapTo, map.editorContext().uvLock())
            | kdl::transform([&]() {
                if (!beforeFits.empty())
                {
                  refitBrushHotspotFits(map, originalBrush, beforeFits, true, false, false);
                }
                succeededBrushCount += 1;
              })
            | kdl::transform_error([&](auto e) {
                map.logger().error() << "Could not snap vertices: " << e.msg;
                failedBrushCount += 1;
              });
        }
        else
        {
          failedBrushCount += 1;
        }
        return true;
      },
      [&](BezierPatch& patch) {
        if (snapTo <= 0.0)
        {
          return true;
        }
        auto snappedPoints = patch.controlPoints();
        for (auto& cp : snappedPoints)
        {
          const auto snappedPos = vm::vec3d{
            std::round(cp.x() / snapTo) * snapTo,
            std::round(cp.y() / snapTo) * snapTo,
            std::round(cp.z() / snapTo) * snapTo};
          if (!map.worldBounds().contains(snappedPos))
          {
            failedPatchCount += 1;
            return true;
          }
          cp = BezierPatch::Point{snappedPos, cp[3], cp[4]};
        }
        patch = BezierPatch{
          patch.pointRowCount(),
          patch.pointColumnCount(),
          std::move(snappedPoints),
          patch.materialName(),
          patch.explicitSubdivisions()};
        succeededPatchCount += 1;
        return true;
      }));

  if (!applyAndSwapSuccess)
  {
    return false;
  }
  if (succeededBrushCount > 0)
  {
    map.logger().info() << fmt::format(
      "Snapped vertices of {} {}",
      succeededBrushCount,
      kdl::str_plural(succeededBrushCount, "brush", "brushes"));
  }
  if (failedBrushCount > 0)
  {
    map.logger().info() << fmt::format(
      "Failed to snap vertices of {} {}",
      failedBrushCount,
      kdl::str_plural(failedBrushCount, "brush", "brushes"));
  }
  if (succeededPatchCount > 0)
  {
    map.logger().info() << fmt::format(
      "Snapped control points of {} {}",
      succeededPatchCount,
      kdl::str_plural(succeededPatchCount, "patch", "patches"));
  }
  if (failedPatchCount > 0)
  {
    map.logger().info() << fmt::format(
      "Failed to snap control points of {} {}",
      failedPatchCount,
      kdl::str_plural(failedPatchCount, "patch", "patches"));
  }

  return true;
}

} // namespace tb::mdl
