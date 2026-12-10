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

#pragma once

#include "base/Notifier.h"
#include "mdl/NodeTree.h"
#include "ui/Tool.h"

#include "vm/bbox.h"
#include "vm/mat.h"
#include "vm/vec.h"

#include <array>
#include <unordered_set>
#include <vector>

namespace tb
{
namespace gl
{
class Camera;
} // namespace gl

namespace mdl
{
class EditorContext;
class GroupNode;
class Node;
class WorldNode;
} // namespace mdl

namespace ui
{
class MapDocument;

enum class MarqueeMode
{
  Touch,
  Enclose
};

enum class MarqueeOp
{
  Replace,
  Add,
  Subtract
};

/**
 * Screen-space marquee rectangle projected into clip-space frustum planes for
 * hierarchical BVH culling and 8-corner screen-box classification.
 */
class ScreenMarqueeFrustum
{
private:
  bool m_valid = false;
  double m_ndcMinX = 0.0;
  double m_ndcMaxX = 0.0;
  double m_ndcMinY = 0.0;
  double m_ndcMaxY = 0.0;
  vm::mat4x4d m_viewProj;
  std::array<vm::vec4d, 6> m_planes{};

public:
  ScreenMarqueeFrustum() = default;
  ScreenMarqueeFrustum(
    const gl::Camera& camera,
    const vm::vec2f& fromWindow,
    const vm::vec2f& toWindow);

  bool valid() const;
  double ndcMinX() const;
  double ndcMaxX() const;
  double ndcMinY() const;
  double ndcMaxY() const;
  mdl::TreeOverlap classifyBounds(const vm::bbox3d& bounds) const;
  bool matchesBounds(const vm::bbox3d& bounds, MarqueeMode mode) const;
  bool containsProjectedPoint(const vm::vec3d& worldPoint) const;
};

/**
 * Checks whether `target` has at least one visible (unoccluded) sample point inside the
 * 3D marquee frustum. Always returns true in orthographic (2D) views.
 */
bool isNodeVisibleInMarquee(
  const mdl::Node& target,
  const gl::Camera& camera,
  const ScreenMarqueeFrustum& frustum,
  const mdl::WorldNode& worldNode,
  const mdl::EditorContext& editorContext);

/**
 * Resolves a BVH leaf to its selectable outermost target (closed GroupNode or node)
 * and tests/deduplicates it against the active marquee frustum, mode, and operation.
 * Returns nullptr if the candidate does not match or has already been emitted.
 */
mdl::Node* evaluateMarqueeLeafCandidate(
  mdl::Node* leaf,
  bool fullyInside,
  const ScreenMarqueeFrustum& frustum,
  MarqueeMode mode,
  MarqueeOp op,
  const mdl::EditorContext& editorContext,
  std::unordered_set<const mdl::GroupNode*>& visitedGroups,
  std::unordered_set<mdl::Node*>& matchedSet);

/**
 * Default resting RTS marquee selection tool (SEL-0..SEL-3).
 */
class MarqueeSelectTool : public Tool
{
private:
  MapDocument& m_document;

public:
  Notifier<bool> encloseModeDidChangeNotifier;

public:
  explicit MarqueeSelectTool(MapDocument& document);

  bool enclose() const;
  void setEnclose(bool enclose);
  void toggleEnclose();
  MarqueeMode mode() const;

  bool visibleOnly() const;
  void setVisibleOnly(bool visibleOnly);

  std::vector<mdl::Node*> evaluateNodes(
    const gl::Camera& camera,
    const vm::vec2f& fromWindow,
    const vm::vec2f& toWindow,
    MarqueeOp op = MarqueeOp::Replace) const;
};

} // namespace ui
} // namespace tb
