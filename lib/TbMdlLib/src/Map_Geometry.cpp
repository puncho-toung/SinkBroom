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

namespace
{

// ES S3 compact move undo. A pure translation, or nullopt (column-major m[col][row]).
std::optional<vm::vec3d> asPureTranslation(const vm::mat4x4d& m)
{
  for (size_t c = 0u; c < 3u; ++c)
  {
    for (size_t r = 0u; r < 4u; ++r)
    {
      if (m[c][r] != (c == r ? 1.0 : 0.0))
      {
        return std::nullopt;
      }
    }
  }
  if (m[3][3] != 1.0)
  {
    return std::nullopt;
  }
  return vm::vec3d{m[3][0], m[3][1], m[3][2]};
}

bool bitEqual(const double a, const double b)
{
  // bitwise, so +0.0 != -0.0: any bit lost by the translation rejects the compact path.
  return std::bit_cast<std::uint64_t>(a) == std::bit_cast<std::uint64_t>(b);
}

// A point is translated losslessly when the matrix path (used for m_points and the plane
// inside BrushFace::transform) agrees bit for bit with the componentwise shift applied to
// geometry vertices, and the shift is exactly reversible (so undo restores the exact bytes).
bool translatesLosslessly(
  const vm::vec3d& p, const vm::mat4x4d& m, const vm::vec3d& delta)
{
  const auto mp = m * p;
  const auto pd = p + delta;
  for (size_t i = 0u; i < 3u; ++i)
  {
    if (
      !bitEqual(mp[i], pd[i]) || !bitEqual(pd[i] - delta[i], p[i])
      || (delta[i] != 0.0 && !bitEqual(pd[i] - p[i], delta[i])))
    {
      return false;
    }
  }
  return true;
}

// A brush qualifies for the compact move record only when it reproduces the full re-clip's
// SERIALIZED state (face points, plane, UV) byte for byte -- which is what a save writes and
// what undo/redo restore. (The in-memory geometry vertices may differ from the full path's
// re-intersected vertices by ~1 ULP for off-grid oblique brushes, since the compact path
// stores the exact shift while the re-clip re-solves the translated planes; measured <=1.5e-11
// at 30k coords, far below the merge/grid tolerance, not serialized, and it converges on the
// next re-clip or reload.) Conditions: the brush must already be in clip order and have no
// near-parallel faces (once the plane distances shift, the clip/heal makes topology-sensitive
// decisions for near-parallel faces; a bitwise-lossless translation keeps the geometry a rigid
// shift, so a well-separated set stays well-separated); every face point and geometry vertex
// must translate losslessly (bitwise, so relative vertex distances are preserved exactly and
// the re-clip cannot merge vertices differently); and the moved brush must stay strictly inside
// the world (the full path clips to the world cube, the compact path does not). Anything else
// falls back to the full-copy / re-clip path.
bool eligibleForCompactMove(
  const Brush& brush, const vm::vec3d& delta, const vm::bbox3d& worldBounds)
{
  if (!brush.facesInClipOrder())
  {
    return false;
  }

  const auto& faces = brush.faces();
  for (size_t i = 0u; i < faces.size(); ++i)
  {
    for (size_t j = i + 1u; j < faces.size(); ++j)
    {
      if (vm::is_equal(faces[i].boundary().normal, faces[j].boundary().normal, 1e-6))
      {
        return false;
      }
    }
  }

  const auto m = vm::translation_matrix(delta);
  for (const auto& face : brush.faces())
  {
    for (const auto& p : face.points())
    {
      if (!translatesLosslessly(p, m, delta))
      {
        return false;
      }
    }
  }
  for (const auto* vertex : brush.vertices())
  {
    if (!translatesLosslessly(vertex->position(), m, delta))
    {
      return false;
    }
  }
  const auto movedBounds = brush.bounds().translate(delta);
  for (size_t i = 0u; i < 3u; ++i)
  {
    if (!(movedBounds.min[i] > worldBounds.min[i]
          && movedBounds.max[i] < worldBounds.max[i]))
    {
      return false;
    }
  }
  return true;
}

// Builds the NEW compact state for a losslessly-translated brush, reproducing the full
// path's face result exactly: the face copy is pointed at the live geometry so
// BrushFace::transform uses center() (not the plane anchor) as its UV invariant.
std::optional<CompactBrushState> buildCompactMoveState(
  const Brush& brush,
  const vm::vec3d& delta,
  const std::function<bool(size_t)>& lockForFace)
{
  const auto m = vm::translation_matrix(delta);
  auto state = CompactBrushState{};
  state.faces.reserve(brush.faceCount());
  const auto& liveFaces = brush.faces();
  for (size_t i = 0u; i < liveFaces.size(); ++i)
  {
    const auto& liveFace = liveFaces[i];
    auto copy = liveFace;                  // the copy ctor drops the geometry link
    copy.setGeometry(liveFace.geometry()); // load-bearing: restores the center() invariant
    if (!copy.transform(m, lockForFace(i)))
    {
      // the full path denies the whole move on a face failure; fall back to it here too.
      return std::nullopt;
    }
    state.faces.push_back(
      CompactFaceState{copy.points(), copy.boundary(), copy.uvCoordSystem()});
  }
  state.vertexPositions.reserve(brush.vertexCount());
  for (const auto* vertex : brush.vertices())
  {
    // the exact shift, which is what undo restores (correct() matches the full path's
    // correctVertexPositions, a no-op for a lossless move). This may differ from the full
    // path's re-intersected vertex by ~1 ULP for off-grid oblique brushes -- immaterial; see
    // the note on eligibleForCompactMove.
    state.vertexPositions.push_back(vm::correct(vertex->position() + delta));
  }
  return state;
}

std::optional<CompactBrushState> buildCompactMoveState(
  const Brush& brush, const vm::vec3d& delta, const bool lockAlignment)
{
  return buildCompactMoveState(
    brush, delta, [lockAlignment](const size_t) { return lockAlignment; });
}

/**
 * The link IDs of the brushes among the given nodes that are in a closed group and that
 * more than one object in the world carries, found in one pass over the world rather
 * than in one pass per brush.
 */
std::unordered_set<std::string> collectLinkedBrushIdsInClosedGroups(
  WorldNode& worldNode, const std::vector<Node*>& nodes)
{
  auto counts = std::unordered_map<std::string, size_t>{};
  for (const auto* node : nodes)
  {
    if (const auto* brushNode = dynamic_cast<const BrushNode*>(node))
    {
      if (const auto* containingGroup = brushNode->containingGroup();
          containingGroup && containingGroup->closed())
      {
        counts.try_emplace(brushNode->linkId(), 0);
      }
    }
  }

  if (counts.empty())
  {
    return {};
  }

  const auto count = [&](const auto& object) {
    if (const auto it = counts.find(object.linkId()); it != counts.end())
    {
      ++it->second;
    }
  };

  worldNode.accept(kdl::overload(
    [](auto&& thisLambda, WorldNode& node) { node.visitChildren(thisLambda); },
    [](auto&& thisLambda, LayerNode& node) { node.visitChildren(thisLambda); },
    [&](auto&& thisLambda, GroupNode& node) {
      count(node);
      node.visitChildren(thisLambda);
    },
    [&](auto&& thisLambda, EntityNode& node) {
      count(node);
      node.visitChildren(thisLambda);
    },
    [&](BrushNode& node) { count(node); },
    [&](PatchNode& node) { count(node); }));

  auto result = std::unordered_set<std::string>{};
  for (const auto& [linkId, linkIdCount] : counts)
  {
    if (linkIdCount > 1)
    {
      result.insert(linkId);
    }
  }
  return result;
}

bool transformNodes(
  Map& map,
  const std::vector<Node*>& sourceNodes,
  const std::string& commandName,
  const vm::mat4x4d& transformation,
  const bool allowCompactUndo)
{
  auto nodesToTransform = std::vector<Node*>{};
  auto entitiesToTransform = std::unordered_map<EntityNodeBase*, size_t>{};

  for (auto* node : sourceNodes)
  {
    node->accept(kdl::overload(
      [&](
        auto&& thisLambda, WorldNode& worldNode) { worldNode.visitChildren(thisLambda); },
      [&](
        auto&& thisLambda, LayerNode& layerNode) { layerNode.visitChildren(thisLambda); },
      [&](auto&& thisLambda, GroupNode& groupNode) {
        nodesToTransform.push_back(&groupNode);
        groupNode.visitChildren(thisLambda);
      },
      [&](auto&& thisLambda, EntityNode& entityNode) {
        if (!entityNode.hasChildren())
        {
          nodesToTransform.push_back(&entityNode);
        }
        else
        {
          entityNode.visitChildren(thisLambda);
        }
      },
      [&](BrushNode& brushNode) {
        nodesToTransform.push_back(&brushNode);
        entitiesToTransform[brushNode.entity()]++;
      },
      [&](PatchNode& patchNode) {
        nodesToTransform.push_back(&patchNode);
        entitiesToTransform[patchNode.entity()]++;
      }));
  }

  // add entities if all of their children are transformed
  for (const auto& [entityNode, transformedChildCount] : entitiesToTransform)
  {
    if (
      transformedChildCount == entityNode->childCount()
      && !isWorldspawn(entityNode->entity().classname()))
    {
      nodesToTransform.push_back(entityNode);
    }
  }

  // ES S3 / U: a large transform stores a compact, reversible record per eligible brush
  // instead of a whole-brush copy (undo is a swap or parallel re-clip). Any ineligible
  // brush falls back cleanly to the full-copy path unchanged.
  using FullEntry = std::pair<Node*, NodeContents>;
  using CompactEntry = std::pair<BrushNode*, CompactBrushState>;
  using TransformEntry = std::variant<FullEntry, CompactEntry, CompactTransformSwap>;
  using HotspotFitVec = std::vector<std::optional<HotspotFittedFaceRecord>>;
  struct TransformItem
  {
    TransformEntry entry;
    BrushNode* hotspotBrush = nullptr;
    uint64_t preDragGeometryId = 0u;
    std::optional<HotspotFitVec> preDragHotspotFits;
    std::optional<HotspotFitVec> updatedHotspotFits;
    bool hotspotGeometryEdited = false;
  };
  using TransformResult = Result<TransformItem>;

  // The compact move-undo path is used only when the caller opts in (a large transform),
  // so live drags and linked-group propagation keep the proven full-copy path and its
  // collation. A hidden env gate lets a test A/B the two (both must save byte-identically).
  static const auto compactMoveDisabled = std::getenv("TB_NO_COMPACT_MOVE") != nullptr;
  const bool compactEnabled = allowCompactUndo && !compactMoveDisabled;
  const auto moveDelta =
    compactEnabled ? asPureTranslation(transformation) : std::optional<vm::vec3d>{};

  const auto alignmentLock = map.editorContext().alignmentLock();
  const auto& entityPropertyConfig = map.worldNode().entityPropertyConfig();
  const auto updateAngleProperty = entityPropertyConfig.updateAnglePropertyAfterTransform;
  const auto rotationPolicy = entityPropertyConfig.rotationPolicy;

  // a brush in a closed group that is linked to another object keeps its alignment
  const auto linkedBrushIds = alignmentLock ? std::unordered_set<std::string>{}
                                            : collectLinkedBrushIdsInClosedGroups(
                                                map.worldNode(), nodesToTransform);

  const bool isPureTranslation = asPureTranslation(transformation).has_value();
  const bool hotspotKeepFitted =
    map.editorContext().hotspotKeepFitted() && !map.hotspotLibrary().entries().empty();
  const bool dragInProgress = map.editorContext().hotspotDragInProgress();
  const bool allowHotspotIslandChange = !dragInProgress && !isPureTranslation;

  // Pre-fetch cached hotspot fits on the main thread so parallel brush workers never
  // contend on HotspotDragCache's mutex during live drags.
  auto preCachedHotspotFits = std::unordered_map<const BrushNode*, HotspotFitVec>{};
  if (hotspotKeepFitted && dragInProgress)
  {
    preCachedHotspotFits.reserve(nodesToTransform.size());
    for (const auto* n : nodesToTransform)
    {
      if (const auto* brushNode = dynamic_cast<const BrushNode*>(n))
      {
        auto cached = HotspotFitVec{};
        if (
          map.lookupHotspotDragFits(brushNode, brushNode->brush().geometryId(), cached)
          && (cached.empty() || cached.size() == brushNode->brush().faceCount()))
        {
          preCachedHotspotFits.emplace(brushNode, std::move(cached));
        }
      }
    }
  }

  auto tasks =
    nodesToTransform | std::views::transform([&](auto& node) {
      return std::function{[&]() {
        return node->accept(kdl::overload(
          [&](WorldNode&) -> TransformResult { contract_assert(false); },
          [&](LayerNode&) -> TransformResult { contract_assert(false); },
          [&](GroupNode& groupNode) -> TransformResult {
            auto group = groupNode.group();
            group.transform(transformation);
            return TransformItem{
              TransformEntry{FullEntry{&groupNode, NodeContents{std::move(group)}}}};
          },
          [&](EntityNode& entityNode) -> TransformResult {
            auto entity = entityNode.entity();
            entity.transform(transformation, updateAngleProperty, rotationPolicy);
            return TransformItem{
              TransformEntry{FullEntry{&entityNode, NodeContents{std::move(entity)}}}};
          },
          [&](BrushNode& brushNode) -> TransformResult {
            const auto* containingGroup = brushNode.containingGroup();
            const auto& oldBrush = brushNode.brush();

            // Fitted faces are preserved/refit independently; do not force texture lock
            // onto unfitted faces on the same brush.
            const bool lockAlignment =
              alignmentLock
              || (containingGroup && containingGroup->closed()
                  && linkedBrushIds.contains(brushNode.linkId()));

            // On pure translations where texture lock is already enabled and all faces use
            // ParallelUvCoordSystem, exact double-precision translation lock preserves
            // every fitted island without touching hotspot detection or refitting.
            const bool allFacesParallel =
              isPureTranslation
              && std::ranges::all_of(oldBrush.faces(), [](const auto& f) {
                   return f.uvCoordSystem().is<ParallelUvCoordSystem>();
                 });

            auto beforeHotspotFits = HotspotFitVec{};
            const bool needHotspotCapture =
              hotspotKeepFitted && !(isPureTranslation && lockAlignment && allFacesParallel);
            bool capturedPreDragFits = false;
            if (needHotspotCapture)
            {
              if (
                const auto it = preCachedHotspotFits.find(&brushNode);
                dragInProgress && it != preCachedHotspotFits.end())
              {
                beforeHotspotFits = it->second;
              }
              else
              {
                beforeHotspotFits = captureBrushHotspotFits(map, oldBrush);
                capturedPreDragFits = dragInProgress;
              }
            }

            const auto preDragGeometryId =
              capturedPreDragFits ? oldBrush.geometryId() : 0u;
            const bool hasHotspotFits = !beforeHotspotFits.empty();
            const bool geometryEdited = hasHotspotFits && !isPureTranslation;

            // On pure translations, if every fitted face uses ParallelUvCoordSystem, locking
            // UV alignment per fitted face reproduces the exact island fit with zero drift
            // and zero refitBrushHotspotFits work, keeping the compact move path enabled.
            bool pureMoveLockOnly = false;
            if (isPureTranslation && hasHotspotFits)
            {
              pureMoveLockOnly = true;
              const auto& faces = oldBrush.faces();
              for (size_t i = 0u; i < beforeHotspotFits.size() && i < faces.size(); ++i)
              {
                if (
                  beforeHotspotFits[i].has_value() && beforeHotspotFits[i]->fitted
                  && !faces[i].uvCoordSystem().is<ParallelUvCoordSystem>())
                {
                  pureMoveLockOnly = false;
                  break;
                }
              }
            }

            const auto lockForFace = [&](const size_t faceIndex) -> bool {
              if (lockAlignment)
              {
                return true;
              }
              return pureMoveLockOnly && faceIndex < beforeHotspotFits.size()
                     && beforeHotspotFits[faceIndex].has_value()
                     && beforeHotspotFits[faceIndex]->fitted;
            };
            const bool needsPostRefit = hasHotspotFits && !pureMoveLockOnly;

            // A brush inside a closed group may be a linked copy whose move must propagate
            // to its siblings and be re-clipped against the world per copy; the compact swap
            // changes only this node, so grouped brushes always take the full re-clip path.
            if (
              !needsPostRefit && moveDelta
              && !(containingGroup && containingGroup->closed())
              && eligibleForCompactMove(oldBrush, *moveDelta, map.worldBounds()))
            {
              if (
                auto state =
                  pureMoveLockOnly
                    ? buildCompactMoveState(oldBrush, *moveDelta, lockForFace)
                    : buildCompactMoveState(oldBrush, *moveDelta, lockAlignment))
              {
                auto preFitsOpt = capturedPreDragFits
                                    ? std::optional<HotspotFitVec>{beforeHotspotFits}
                                    : std::nullopt;
                return TransformItem{
                  TransformEntry{CompactEntry{&brushNode, std::move(*state)}},
                  (needHotspotCapture && dragInProgress) ? &brushNode : nullptr,
                  preDragGeometryId,
                  std::move(preFitsOpt),
                  (needHotspotCapture && dragInProgress)
                    ? std::optional<HotspotFitVec>{std::move(beforeHotspotFits)}
                    : std::nullopt,
                  false};
              }
            }

            if (
              !needsPostRefit && !pureMoveLockOnly && compactEnabled
              && !(containingGroup && containingGroup->closed())
              && oldBrush.facesInClipOrder()
              && oldBrush.faceCount() <= std::numeric_limits<uint16_t>::max())
            {
              const auto oldFaceCount = oldBrush.faceCount();
              return Brush::transformFromWithFaceMap(
                       oldBrush, map.worldBounds(), transformation, lockAlignment)
                     | kdl::and_then([&](auto&& pair) -> TransformResult {
                         auto& [brush, newToOld] = pair;
                         auto preFitsOpt =
                           capturedPreDragFits
                             ? std::optional<HotspotFitVec>{HotspotFitVec{}}
                             : std::nullopt;
                         auto cacheOpt = (needHotspotCapture && dragInProgress)
                                           ? std::optional<HotspotFitVec>{HotspotFitVec{}}
                                           : std::nullopt;
                         auto* cacheBrush =
                           (needHotspotCapture && dragInProgress) ? &brushNode : nullptr;
                         if (newToOld.size() == oldFaceCount)
                         {
                           CompactBrushState state;
                           state.faces.reserve(oldFaceCount);
                           for (const auto& f : oldBrush.faces())
                           {
                             state.faces.push_back(CompactFaceState{
                               f.points(), f.boundary(), f.uvCoordSystem()});
                           }
                           state.facePermutation = std::move(newToOld);
                           state.reclipOnSwap = true;
                           return TransformItem{
                             TransformEntry{CompactTransformSwap{
                               &brushNode, std::move(state), std::move(brush)}},
                             cacheBrush,
                             preDragGeometryId,
                             std::move(preFitsOpt),
                             std::move(cacheOpt),
                             false};
                         }
                         return TransformItem{
                           TransformEntry{
                             FullEntry{&brushNode, NodeContents{std::move(brush)}}},
                           cacheBrush,
                           preDragGeometryId,
                           std::move(preFitsOpt),
                           std::move(cacheOpt),
                           false};
                       });
            }

            if (needsPostRefit)
            {
              return Brush::transformFromWithFaceMap(
                       oldBrush, map.worldBounds(), transformation, lockAlignment)
                     | kdl::and_then([&](auto&& pair) -> TransformResult {
                         auto& [brush, newToOld] = pair;
                         const auto linear = vm::strip_translation(transformation);
                         const auto invLinear = vm::invert(linear);
                         const auto normalMat =
                           invLinear ? std::optional<vm::mat4x4d>{vm::transpose(*invLinear)}
                                     : std::nullopt;

                         auto permutedFits = HotspotFitVec(brush.faceCount());
                         for (size_t ni = 0u;
                              ni < newToOld.size() && ni < brush.faceCount();
                              ++ni)
                         {
                           const size_t oi = newToOld[ni];
                           if (
                             oi < beforeHotspotFits.size()
                             && beforeHotspotFits[oi].has_value())
                           {
                             auto rec = *beforeHotspotFits[oi];
                             if (normalMat.has_value())
                             {
                               const auto tn = (*normalMat) * rec.normal;
                               if (vm::squared_length(tn) > 1e-12)
                               {
                                 rec.normal = vm::normalize(tn);
                               }
                             }
                             permutedFits[ni] = std::move(rec);
                           }
                         }

                         refitBrushHotspotFits(
                           map, brush, permutedFits, allowHotspotIslandChange, false, true);
                         return TransformItem{
                           TransformEntry{
                             FullEntry{&brushNode, NodeContents{std::move(brush)}}},
                           dragInProgress ? &brushNode : nullptr,
                           preDragGeometryId,
                           capturedPreDragFits
                             ? std::optional<HotspotFitVec>{std::move(beforeHotspotFits)}
                             : std::nullopt,
                           dragInProgress
                             ? std::optional<HotspotFitVec>{std::move(permutedFits)}
                             : std::nullopt,
                           geometryEdited};
                       });
            }

            if (pureMoveLockOnly && dragInProgress)
            {
              return Brush::transformFromWithFaceMap(
                       oldBrush, map.worldBounds(), transformation, lockForFace)
                     | kdl::and_then([&](auto&& pair) -> TransformResult {
                         auto& [brush, newToOld] = pair;
                         auto permutedFits = HotspotFitVec(brush.faceCount());
                         for (size_t ni = 0u;
                              ni < newToOld.size() && ni < brush.faceCount();
                              ++ni)
                         {
                           const size_t oi = newToOld[ni];
                           if (
                             oi < beforeHotspotFits.size()
                             && beforeHotspotFits[oi].has_value())
                           {
                             permutedFits[ni] = beforeHotspotFits[oi];
                           }
                         }
                         return TransformItem{
                           TransformEntry{
                             FullEntry{&brushNode, NodeContents{std::move(brush)}}},
                           &brushNode,
                           preDragGeometryId,
                           capturedPreDragFits
                             ? std::optional<HotspotFitVec>{std::move(beforeHotspotFits)}
                             : std::nullopt,
                           std::optional<HotspotFitVec>{std::move(permutedFits)},
                           false};
                       });
            }

            auto transformed =
              pureMoveLockOnly
                ? Brush::transformFrom(
                    oldBrush, map.worldBounds(), transformation, lockForFace)
                : Brush::transformFrom(
                    oldBrush, map.worldBounds(), transformation, lockAlignment);
            return std::move(transformed)
                   | kdl::and_then([&](Brush&& brush) -> TransformResult {
                       return TransformItem{
                         TransformEntry{
                           FullEntry{&brushNode, NodeContents{std::move(brush)}}},
                         (needHotspotCapture && dragInProgress) ? &brushNode : nullptr,
                         preDragGeometryId,
                         capturedPreDragFits
                           ? std::optional<HotspotFitVec>{HotspotFitVec{}}
                           : std::nullopt,
                         (needHotspotCapture && dragInProgress)
                           ? std::optional<HotspotFitVec>{HotspotFitVec{}}
                           : std::nullopt,
                         false};
                     });
          },
          [&](PatchNode& patchNode) -> TransformResult {
            auto patch = patchNode.patch();
            patch.transform(transformation);
            return TransformItem{
              TransformEntry{FullEntry{&patchNode, NodeContents{std::move(patch)}}}};
          }));
      }};
    });

  return map.taskManager().run_tasks_and_wait(tasks) | kdl::fold
    | kdl::transform([&](auto items) {
        auto fullNodes = std::vector<FullEntry>{};
        auto compactNodes = std::vector<CompactEntry>{};
        auto compactTransformNodes = std::vector<CompactTransformSwap>{};
        struct DragCacheUpdate
        {
          BrushNode* brushNode = nullptr;
          uint64_t preGeometryId = 0u;
          std::optional<HotspotFitVec> preFits;
          std::optional<HotspotFitVec> postFits;
          bool geometryEdited = false;
        };
        auto postDragFits = std::vector<DragCacheUpdate>{};
        if (hotspotKeepFitted && dragInProgress)
        {
          postDragFits.reserve(items.size());
        }
        for (auto& item : items)
        {
          if (
            item.hotspotBrush
            && (item.preDragHotspotFits || item.updatedHotspotFits
                || item.hotspotGeometryEdited))
          {
            postDragFits.push_back(DragCacheUpdate{
              item.hotspotBrush,
              item.preDragGeometryId,
              std::move(item.preDragHotspotFits),
              std::move(item.updatedHotspotFits),
              item.hotspotGeometryEdited});
          }
          std::visit(
            kdl::overload(
              [&](FullEntry& full) { fullNodes.push_back(std::move(full)); },
              [&](CompactEntry& compact) {
                compactNodes.push_back(std::move(compact));
              },
              [&](CompactTransformSwap& swap) {
                compactTransformNodes.push_back(std::move(swap));
              }),
            item.entry);
        }
        const bool updated = updateNodeContents(
          map,
          commandName,
          std::move(fullNodes),
          collectContainingGroups(sourceNodes),
          std::move(compactNodes),
          std::move(compactTransformNodes));
        if (updated && hotspotKeepFitted && dragInProgress)
        {
          for (auto& entry : postDragFits)
          {
            if (entry.preGeometryId != 0u && entry.preFits)
            {
              map.storeHotspotDragFits(
                entry.brushNode, entry.preGeometryId, std::move(*entry.preFits));
            }
            if (entry.postFits)
            {
              map.storeHotspotDragFits(
                entry.brushNode,
                entry.brushNode->brush().geometryId(),
                std::move(*entry.postFits));
            }
            if (entry.geometryEdited)
            {
              map.markHotspotDragBrushEdited(entry.brushNode);
            }
          }
        }
        return updated;
      })
    | kdl::value_or(false);
}

} // namespace

