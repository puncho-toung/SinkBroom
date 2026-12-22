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

#include "ui/ToolSidebarConfig.h"

#include "ui/ToolDescriptor.h"

#include <QByteArray>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include <algorithm>
#include <unordered_set>

namespace tb::ui
{
namespace
{

void removeEmptyIslands(ToolSidebarLayoutConfig& config)
{
  std::erase_if(config.islands, [](const auto& island) { return island.empty(); });
}

} // namespace

std::vector<QString> topToolbarPanelIds()
{
  auto ids = std::vector<QString>{
    QStringLiteral("MapInspector"),
#ifdef TB_ENABLE_LIT_PREVIEW
    QStringLiteral("LitPreview"),
#endif
    QStringLiteral("Issues"),
    QStringLiteral("Console"),
  };
  return ids;
}

bool isTopToolbarPanelId(const QString& panelId)
{
  return panelId == QStringLiteral("MapInspector")
#ifdef TB_ENABLE_LIT_PREVIEW
         || panelId == QStringLiteral("LitPreview")
#endif
         || panelId == QStringLiteral("Issues")
         || panelId == QStringLiteral("Console");
}

std::vector<ToolSidebarEntryMeta> defaultToolSidebarEntryCatalog()
{
  return {
    {QStringLiteral("Terrain"), QStringLiteral("Terrain"), QStringLiteral("Terrain.svg")},
    {QStringLiteral("Prefabs"), QStringLiteral("Prefabs"), QStringLiteral("Prefabs.svg")},
    {QStringLiteral("EntityInspector"),
     QStringLiteral("Entity Palette"),
     QStringLiteral("EntityInspector.svg")},
    {QString::fromLatin1(EntityEditorSidebarEntryId),
     QStringLiteral("Entity Editor..."),
     QStringLiteral("EntityEditor.svg")},
    {QStringLiteral("FaceInspector"),
     QStringLiteral("Material Palette"),
     QStringLiteral("FaceInspector.svg")},
    {QStringLiteral("HotspotInspector"),
     QStringLiteral("Auto-UV Palette"),
     QStringLiteral("HotspotInspector.svg")},
    {QString::fromLatin1(TextureDocSidebarEntryId),
     QStringLiteral("TextureDoc..."),
     QStringLiteral("TextureDoc.svg")},
    {QStringLiteral("LightEditor"),
     QStringLiteral("Light Editor"),
     QStringLiteral("LightEditor.svg")},
    {QStringLiteral("AAS"), QStringLiteral("AAS"), QStringLiteral("Aas.svg")},
  };
}

ToolSidebarLayoutConfig defaultToolSidebarLayout()
{
  return ToolSidebarLayoutConfig{
    {
      {QStringLiteral("Terrain"),
       QStringLiteral("Prefabs"),
       QStringLiteral("EntityInspector"),
       QString::fromLatin1(EntityEditorSidebarEntryId)},
      {QStringLiteral("FaceInspector"),
       QStringLiteral("HotspotInspector"),
       QString::fromLatin1(TextureDocSidebarEntryId)},
      {QStringLiteral("LightEditor"), QStringLiteral("AAS")},
    }};
}

std::string serializeToolSidebarLayout(const ToolSidebarLayoutConfig& config)
{
  auto islandsArray = QJsonArray{};
  for (const auto& island : config.islands)
  {
    if (island.empty())
    {
      continue;
    }
    auto islandArray = QJsonArray{};
    for (const auto& id : island)
    {
      if (!id.isEmpty())
      {
        islandArray.append(id);
      }
    }
    if (!islandArray.isEmpty())
    {
      islandsArray.append(islandArray);
    }
  }

  auto root = QJsonObject{};
  root.insert(QStringLiteral("version"), 1);
  root.insert(QStringLiteral("islands"), islandsArray);

  if (!config.hiddenIds.empty())
  {
    auto hiddenArray = QJsonArray{};
    auto seenHidden = std::unordered_set<QString>{};
    for (const auto& id : config.hiddenIds)
    {
      const auto trimmed = id.trimmed();
      if (!trimmed.isEmpty() && seenHidden.insert(trimmed).second)
      {
        hiddenArray.append(trimmed);
      }
    }
    if (!hiddenArray.isEmpty())
    {
      root.insert(QStringLiteral("hidden"), hiddenArray);
    }
  }

  const auto bytes = QJsonDocument{root}.toJson(QJsonDocument::Compact);
  return std::string{bytes.constData(), static_cast<size_t>(bytes.size())};
}

ToolSidebarLayoutConfig parseToolSidebarLayout(const std::string& raw)
{
  if (raw.empty())
  {
    return defaultToolSidebarLayout();
  }

  QJsonParseError err{};
  const auto doc = QJsonDocument::fromJson(
    QByteArray::fromRawData(raw.data(), static_cast<qsizetype>(raw.size())), &err);
  if (err.error != QJsonParseError::NoError || !doc.isObject())
  {
    return defaultToolSidebarLayout();
  }

  const auto root = doc.object();
  const auto islandsVal = root.value(QStringLiteral("islands"));
  if (!islandsVal.isArray())
  {
    return defaultToolSidebarLayout();
  }

  auto result = ToolSidebarLayoutConfig{};
  auto seen = std::unordered_set<QString>{};
  for (const auto& islandVal : islandsVal.toArray())
  {
    if (!islandVal.isArray())
    {
      continue;
    }
    auto island = std::vector<QString>{};
    for (const auto& entryVal : islandVal.toArray())
    {
      if (!entryVal.isString())
      {
        continue;
      }
      const auto id = entryVal.toString().trimmed();
      if (!id.isEmpty() && seen.insert(id).second)
      {
        island.push_back(id);
      }
    }
    if (!island.empty())
    {
      result.islands.push_back(std::move(island));
    }
  }

  if (result.islands.empty())
  {
    return defaultToolSidebarLayout();
  }

  if (const auto hiddenVal = root.value(QStringLiteral("hidden")); hiddenVal.isArray())
  {
    auto seenHidden = std::unordered_set<QString>{};
    for (const auto& entryVal : hiddenVal.toArray())
    {
      if (!entryVal.isString())
      {
        continue;
      }
      const auto id = entryVal.toString().trimmed();
      if (!id.isEmpty() && seenHidden.insert(id).second)
      {
        result.hiddenIds.push_back(id);
      }
    }
    std::ranges::sort(result.hiddenIds);
  }

  return result;
}

ToolSidebarLayoutConfig reconcileToolSidebarLayout(
  const ToolSidebarLayoutConfig& saved, const std::vector<QString>& registeredIds)
{
  auto registeredSet = std::unordered_set<QString>{};
  registeredSet.reserve(registeredIds.size());
  for (const auto& id : registeredIds)
  {
    if (!id.isEmpty())
    {
      registeredSet.insert(id);
    }
  }

  auto result = ToolSidebarLayoutConfig{};
  auto placed = std::unordered_set<QString>{};
  for (const auto& island : saved.islands)
  {
    auto filtered = std::vector<QString>{};
    for (const auto& id : island)
    {
      if (registeredSet.contains(id) && placed.insert(id).second)
      {
        filtered.push_back(id);
      }
    }
    if (!filtered.empty())
    {
      result.islands.push_back(std::move(filtered));
    }
  }

  if (result.islands.empty())
  {
    const auto fallbackDefault = defaultToolSidebarLayout();
    for (const auto& island : fallbackDefault.islands)
    {
      auto filtered = std::vector<QString>{};
      for (const auto& id : island)
      {
        if (registeredSet.contains(id) && placed.insert(id).second)
        {
          filtered.push_back(id);
        }
      }
      if (!filtered.empty())
      {
        result.islands.push_back(std::move(filtered));
      }
    }
  }

  // Anchored insertion for newly introduced entries: place EntityEditor right after
  // EntityInspector in whichever island currently holds EntityInspector.
  const auto entityEditorId = QString::fromLatin1(EntityEditorSidebarEntryId);
  if (registeredSet.contains(entityEditorId) && !placed.contains(entityEditorId))
  {
    const auto anchorId = QStringLiteral("EntityInspector");
    for (auto& island : result.islands)
    {
      if (const auto anchorIt = std::ranges::find(island, anchorId);
          anchorIt != island.end())
      {
        island.insert(std::next(anchorIt), entityEditorId);
        placed.insert(entityEditorId);
        break;
      }
    }
  }

  for (const auto& id : registeredIds)
  {
    if (!id.isEmpty() && placed.insert(id).second)
    {
      if (result.islands.empty())
      {
        result.islands.emplace_back();
      }
      result.islands.back().push_back(id);
    }
  }

  auto seenHidden = std::unordered_set<QString>{};
  for (const auto& id : saved.hiddenIds)
  {
    if (registeredSet.contains(id) && seenHidden.insert(id).second)
    {
      result.hiddenIds.push_back(id);
    }
  }

  return result;
}

ToolSidebarLayoutConfig moveToolSidebarEntry(
  ToolSidebarLayoutConfig config,
  const QString& entryId,
  size_t targetIsland,
  size_t targetIndex)
{
  if (entryId.isEmpty() || config.islands.empty())
  {
    return config;
  }

  bool found = false;
  size_t srcIsland = 0u;
  size_t srcIndex = 0u;
  for (size_t i = 0u; i < config.islands.size(); ++i)
  {
    const auto it = std::ranges::find(config.islands[i], entryId);
    if (it != config.islands[i].end())
    {
      found = true;
      srcIsland = i;
      srcIndex = static_cast<size_t>(std::distance(config.islands[i].begin(), it));
      config.islands[i].erase(it);
      break;
    }
  }

  if (!found)
  {
    return config;
  }

  if (targetIsland >= config.islands.size())
  {
    targetIsland = config.islands.size() - 1u;
  }

  if (srcIsland == targetIsland && srcIndex < targetIndex && targetIndex > 0u)
  {
    --targetIndex;
  }

  auto& dest = config.islands[targetIsland];
  const size_t clampedIndex = std::min(targetIndex, dest.size());
  dest.insert(dest.begin() + static_cast<std::ptrdiff_t>(clampedIndex), entryId);

  removeEmptyIslands(config);
  return config;
}

ToolSidebarLayoutConfig moveToolSidebarEntryToNewIsland(
  ToolSidebarLayoutConfig config, const QString& entryId, size_t insertIslandIndex)
{
  if (entryId.isEmpty())
  {
    return config;
  }

  bool found = false;
  bool srcWasSingle = false;
  size_t srcIsland = 0u;
  for (size_t i = 0u; i < config.islands.size(); ++i)
  {
    const auto it = std::ranges::find(config.islands[i], entryId);
    if (it != config.islands[i].end())
    {
      found = true;
      srcIsland = i;
      srcWasSingle = (config.islands[i].size() == 1u);
      config.islands[i].erase(it);
      break;
    }
  }

  if (!found)
  {
    return config;
  }

  if (srcWasSingle)
  {
    config.islands.erase(config.islands.begin() + static_cast<std::ptrdiff_t>(srcIsland));
    if (srcIsland < insertIslandIndex && insertIslandIndex > 0u)
    {
      --insertIslandIndex;
    }
  }

  const size_t clampedIsland = std::min(insertIslandIndex, config.islands.size());
  config.islands.insert(
    config.islands.begin() + static_cast<std::ptrdiff_t>(clampedIsland),
    std::vector<QString>{entryId});

  removeEmptyIslands(config);
  return config;
}

bool isToolSidebarEntryHidden(
  const ToolSidebarLayoutConfig& config, const QString& entryId)
{
  return std::ranges::find(config.hiddenIds, entryId) != config.hiddenIds.end();
}

ToolSidebarLayoutConfig setToolSidebarEntryHidden(
  ToolSidebarLayoutConfig config, const QString& entryId, const bool hidden)
{
  if (entryId.isEmpty())
  {
    return config;
  }
  std::erase(config.hiddenIds, entryId);
  if (hidden)
  {
    config.hiddenIds.push_back(entryId);
  }
  std::ranges::sort(config.hiddenIds);
  return config;
}

std::vector<TopToolbarEntryMeta> defaultTopToolbarCatalog()
{
  auto catalog = std::vector<TopToolbarEntryMeta>{
    {QStringLiteral("default_tool"),
     QStringLiteral("Select / Default Tool"),
     QStringLiteral("SelectTool.svg"),
     QStringLiteral("Controls/Map view/Deactivate current tool"),
     true,
     0},
    {QStringLiteral("brush_tool"),
     QStringLiteral("Brush Tool"),
     QStringLiteral("BrushTool.svg"),
     QStringLiteral("Menu/Edit/Tools/Brush Tool"),
     true,
     0},
    {QStringLiteral("patch_tool"),
     QStringLiteral("Bezier Patch Tool"),
     QStringLiteral("PatchTool.svg"),
     QStringLiteral("Menu/Edit/Tools/Bezier Patch Tool"),
     true,
     0},
    {QStringLiteral("clip_tool"),
     QStringLiteral("Clip / Inset Tool"),
     QStringLiteral("ClipTool.svg"),
     QStringLiteral("Menu/Edit/Tools/Clip Tool"),
     true,
     0},
    {QStringLiteral("vertex_tool"),
     QStringLiteral("Vertex Tool"),
     QStringLiteral("VertexTool.svg"),
     QStringLiteral("Menu/Edit/Tools/Vertex Tool"),
     true,
     0},
    {QStringLiteral("edge_tool"),
     QStringLiteral("Edge Tool"),
     QStringLiteral("EdgeTool.svg"),
     QStringLiteral("Menu/Edit/Tools/Edge Tool"),
     true,
     0},
    {QStringLiteral("face_tool"),
     QStringLiteral("Face Tool"),
     QStringLiteral("FaceTool.svg"),
     QStringLiteral("Menu/Edit/Tools/Face Tool"),
     true,
     0},
    {QStringLiteral("sculpt_tool"),
     QStringLiteral("Sculpt / Paint Tool"),
     QStringLiteral("SculptPaintTool.svg"),
     QStringLiteral("Menu/Edit/Tools/Sculpt and Paint Tool"),
     true,
     0},
    {QStringLiteral("control_point_tool"),
     QStringLiteral("Control Point Tool"),
     QStringLiteral("ControlPointTool.svg"),
     QStringLiteral("Menu/Edit/Tools/Control Point Tool"),
     true,
     0},
    {QStringLiteral("rotate_tool"),
     QStringLiteral("Rotate Tool"),
     QStringLiteral("RotateTool.svg"),
     QStringLiteral("Menu/Edit/Tools/Rotate Tool"),
     true,
     0},
    {QStringLiteral("scale_tool"),
     QStringLiteral("Scale Tool"),
     QStringLiteral("ScaleTool.svg"),
     QStringLiteral("Menu/Edit/Tools/Scale Tool"),
     true,
     0},
    {QStringLiteral("geometry_tools"),
     QStringLiteral("Geometry Tools Palette"),
     QStringLiteral("GeometryTools.svg"),
     QStringLiteral("Menu/Edit/Tools/Geometry Tools"),
     true,
     0},
  };

  auto seen = std::unordered_set<QString>{};
  for (const auto& entry : catalog)
  {
    seen.insert(entry.id);
  }

  // Append any additional top-toolbar-eligible tools from the declarative ToolDescriptor registry
  for (const auto& desc : toolDescriptors())
  {
    if (!desc.topToolbarEligible || desc.actionPrefPath.empty())
    {
      continue;
    }
    const auto id = QString::fromStdString(desc.id);
    if (seen.insert(id).second)
    {
      catalog.push_back(TopToolbarEntryMeta{
        id,
        QString::fromStdString(desc.label),
        QString::fromStdString(desc.iconFile),
        QString::fromStdString(desc.actionPrefPath),
        false,
        0,
      });
    }
  }

  // Core edit / transform actions
  const std::vector<TopToolbarEntryMeta> editAndLockEntries = {
    {QStringLiteral("duplicate"),
     QStringLiteral("Duplicate"),
     QStringLiteral("DuplicateObjects.svg"),
     QStringLiteral("Menu/Edit/Duplicate"),
     true,
     1},
    {QStringLiteral("flip_h"),
     QStringLiteral("Flip Horizontally"),
     QStringLiteral("FlipHorizontally.svg"),
     QStringLiteral("Controls/Map view/Flip objects horizontally"),
     true,
     1},
    {QStringLiteral("flip_v"),
     QStringLiteral("Flip Vertically"),
     QStringLiteral("FlipVertically.svg"),
     QStringLiteral("Controls/Map view/Flip objects vertically"),
     true,
     1},
    {QStringLiteral("snap_vertices_to_grid"),
     QStringLiteral("Snap Vertices to Grid"),
     QStringLiteral("VertexTool.svg"),
     QStringLiteral("Menu/Edit/Snap Vertices to Grid"),
     false,
     1},
    {QStringLiteral("safe_snap_vertices_to_grid"),
     QStringLiteral("Safe Snap Vertices to Grid"),
     QStringLiteral("VertexTool.svg"),
     QStringLiteral("Menu/Edit/Safe Snap Vertices to Grid"),
     false,
     1},
    {QStringLiteral("texture_lock"),
     QStringLiteral("Texture Lock"),
     QStringLiteral("AlignmentLock.svg"),
     QStringLiteral("Menu/Edit/Texture Lock"),
     true,
     2},
    {QStringLiteral("uv_lock"),
     QStringLiteral("UV Lock"),
     QStringLiteral("UVLock.svg"),
     QStringLiteral("Menu/Edit/UV Lock"),
     true,
     2},
  };
  for (const auto& entry : editAndLockEntries)
  {
    if (seen.insert(entry.id).second)
    {
      catalog.push_back(entry);
    }
  }

  return catalog;
}

TopToolbarLayoutConfig defaultTopToolbarLayout()
{
  const auto catalog = defaultTopToolbarCatalog();
  auto config = TopToolbarLayoutConfig{};
  config.order.reserve(catalog.size());
  for (const auto& entry : catalog)
  {
    config.order.push_back(entry.id);
    if (!entry.visibleByDefault)
    {
      config.hiddenIds.push_back(entry.id);
    }
  }
  std::ranges::sort(config.hiddenIds);
  return config;
}

std::string serializeTopToolbarLayout(const TopToolbarLayoutConfig& config)
{
  auto orderArray = QJsonArray{};
  auto seenOrder = std::unordered_set<QString>{};
  for (const auto& id : config.order)
  {
    const auto trimmed = id.trimmed();
    if (!trimmed.isEmpty() && seenOrder.insert(trimmed).second)
    {
      orderArray.append(trimmed);
    }
  }

  auto hiddenArray = QJsonArray{};
  auto seenHidden = std::unordered_set<QString>{};
  for (const auto& id : config.hiddenIds)
  {
    const auto trimmed = id.trimmed();
    if (!trimmed.isEmpty() && seenHidden.insert(trimmed).second)
    {
      hiddenArray.append(trimmed);
    }
  }

  auto root = QJsonObject{};
  root.insert(QStringLiteral("version"), 1);
  root.insert(QStringLiteral("order"), orderArray);
  root.insert(QStringLiteral("hidden"), hiddenArray);

  const auto bytes = QJsonDocument{root}.toJson(QJsonDocument::Compact);
  return std::string{bytes.constData(), static_cast<size_t>(bytes.size())};
}

TopToolbarLayoutConfig parseTopToolbarLayout(const std::string& raw)
{
  const auto catalog = defaultTopToolbarCatalog();
  if (raw.empty())
  {
    return defaultTopToolbarLayout();
  }

  QJsonParseError err{};
  const auto doc = QJsonDocument::fromJson(
    QByteArray::fromRawData(raw.data(), static_cast<qsizetype>(raw.size())), &err);
  if (err.error != QJsonParseError::NoError || !doc.isObject())
  {
    return defaultTopToolbarLayout();
  }

  const auto root = doc.object();
  const auto orderVal = root.value(QStringLiteral("order"));
  if (!orderVal.isArray())
  {
    return defaultTopToolbarLayout();
  }

  auto parsed = TopToolbarLayoutConfig{};
  auto seenOrder = std::unordered_set<QString>{};
  for (const auto& entryVal : orderVal.toArray())
  {
    if (!entryVal.isString())
    {
      continue;
    }
    const auto id = entryVal.toString().trimmed();
    if (!id.isEmpty() && seenOrder.insert(id).second)
    {
      parsed.order.push_back(id);
    }
  }

  if (const auto hiddenVal = root.value(QStringLiteral("hidden")); hiddenVal.isArray())
  {
    auto seenHidden = std::unordered_set<QString>{};
    for (const auto& entryVal : hiddenVal.toArray())
    {
      if (!entryVal.isString())
      {
        continue;
      }
      const auto id = entryVal.toString().trimmed();
      if (!id.isEmpty() && seenHidden.insert(id).second)
      {
        parsed.hiddenIds.push_back(id);
      }
    }
  }

  if (parsed.order.empty())
  {
    return defaultTopToolbarLayout();
  }
  return reconcileTopToolbarLayout(parsed, catalog);
}

TopToolbarLayoutConfig reconcileTopToolbarLayout(
  const TopToolbarLayoutConfig& saved, const std::vector<TopToolbarEntryMeta>& catalog)
{
  auto catalogIds = std::unordered_set<QString>{};
  catalogIds.reserve(catalog.size());
  for (const auto& meta : catalog)
  {
    if (!meta.id.isEmpty())
    {
      catalogIds.insert(meta.id);
    }
  }

  auto result = TopToolbarLayoutConfig{};
  auto placed = std::unordered_set<QString>{};
  for (const auto& id : saved.order)
  {
    if (catalogIds.contains(id) && placed.insert(id).second)
    {
      result.order.push_back(id);
    }
  }

  auto savedHidden = std::unordered_set<QString>{};
  for (const auto& id : saved.hiddenIds)
  {
    if (catalogIds.contains(id) && savedHidden.insert(id).second)
    {
      result.hiddenIds.push_back(id);
    }
  }

  // Newly added catalog entries not present in `saved.order` get appended with their default visibility
  for (const auto& meta : catalog)
  {
    if (!meta.id.isEmpty() && placed.insert(meta.id).second)
    {
      result.order.push_back(meta.id);
      if (!meta.visibleByDefault && savedHidden.insert(meta.id).second)
      {
        result.hiddenIds.push_back(meta.id);
      }
    }
  }

  std::ranges::sort(result.hiddenIds);
  return result;
}

bool isTopToolbarEntryHidden(
  const TopToolbarLayoutConfig& config, const QString& entryId)
{
  return std::ranges::find(config.hiddenIds, entryId) != config.hiddenIds.end();
}

TopToolbarLayoutConfig setTopToolbarEntryHidden(
  TopToolbarLayoutConfig config, const QString& entryId, const bool hidden)
{
  if (entryId.isEmpty())
  {
    return config;
  }
  std::erase(config.hiddenIds, entryId);
  if (hidden)
  {
    config.hiddenIds.push_back(entryId);
  }
  std::ranges::sort(config.hiddenIds);
  return config;
}

TopToolbarLayoutConfig moveTopToolbarEntry(
  TopToolbarLayoutConfig config, const QString& entryId, size_t targetIndex)
{
  if (entryId.isEmpty() || config.order.empty())
  {
    return config;
  }
  const auto it = std::ranges::find(config.order, entryId);
  if (it == config.order.end())
  {
    return config;
  }
  config.order.erase(it);
  const size_t clamped = std::min(targetIndex, config.order.size());
  config.order.insert(config.order.begin() + static_cast<std::ptrdiff_t>(clamped), entryId);
  return config;
}

int computeTopToolbarViewportSpacerWidth(
  const int viewportLeftInToolbar,
  const int toolbarWidth,
  const int leftContentRight,
  const bool anyLeftOverflowed,
  const int rightGroupWidth,
  const int postSpacerSpacing,
  const int rightMargin)
{
  if (anyLeftOverflowed || leftContentRight <= 0 || toolbarWidth <= 0)
  {
    return 0;
  }
  const int maxSpacer = std::max(
    0,
    toolbarWidth - leftContentRight - postSpacerSpacing - rightGroupWidth
      - std::max(0, rightMargin) - 2);
  return std::clamp(viewportLeftInToolbar - leftContentRight, 0, maxSpacer);
}

} // namespace tb::ui
