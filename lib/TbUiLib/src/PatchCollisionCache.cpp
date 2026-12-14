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

#include "ui/PatchCollisionCache.h"

#include "mdl/PatchNode.h"
#include "ui/PatchCollision.h"

#include <unordered_set>
#include <utility>

namespace tb::ui
{
namespace
{

bool matchesPatch(
  const size_t pointRowCount,
  const size_t pointColumnCount,
  const std::vector<mdl::BezierPatch::Point>& controlPoints,
  const std::optional<mdl::PatchSubdivisions>& explicitSubdivisions,
  const mdl::BezierPatch& patch)
{
  return pointRowCount == patch.pointRowCount()
         && pointColumnCount == patch.pointColumnCount()
         && explicitSubdivisions == patch.explicitSubdivisions()
         && controlPoints == patch.controlPoints();
}

} // namespace

const std::vector<vm::vec3f>* PatchCollisionCache::findEdges(
  const mdl::PatchNode& node) const
{
  const auto it = m_entries.find(&node);
  if (it == m_entries.end())
  {
    return nullptr;
  }

  const auto& entry = it->second;
  const auto& patch = node.patch();
  if (!matchesPatch(
        entry.pointRowCount,
        entry.pointColumnCount,
        entry.controlPoints,
        entry.explicitSubdivisions,
        patch))
  {
    return nullptr;
  }

  return &entry.edges;
}

const std::vector<vm::vec3f>* PatchCollisionCache::findStaleEdges(
  const mdl::PatchNode& node) const
{
  const auto it = m_entries.find(&node);
  return it != m_entries.end() ? &it->second.edges : nullptr;
}

const std::vector<vm::vec3f>& PatchCollisionCache::edges(const mdl::PatchNode& node)
{
  if (const auto* cached = findEdges(node))
  {
    return *cached;
  }

  const auto& patch = node.patch();
  auto entry = Entry{
    patch.pointRowCount(),
    patch.pointColumnCount(),
    patch.controlPoints(),
    patch.explicitSubdivisions(),
    patchCollisionEdges(patch),
  };
  return m_entries.insert_or_assign(&node, std::move(entry)).first->second.edges;
}

void PatchCollisionCache::keepOnly(const std::vector<mdl::PatchNode*>& selected)
{
  if (m_entries.empty())
  {
    return;
  }

  if (selected.empty())
  {
    m_entries.clear();
    return;
  }

  const auto selectedSet =
    std::unordered_set<const mdl::PatchNode*>{selected.begin(), selected.end()};
  std::erase_if(
    m_entries, [&](const auto& pair) { return !selectedSet.contains(pair.first); });
}

void PatchCollisionCache::clear()
{
  m_entries.clear();
}

} // namespace tb::ui