bool transformSelection(
  Map& map,
  const std::string& commandName,
  const vm::mat4x4d& transformation,
  const bool allowCompactUndo)
{
  if (map.nodeHandles().anyHandleSelected<VertexHandle>())
  {
    const auto selectedVertexPositions =
      VertexHandle::getPositions(map.nodeHandles().selectedHandles<VertexHandle>());
    const auto vertexCommandName =
      commandName == "Rotate Objects"
        ? kdl::str_plural(
            selectedVertexPositions.size(), "Rotate Brush Vertex", "Rotate Brush Vertices")
      : commandName == "Translate Objects" ? std::string{}
                                           : commandName;
    const auto success =
      transformVertices(map, selectedVertexPositions, transformation, vertexCommandName)
        .success;
    if (success)
    {
      map.pushRepeatableCommand([&map, commandName, transformation, allowCompactUndo]() {
        if (map.nodeHandles().anyHandleSelected<VertexHandle>())
        {
          transformSelection(map, commandName, transformation, allowCompactUndo);
        }
      });
    }
    return success;
  }
  if (map.nodeHandles().anyHandleSelected<EdgeHandle>())
  {
    const auto selectedEdgePositions =
      EdgeHandle::getPositions(map.nodeHandles().selectedHandles<EdgeHandle>());
    const auto edgeCommandName =
      commandName == "Rotate Objects"
        ? kdl::str_plural(
            selectedEdgePositions.size(), "Rotate Brush Edge", "Rotate Brush Edges")
      : commandName == "Translate Objects" ? std::string{}
                                           : commandName;
    const auto success =
      transformEdges(map, selectedEdgePositions, transformation, edgeCommandName);
    if (success)
    {
      map.pushRepeatableCommand([&map, commandName, transformation, allowCompactUndo]() {
        if (map.nodeHandles().anyHandleSelected<EdgeHandle>())
        {
          transformSelection(map, commandName, transformation, allowCompactUndo);
        }
      });
    }
    return success;
  }
  if (map.nodeHandles().anyHandleSelected<FaceHandle>())
  {
    const auto selectedFacePositions =
      FaceHandle::getPositions(map.nodeHandles().selectedHandles<FaceHandle>());
    const auto faceCommandName =
      commandName == "Rotate Objects"
        ? kdl::str_plural(
            selectedFacePositions.size(), "Rotate Brush Face", "Rotate Brush Faces")
      : commandName == "Translate Objects" ? std::string{}
                                           : commandName;
    const auto success =
      transformFaces(map, selectedFacePositions, transformation, faceCommandName);
    if (success)
    {
      map.pushRepeatableCommand([&map, commandName, transformation, allowCompactUndo]() {
        if (map.nodeHandles().anyHandleSelected<FaceHandle>())
        {
          transformSelection(map, commandName, transformation, allowCompactUndo);
        }
      });
    }
    return success;
  }

  const auto success = transformNodes(
    map, map.selection().nodes, commandName, transformation, allowCompactUndo);

  if (success)
  {
    map.pushRepeatableCommand([&map, commandName, transformation, allowCompactUndo]() {
      if (
        !map.nodeHandles().anyHandleSelected<VertexHandle>()
        && !map.nodeHandles().anyHandleSelected<EdgeHandle>()
        && !map.nodeHandles().anyHandleSelected<FaceHandle>())
      {
        transformSelection(map, commandName, transformation, allowCompactUndo);
      }
    });
  }

  return success;
}

