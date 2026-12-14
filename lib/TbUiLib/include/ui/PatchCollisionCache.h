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

#pragma once

#include "mdl/BezierPatch.h"

#include "vm/vec.h"

#include <cstddef>
#include <optional>
#include <unordered_map>
#include <vector>

namespace tb
{
namespace mdl
{
class PatchNode;
}

namespace ui
{

/**
 * Per-view cache of in-game collision polygon edges for selected patches.
 * Entries are keyed by PatchNode address (never dereferenced when stored) and validated
 * against the patch's control grid and explicit subdivisions on each lookup.
 */
class PatchCollisionCache
{
private:
  struct Entry
  {
    size_t pointRowCount = 0;
    size_t pointColumnCount = 0;
    std::vector<mdl::BezierPatch::Point> controlPoints;
    std::optional<mdl::PatchSubdivisions> explicitSubdivisions;
    std::vector<vm::vec3f> edges;
  };

  std::unordered_map<const mdl::PatchNode*, Entry> m_entries;

public:
  const std::vector<vm::vec3f>* findEdges(const mdl::PatchNode& node) const;
  /**
   * The edges the node's entry holds, whether or not they still match its patch; null
   * without an entry. For drawing a patch that could not be computed anew this frame.
   */
  const std::vector<vm::vec3f>* findStaleEdges(const mdl::PatchNode& node) const;
  const std::vector<vm::vec3f>& edges(const mdl::PatchNode& node);

  void keepOnly(const std::vector<mdl::PatchNode*>& selected);
  void clear();
};

} // namespace ui
} // namespace tb
