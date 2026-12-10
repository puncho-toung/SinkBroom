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

#include "mdl/BrushStrokeCommand.h"

#include "base/Logger.h"
#include "base/Notifier.h"
#include "mdl/BrushNode.h"
#include "mdl/Map.h"
#include "mdl/Node.h"
#include "mdl/PatchNode.h"

#include "kd/contracts.h"
#include "kd/result_fold.h"
#include "kd/task_manager.h"

#include <algorithm>
#include <functional>
#include <string_view>

namespace tb::mdl
{
namespace
{

std::vector<BrushFace> snapshotDetachedFaces(const Brush& brush)
{
  auto faces = brush.faces();
  for (auto& face : faces)
  {
    face.unsetMaterial();
    face.clearTags();
  }
  return faces;
}

BezierPatch snapshotDetachedPatch(const BezierPatch& patch)
{
  auto copy = patch;
  copy.setMaterial(nullptr);
  return copy;
}

bool brushMaterialNamesMatch(const Brush& lhs, const Brush& rhs)
{
  if (lhs.faceCount() != rhs.faceCount())
  {
    return false;
  }
  const auto n = lhs.faceCount();
  bool exactOrder = true;
  for (size_t i = 0u; i < n; ++i)
  {
    if (lhs.face(i).materialName() != rhs.face(i).materialName())
    {
      exactOrder = false;
      break;
    }
  }
  if (exactOrder)
  {
    return true;
  }

  auto lhsNames = std::vector<std::string_view>{};
  auto rhsNames = std::vector<std::string_view>{};
  lhsNames.reserve(n);
  rhsNames.reserve(n);
  for (size_t i = 0u; i < n; ++i)
  {
    lhsNames.push_back(lhs.face(i).materialName());
    rhsNames.push_back(rhs.face(i).materialName());
  }
  std::ranges::sort(lhsNames);
  std::ranges::sort(rhsNames);
  return lhsNames == rhsNames;
}

} // namespace

BrushStrokeCommand::BrushStrokeCommand(
  std::string name,
  const uint64_t strokeId,
  std::vector<std::pair<BrushNode*, Brush>> updatedBrushes,
  std::vector<std::pair<PatchNode*, BezierPatch>> updatedPatches)
  : UpdateLinkedGroupsCommandBase{std::move(name), true}
  , m_strokeId{strokeId}
{
  m_entries.reserve(updatedBrushes.size());
  m_entryIndex.reserve(updatedBrushes.size());
  for (auto& [brushNode, newBrush] : updatedBrushes)
  {
    contract_pre(brushNode != nullptr);
    const size_t idx = m_entries.size();
    m_entryIndex.emplace(brushNode, idx);
    m_entries.push_back(StrokeEntry{brushNode, {}, std::move(newBrush)});
  }

  m_patchEntries.reserve(updatedPatches.size());
  m_patchEntryIndex.reserve(updatedPatches.size());
  for (auto& [patchNode, newPatch] : updatedPatches)
  {
    contract_pre(patchNode != nullptr);
    const size_t idx = m_patchEntries.size();
    m_patchEntryIndex.emplace(patchNode, idx);
    m_patchEntries.push_back(
      PatchStrokeEntry{patchNode, std::nullopt, std::move(newPatch)});
  }
}

BrushStrokeCommand::~BrushStrokeCommand() = default;

uint64_t BrushStrokeCommand::strokeId() const
{
  return m_strokeId;
}

size_t BrushStrokeCommand::entryCount() const
{
  return m_entries.size();
}

size_t BrushStrokeCommand::patchEntryCount() const
{
  return m_patchEntries.size();
}

bool BrushStrokeCommand::doPerformDo(Map& map)
{
  if (m_entries.empty() && m_patchEntries.empty())
  {
    return true;
  }

  const bool hasPending =
    (!m_entries.empty() && m_entries.front().pendingBrush.has_value())
    || (!m_patchEntries.empty() && m_patchEntries.front().pendingPatch.has_value());

  if (hasPending)
  {
    std::vector<Node*> nodes;
    nodes.reserve(m_entries.size() + m_patchEntries.size());
    bool preserveNodeIndex = true;
    for (const auto& entry : m_entries)
    {
      contract_pre(entry.pendingBrush.has_value());
      nodes.push_back(entry.brushNode);
      if (preserveNodeIndex
          && !brushMaterialNamesMatch(entry.brushNode->brush(), *entry.pendingBrush))
      {
        preserveNodeIndex = false;
      }
    }
    for (const auto& pEntry : m_patchEntries)
    {
      contract_pre(pEntry.pendingPatch.has_value());
      nodes.push_back(pEntry.patchNode);
      if (preserveNodeIndex
          && pEntry.patchNode->patch().materialName() != pEntry.pendingPatch->materialName())
      {
        preserveNodeIndex = false;
      }
    }

    Map::ScopedPreserveNodeIndex preserveNodeIndexScope{map, preserveNodeIndex};
    auto notifyNodes =
      NotifyBeforeAndAfter{map.nodesWillChangeNotifier, map.nodesDidChangeNotifier, nodes};

    for (auto& entry : m_entries)
    {
      entry.storedFaces = snapshotDetachedFaces(entry.brushNode->brush());
      (void)entry.brushNode->setBrush(std::move(*entry.pendingBrush));
      entry.pendingBrush.reset();
    }
    for (auto& pEntry : m_patchEntries)
    {
      pEntry.storedPatch = snapshotDetachedPatch(
        pEntry.patchNode->setPatch(std::move(*pEntry.pendingPatch)));
      pEntry.pendingPatch.reset();
    }
    return true;
  }

  return doSwapFaces(map);
}

bool BrushStrokeCommand::doPerformUndo(Map& map)
{
  return doSwapFaces(map);
}

bool BrushStrokeCommand::doCollateWith(UndoableCommand& command)
{
  auto* other = dynamic_cast<BrushStrokeCommand*>(&command);
  if (!other || m_strokeId == 0u || m_strokeId != other->m_strokeId)
  {
    return false;
  }

  // First-seen stored state for already-touched nodes already records their pre-stroke
  // state; only nodes touched for the first time in `other` need appending.
  for (auto& otherEntry : other->m_entries)
  {
    if (!m_entryIndex.contains(otherEntry.brushNode))
    {
      const size_t idx = m_entries.size();
      m_entryIndex.emplace(otherEntry.brushNode, idx);
      m_entries.push_back(std::move(otherEntry));
    }
  }
  for (auto& otherPatchEntry : other->m_patchEntries)
  {
    if (!m_patchEntryIndex.contains(otherPatchEntry.patchNode))
    {
      const size_t idx = m_patchEntries.size();
      m_patchEntryIndex.emplace(otherPatchEntry.patchNode, idx);
      m_patchEntries.push_back(std::move(otherPatchEntry));
    }
  }
  return true;
}

bool BrushStrokeCommand::doSwapFaces(Map& map)
{
  if (m_entries.empty() && m_patchEntries.empty())
  {
    return true;
  }

  std::vector<Brush> rebuiltBrushes;
  if (!m_entries.empty())
  {
    const auto& worldBounds = map.worldBounds();
    auto tasks = std::vector<std::function<Result<Brush>()>>{};
    tasks.reserve(m_entries.size());
    for (const auto& entry : m_entries)
    {
      const auto* entryPtr = &entry;
      tasks.emplace_back([entryPtr, worldBounds]() {
        return Brush::create(worldBounds, entryPtr->storedFaces);
      });
    }

    auto rebuilt = map.taskManager().run_tasks_and_wait(std::move(tasks)) | kdl::fold;
    if (rebuilt.is_error())
    {
      std::visit(
        [&](const auto& err) {
          map.logger().error() << "BrushStrokeCommand rebuild failed: " << err.msg;
        },
        rebuilt.error());
      return false;
    }

    rebuiltBrushes = std::move(rebuilt.value());
    contract_assert(rebuiltBrushes.size() == m_entries.size());
  }

  std::vector<Node*> nodes;
  nodes.reserve(m_entries.size() + m_patchEntries.size());
  bool preserveNodeIndex = true;
  for (size_t i = 0u; i < m_entries.size(); ++i)
  {
    nodes.push_back(m_entries[i].brushNode);
    if (preserveNodeIndex
        && !brushMaterialNamesMatch(m_entries[i].brushNode->brush(), rebuiltBrushes[i]))
    {
      preserveNodeIndex = false;
    }
  }
  for (const auto& pEntry : m_patchEntries)
  {
    contract_pre(pEntry.storedPatch.has_value());
    nodes.push_back(pEntry.patchNode);
    if (preserveNodeIndex
        && pEntry.patchNode->patch().materialName() != pEntry.storedPatch->materialName())
    {
      preserveNodeIndex = false;
    }
  }

  Map::ScopedPreserveNodeIndex preserveNodeIndexScope{map, preserveNodeIndex};
  auto notifyNodes =
    NotifyBeforeAndAfter{map.nodesWillChangeNotifier, map.nodesDidChangeNotifier, nodes};

  for (size_t i = 0u; i < m_entries.size(); ++i)
  {
    m_entries[i].storedFaces = snapshotDetachedFaces(m_entries[i].brushNode->brush());
    (void)m_entries[i].brushNode->setBrush(std::move(rebuiltBrushes[i]));
  }
  for (auto& pEntry : m_patchEntries)
  {
    auto prevPatch = pEntry.patchNode->setPatch(std::move(*pEntry.storedPatch));
    pEntry.storedPatch = snapshotDetachedPatch(prevPatch);
  }
  return true;
}

} // namespace tb::mdl