bool translateSelection(mdl::Map& map, const vm::vec3d& delta, const bool allowCompactUndo)
{
  return transformSelection(
    map, "Translate Objects", vm::translation_matrix(delta), allowCompactUndo);
}

bool rotateSelection(
  mdl::Map& map,
  const vm::vec3d& center,
  const vm::vec3d& axis,
  const double angle,
  const bool allowCompactUndo)
{
  const auto transformation = vm::translation_matrix(center)
                              * vm::rotation_matrix(axis, angle)
                              * vm::translation_matrix(-center);
  return transformSelection(map, "Rotate Objects", transformation, allowCompactUndo);
}

bool rotateSelectedNodes(
  mdl::Map& map,
  const vm::vec3d& center,
  const vm::vec3d& axis,
  const double angle,
  const bool allowCompactUndo)
{
  const auto transformation = vm::translation_matrix(center)
                              * vm::rotation_matrix(axis, angle)
                              * vm::translation_matrix(-center);

  if (map.selection().hasNodes())
  {
    const auto success = transformNodes(
      map, map.selection().nodes, "Rotate Objects", transformation, allowCompactUndo);
    if (success)
    {
      map.pushRepeatableCommand([&map, center, axis, angle, allowCompactUndo]() {
        rotateSelectedNodes(map, center, axis, angle, allowCompactUndo);
      });
    }
    return success;
  }

  if (map.selection().hasBrushFaces())
  {
    struct CapturedFace
    {
      BrushNode* node = nullptr;
      vm::vec3d center;
      vm::vec3d normal;
    };

    std::vector<Node*> targetNodes;
    std::unordered_set<Node*> seenNodes;
    std::vector<CapturedFace> capturedFaces;
    capturedFaces.reserve(map.selection().brushFaces.size());
    for (const auto& faceHandle : map.selection().brushFaces)
    {
      auto* node = faceHandle.node();
      if (node == nullptr)
      {
        continue;
      }
      if (seenNodes.insert(node).second)
      {
        targetNodes.push_back(node);
      }
      const auto& face = faceHandle.face();
      capturedFaces.push_back(CapturedFace{node, face.center(), face.boundary().normal});
    }

    if (targetNodes.empty())
    {
      return false;
    }

    auto transaction = Transaction{map, "Rotate Objects"};
    deselectAll(map);
    const auto success =
      transformNodes(map, targetNodes, "Rotate Objects", transformation, allowCompactUndo);
    if (!success)
    {
      transaction.cancel();
      return false;
    }

    const auto linear = vm::strip_translation(transformation);
    std::vector<BrushFaceHandle> rotatedFaces;
    rotatedFaces.reserve(capturedFaces.size());
    for (const auto& cf : capturedFaces)
    {
      const auto expectedCenter = transformation * cf.center;
      const auto expectedNormal = vm::normalize(linear * cf.normal);
      const auto& brush = cf.node->brush();
      std::optional<size_t> bestIdx;
      double bestDist = std::numeric_limits<double>::max();
      for (size_t i = 0u; i < brush.faceCount(); ++i)
      {
        const auto& face = brush.face(i);
        if (vm::dot(face.boundary().normal, expectedNormal) > 0.99)
        {
          const double d = vm::distance(face.center(), expectedCenter);
          if (d < bestDist)
          {
            bestDist = d;
            bestIdx = i;
          }
        }
      }
      if (bestIdx)
      {
        rotatedFaces.emplace_back(cf.node, *bestIdx);
      }
    }
    if (!rotatedFaces.empty())
    {
      selectBrushFaces(map, rotatedFaces);
    }

    transaction.commit();
    map.pushRepeatableCommand([&map, center, axis, angle, allowCompactUndo]() {
      rotateSelectedNodes(map, center, axis, angle, allowCompactUndo);
    });
    return true;
  }

  return false;
}

