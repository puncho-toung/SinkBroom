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

#include "mdl/Map.h"

#include "Map_local.h"

#include "mdl/EditorContext.h"
#include "mdl/HotspotFitter.h"
#include "mdl/HotspotLibrary.h"

#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace tb::mdl
{
HotspotLibrary& Map::hotspotLibrary()
{
  return *m_hotspotLibrary;
}

const HotspotLibrary& Map::hotspotLibrary() const
{
  return *m_hotspotLibrary;
}

HotspotSessionState& Map::hotspotSessionState()
{
  return m_hotspotSessionState;
}

const HotspotSessionState& Map::hotspotSessionState() const
{
  return m_hotspotSessionState;
}

uint64_t Map::hotspotMapSeed() const
{
  return m_hotspotMapSeed;
}

bool Map::isHotspotIslandEnabled(
  const std::string& sheetKey, const uint32_t islandId) const
{
  return m_hotspotSessionState.isIslandEnabled(sheetKey, islandId);
}

void Map::setHotspotIslandEnabled(
  const std::string& sheetKey, const uint32_t islandId, const bool enabled)
{
  if (m_hotspotSessionState.isIslandEnabled(sheetKey, islandId) != enabled)
  {
    m_hotspotSessionState.setIslandEnabled(sheetKey, islandId, enabled);
    hotspotSessionDidChangeNotifier();
  }
}

bool Map::toggleHotspotIslandEnabled(
  const std::string& sheetKey, const uint32_t islandId)
{
  const bool next = m_hotspotSessionState.toggleIslandEnabled(sheetKey, islandId);
  hotspotSessionDidChangeNotifier();
  return next;
}

bool Map::isHotspotIslandRandomRotation(
  const std::string& sheetKey, const uint32_t islandId) const
{
  return m_hotspotSessionState.isIslandRandomRotation(sheetKey, islandId);
}

void Map::setHotspotIslandRandomRotation(
  const std::string& sheetKey, const uint32_t islandId, const bool enabled)
{
  if (m_hotspotSessionState.isIslandRandomRotation(sheetKey, islandId) != enabled)
  {
    m_hotspotSessionState.setIslandRandomRotation(sheetKey, islandId, enabled);
    hotspotSessionDidChangeNotifier();
  }
}

bool Map::toggleHotspotIslandRandomRotation(
  const std::string& sheetKey, const uint32_t islandId)
{
  const bool next = m_hotspotSessionState.toggleIslandRandomRotation(sheetKey, islandId);
  hotspotSessionDidChangeNotifier();
  return next;
}

void Map::resetHotspotSheetRegions(const std::string& sheetKey)
{
  if (m_hotspotSessionState.disabledIslandCount(sheetKey) > 0u)
  {
    m_hotspotSessionState.resetSheetRegions(sheetKey);
    hotspotSessionDidChangeNotifier();
  }
}

const std::string& Map::selectedHotspotSheetKey() const
{
  return m_hotspotSessionState.selectedSheetKey();
}

void Map::setSelectedHotspotSheetKey(std::string sheetKey)
{
  m_armedPaintSource =
    sheetKey.empty() ? ArmedPaintSource::Material : ArmedPaintSource::HotspotSheet;

  if (m_hotspotSessionState.selectedSheetKey() != sheetKey)
  {
    m_hotspotSessionState.setSelectedSheetKey(std::move(sheetKey));
    hotspotSessionDidChangeNotifier();
  }
}

bool Map::lookupHotspotDragFits(
  const BrushNode* brushNode,
  const uint64_t geometryId,
  std::vector<std::optional<HotspotFittedFaceRecord>>& outRecords) const
{
  if (
    !m_hotspotDragCache || !m_editorContext || !m_editorContext->hotspotDragInProgress()
    || !brushNode || geometryId == 0u)
  {
    return false;
  }
  std::scoped_lock lock{m_hotspotDragCache->mutex};
  const auto it = m_hotspotDragCache->entries.find(brushNode);
  if (it == m_hotspotDragCache->entries.end())
  {
    return false;
  }
  if (it->second.baseId == geometryId)
  {
    outRecords = it->second.baseRecords;
    return true;
  }
  if (it->second.latestId == geometryId)
  {
    outRecords = it->second.latestRecords;
    return true;
  }
  return false;
}

void Map::storeHotspotDragFits(
  const BrushNode* brushNode,
  const uint64_t geometryId,
  std::vector<std::optional<HotspotFittedFaceRecord>> records)
{
  if (
    !m_hotspotDragCache || !m_editorContext || !m_editorContext->hotspotDragInProgress()
    || !brushNode || geometryId == 0u)
  {
    return;
  }
  std::scoped_lock lock{m_hotspotDragCache->mutex};
  auto& entry = m_hotspotDragCache->entries[brushNode];
  if (entry.baseId == 0u)
  {
    entry.baseId = geometryId;
    entry.baseRecords = std::move(records);
    entry.latestId = 0u;
    entry.latestRecords.clear();
  }
  else if (entry.baseId == geometryId)
  {
    entry.baseRecords = std::move(records);
  }
  else
  {
    entry.latestId = geometryId;
    entry.latestRecords = std::move(records);
  }
}

void Map::markHotspotDragBrushEdited(BrushNode* brushNode)
{
  if (
    !m_hotspotDragCache || !m_editorContext || !m_editorContext->hotspotDragInProgress()
    || !brushNode)
  {
    return;
  }
  std::scoped_lock lock{m_hotspotDragCache->mutex};
  m_hotspotDragCache->editedBrushes.insert(brushNode);
}

void Map::clearHotspotDragCache()
{
  if (!m_hotspotDragCache)
  {
    return;
  }
  std::scoped_lock lock{m_hotspotDragCache->mutex};
  m_hotspotDragCache->entries.clear();
  m_hotspotDragCache->editedBrushes.clear();
}

} // namespace tb::mdl
