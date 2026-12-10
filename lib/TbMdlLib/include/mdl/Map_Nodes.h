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

#pragma once

#include "mdl/BezierPatch.h"
#include "mdl/Brush.h"
#include "mdl/CompactBrushState.h"
#include "mdl/NodeContents.h"
#include "mdl/SwapNodeContentsCommand.h"

#include "kd/flat_map.h"

#include <cstdint>
#include <vector>

namespace tb::mdl
{
class BrushNode;
class GroupNode;
class Map;
class Node;
class PatchNode;
class TagMatcherCallback;

/**
 * Suggests a parent to use for new nodes.
 *
 * If reference nodes are given, return the parent (either a group, if there is one,
 * otherwise the layer) of the first node in the given vector.
 *
 * Otherwise, returns the current group if one is open, otherwise the current layer.
 */
Node& parentForNodes(const Map& map, const std::vector<Node*>& nodes = {});

std::vector<Node*> addNodes(
  Map& map, const kdl::flat_map<Node*, std::vector<Node*>>& nodes);

void duplicateSelectedNodes(Map& map);

bool reparentNodes(Map& map, const kdl::flat_map<Node*, std::vector<Node*>>& nodesToAdd);

/**
 * Returns whether nodes is non-empty, consists solely of geometry nodes (brush or
 * patch nodes), and at least one of them is not structural (see makeStructural).
 */
bool canMakeStructural(const Map& map, const std::vector<Node*>& nodes);

/**
 * Makes every geometry node (brush or patch node) in nodes structural: moves it out of
 * any owning entity node (to the group/layer that would otherwise contain it, via
 * parentForNodes), and disables every smart tag currently matching it (and, for
 * brushes, matching any of its faces).
 *
 * Non-geometry nodes in nodes are ignored, not rejected.
 *
 * Returns false without committing a transaction if nodes contains no geometry nodes,
 * or if none of them needed any change.
 */
bool makeStructural(
  Map& map, const std::vector<Node*>& nodes, TagMatcherCallback& callback);

/**
 * Moves every geometry node (brush or patch node) in nodes to become a child of
 * newParent. Nodes already parented under newParent are skipped. Non-geometry nodes in
 * nodes are ignored.
 *
 * Deselects all nodes beforehand and selects the moved nodes on success.
 *
 * Returns false without committing a transaction if no node ended up being moved.
 */
bool moveToEntity(Map& map, const std::vector<Node*>& nodes, Node& newParent);

void removeNodes(Map& map, const std::vector<Node*>& nodes);
void removeSelectedNodes(Map& map);

bool updateNodeContents(
  Map& map,
  const std::string& commandName,
  std::vector<std::pair<Node*, NodeContents>> nodesToSwap,
  std::vector<GroupNode*> changedLinkedGroups,
  std::vector<std::pair<BrushNode*, CompactBrushState>> compactNodesToSwap = {},
  std::vector<CompactTransformSwap> compactTransformSwaps = {});
bool updateNodeContents(
  Map& map,
  const std::string& commandName,
  std::vector<std::pair<Node*, NodeContents>> nodesToSwap);

/**
 * Applies a single stroke step for sculpt/paint tools (ES B6), coalescing touched
 * brushes sharing `strokeId` into one compact-undo entry keeping only pre-stroke faces.
 */
bool applyBrushStrokeStep(
  Map& map,
  const std::string& commandName,
  uint64_t strokeId,
  std::vector<std::pair<BrushNode*, Brush>> updatedBrushes,
  std::vector<GroupNode*> changedLinkedGroups);

bool applyGeometryStrokeStep(
  Map& map,
  const std::string& commandName,
  uint64_t strokeId,
  std::vector<std::pair<BrushNode*, Brush>> updatedBrushes,
  std::vector<std::pair<PatchNode*, BezierPatch>> updatedPatches,
  std::vector<GroupNode*> changedLinkedGroups);

} // namespace tb::mdl