bool scaleSelection(
  mdl::Map& map,
  const vm::bbox3d& oldBBox,
  const vm::bbox3d& newBBox,
  const bool allowCompactUndo)
{
  auto safeOld = oldBBox;
  auto safeNew = newBBox;
  for (size_t i = 0u; i < 3u; ++i)
  {
    const bool oldFlat = safeOld.max[i] - safeOld.min[i] <= 1e-4;
    const bool newFlat = safeNew.max[i] - safeNew.min[i] <= 1e-4;
    if (oldFlat)
    {
      if (!newFlat)
      {
        return false;
      }
      const double oldMid = 0.5 * (safeOld.min[i] + safeOld.max[i]);
      const double newMid = 0.5 * (safeNew.min[i] + safeNew.max[i]);
      safeOld.min[i] = oldMid - 0.5;
      safeOld.max[i] = oldMid + 0.5;
      safeNew.min[i] = newMid - 0.5;
      safeNew.max[i] = newMid + 0.5;
    }
  }
  const auto transformation = vm::scale_bbox_matrix(safeOld, safeNew);
  return transformSelection(map, "Scale Objects", transformation, allowCompactUndo);
}

bool scaleSelection(
  mdl::Map& map,
  const vm::vec3d& center,
  const vm::vec3d& scaleFactors,
  const bool allowCompactUndo)
{
  const auto transformation = vm::translation_matrix(center)
                              * vm::scaling_matrix(scaleFactors)
                              * vm::translation_matrix(-center);
  return transformSelection(map, "Scale Objects", transformation, allowCompactUndo);
}

