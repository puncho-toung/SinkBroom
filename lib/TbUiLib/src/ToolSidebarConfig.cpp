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
         || panelId == QStringLiteral("LitPreview")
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
    {QStringLiteral("FaceInspector"),
     QStringLiteral("Face Inspector"),
     QStringLiteral("FaceInspector.svg")},
    {QStringLiteral("HotspotInspector"),
     QStringLiteral("Hotspot Inspector"),
     QStringLiteral("HotspotInspector.svg")},
    {QString::fromLatin1(TextureDocSidebarEntryId),
     QStringLiteral("TextureDoc..."),
     QStringLiteral("TextureDoc.svg")},
    {QStringLiteral("LightEditor"),
     QStringLiteral("Light Editor"),
     QStringLiteral("LightEditor.svg")},
    {QStringLiteral("AAS"), QStringLiteral("AAS"), QString{}},
  };
}

ToolSidebarLayoutConfig defaultToolSidebarLayout()
{
  return ToolSidebarLayoutConfig{
    {
      {QStringLiteral("Terrain"),
       QStringLiteral("Prefabs"),
       QStringLiteral("EntityInspector")},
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