bool shearSelection(
  mdl::Map& map,
  const vm::bbox3d& box,
  const vm::vec3d& sideToShear,
  const vm::vec3d& delta,
  const bool allowCompactUndo)
{
  const vm::vec3d rawSize = box.size();
  const size_t shearAxis = vm::find_abs_max_component(sideToShear);
  if (rawSize[shearAxis] < 1e-4)
  {
    return false;
  }

  vm::bbox3d safeBox = box;
  for (size_t i = 0u; i < 3u; ++i)
  {
    if (safeBox.max[i] - safeBox.min[i] < 1e-4)
    {
      const double mid = 0.5 * (safeBox.min[i] + safeBox.max[i]);
      safeBox.min[i] = mid - 0.5;
      safeBox.max[i] = mid + 0.5;
    }
  }

  const auto transformation = vm::shear_bbox_matrix(safeBox, sideToShear, delta);
  return transformSelection(map, "Scale Objects", transformation, allowCompactUndo);
}

bool flipSelection(
  mdl::Map& map,
  const vm::vec3d& center,
  const vm::axis::type axis,
  const bool allowCompactUndo)
{
  const auto transformation = vm::translation_matrix(center)
                              * vm::mirror_matrix<double>(axis)
                              * vm::translation_matrix(-center);
  return transformSelection(map, "Flip Objects", transformation, allowCompactUndo);
}

bool canUsePictureDrag(const Map& map, const size_t threshold)
{
  const auto& selection = map.selection();
  if (
    !selection.brushFaces.empty()
    || map.nodeHandles().anyHandleSelected<VertexHandle>()
    || map.nodeHandles().anyHandleSelected<EdgeHandle>()
    || map.nodeHandles().anyHandleSelected<FaceHandle>()
    || selection.allBrushes().size() <= threshold)
  {
    return false;
  }

  auto groupLinkIds = std::unordered_set<std::string>{};
  auto onlyBrushesAndGroups = true;

  const auto visitSelected = kdl::overload(
    [&](auto&&, const WorldNode&) { onlyBrushesAndGroups = false; },
    [&](auto&&, const LayerNode&) { onlyBrushesAndGroups = false; },
    [&](auto&& thisLambda, const GroupNode& groupNode) {
      if (!onlyBrushesAndGroups)
      {
        return;
      }
      if (!groupNode.linkId().empty())
      {
        groupLinkIds.insert(groupNode.linkId());
      }
      groupNode.visitChildren(thisLambda);
    },
    [&](auto&&, const EntityNode&) { onlyBrushesAndGroups = false; },
    [](const BrushNode&) {},
    [&](const PatchNode&) { onlyBrushesAndGroups = false; });

  for (const auto* node : selection.nodes)
  {
    node->accept(visitSelected);
    if (!onlyBrushesAndGroups)
    {
      return false;
    }
  }

  for (const auto* ancestorGroup = map.editorContext().currentGroup();
       ancestorGroup != nullptr;
       ancestorGroup = ancestorGroup->containingGroup())
  {
    if (!ancestorGroup->linkId().empty())
    {
      groupLinkIds.insert(ancestorGroup->linkId());
    }
  }

  if (groupLinkIds.empty() || map.worldNode().groupCount() < 2)
  {
    return true;
  }

  auto counts = std::unordered_map<std::string_view, size_t>{};
  counts.reserve(groupLinkIds.size());
  for (const auto& linkId : groupLinkIds)
  {
    counts.emplace(linkId, 0u);
  }

  auto anyLinked = false;
  map.worldNode().accept(kdl::overload(
    [&](auto&& thisLambda, const WorldNode& worldNode) {
      if (!anyLinked)
      {
        worldNode.visitChildren(thisLambda);
      }
    },
    [&](auto&& thisLambda, const LayerNode& layerNode) {
      if (!anyLinked)
      {
        layerNode.visitChildren(thisLambda);
      }
    },
    [&](auto&& thisLambda, const GroupNode& groupNode) {
      if (anyLinked)
      {
        return;
      }
      if (const auto it = counts.find(groupNode.linkId()); it != counts.end())
      {
        if (++it->second > 1u)
        {
          anyLinked = true;
          return;
        }
      }
      groupNode.visitChildren(thisLambda);
    },
    [](const EntityNode&) {},
    [](const BrushNode&) {},
    [](const PatchNode&) {}));

  return !anyLinked;
}

} // namespace tb::mdl
