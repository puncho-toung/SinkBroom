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

#include "ui/RadialMenuConfig.h"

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

const std::vector<RadialWedgeCategoryMeta>& cachedWedgeCategories()
{
  static const auto categories = std::vector<RadialWedgeCategoryMeta>{
    {
      QStringLiteral("geometry"),
      QStringLiteral("Geometry"),
      QStringLiteral("Modeling tools: Shear, Sweep, Bevel, Twist, Bend, Clip/Inset, "
                     "Boolean, Rotate, Scale, Modal Face Extrude, Vertex/Edge/Face, Control Points, "
                     "and Snap Vertices to Grid"),
      QStringLiteral("GeometryTools.svg"),
    },
    {
      QStringLiteral("brush_shape"),
      QStringLiteral("Brush / Shape"),
      QStringLiteral(
        "Freeform brush, procedural shapes (Cuboid, Stairs, Arch, Cylinder, Cone, "
        "Spheres), Bezier Patch, and Curve Shape"),
      QStringLiteral("BrushTool.svg"),
    },
    {
      QStringLiteral("sculpt"),
      QStringLiteral("Sculpt"),
      QStringLiteral("Direct click to activate the Sculpt / Paint tool"),
      QStringLiteral("SculptPaintTool.svg"),
    },
    {
      QStringLiteral("create"),
      QStringLiteral("Create"),
      QStringLiteral("Create point/brush entities, Make Structural, Move to Entity, "
                     "and Select All by classname"),
      QStringLiteral("Add.svg"),
    },
    {
      QStringLiteral("groups"),
      QStringLiteral("Groups"),
      QStringLiteral("Merge/rename groups, add/remove group members, linked group "
                     "operations, and layer actions"),
      QStringLiteral("DuplicateObjects.svg"),
    },
    {
      QStringLiteral("surface"),
      QStringLiteral("Surface"),
      QStringLiteral("Material browser reveal/copy, Material Palette, patch conversion, "
                     "and UV wrapping"),
      QStringLiteral("FaceInspector.svg"),
    },
    {
      QStringLiteral("properties"),
      QStringLiteral("Properties"),
      QStringLiteral("Direct click to open Entity Properties"),
      QStringLiteral("EntityInspector.svg"),
    },
    {
      QStringLiteral("edit"),
      QStringLiteral("Edit / Selection"),
      QStringLiteral("Duplicate, Delete, Cut/Copy/Paste, Flip, Hide, Isolate, and "
                     "Unhide All"),
      QStringLiteral("DuplicateObjects.svg"),
    },
    {
      QStringLiteral("view"),
      QStringLiteral("View / Panels"),
      QStringLiteral("Quick access to Map Inspector, Entity Palette, Material Palette, "
                     "Console, Issues, and Center Camera"),
      QStringLiteral("ViewPreferences.svg"),
    },
  };
  return categories;
}

const std::vector<RadialQuickAccessActionMeta>& cachedQuickAccessActions()
{
  static const auto actions = []() {
    auto list = std::vector<RadialQuickAccessActionMeta>{
      // Default 6 quick-access items (exact order)
      {
        QStringLiteral("properties"),
        QStringLiteral("Properties"),
        QStringLiteral("EntityInspector.svg"),
      },
      {
        QStringLiteral("create_light"),
        QStringLiteral("Create Light"),
        QStringLiteral("LightEditor.svg"),
      },
      {
        QStringLiteral("create_sound"),
        QStringLiteral("Create Sound"),
        QStringLiteral("Add.svg"),
      },
      {
        QStringLiteral("group_objects"),
        QStringLiteral("Group Objects"),
        QStringLiteral("DuplicateObjects.svg"),
      },
      {
        QStringLiteral("ungroup_objects"),
        QStringLiteral("Ungroup Objects"),
        QStringLiteral("DuplicateObjects.svg"),
      },
      {
        QStringLiteral("save_prefab"),
        QStringLiteral("Save Selection as Prefab..."),
        QStringLiteral("Prefabs.svg"),
      },

      // Additional selectable quick-access items
      {
        QStringLiteral("duplicate"),
        QStringLiteral("Duplicate"),
        QStringLiteral("DuplicateObjects.svg"),
      },
      {
        QStringLiteral("delete"),
        QStringLiteral("Delete"),
        QStringLiteral("Remove.svg"),
      },
      {
        QStringLiteral("make_structural"),
        QStringLiteral("Make Structural"),
        QStringLiteral("BrushTool.svg"),
      },
      {
        QStringLiteral("snap_vertices_to_grid"),
        QStringLiteral("Snap Vertices to Grid"),
        QStringLiteral("VertexTool.svg"),
      },
      {
        QStringLiteral("safe_snap_vertices_to_grid"),
        QStringLiteral("Safe Snap Vertices to Grid"),
        QStringLiteral("VertexTool.svg"),
      },
      {
        QStringLiteral("texture_lock"),
        QStringLiteral("Texture Lock"),
        QStringLiteral("AlignmentLock.svg"),
      },
      {
        QStringLiteral("uv_lock"),
        QStringLiteral("UV Lock"),
        QStringLiteral("UVLock.svg"),
      },
      {
        QStringLiteral("face_inspector"),
        QStringLiteral("Material Palette"),
        QStringLiteral("FaceInspector.svg"),
      },
      {
        QStringLiteral("sculpt_tool"),
        QStringLiteral("Sculpt Tool"),
        QStringLiteral("SculptPaintTool.svg"),
      },
      {
        QStringLiteral("clip_tool"),
        QStringLiteral("Clip / Inset Tool"),
        QStringLiteral("ClipTool.svg"),
      },
      {
        QStringLiteral("brush_tool"),
        QStringLiteral("Brush Tool"),
        QStringLiteral("BrushTool.svg"),
      },
      {
        QStringLiteral("curve_shape"),
        QStringLiteral("Curve Shape"),
        QStringLiteral("CurveShapeTool.svg"),
      },
      {
        QStringLiteral("flip_h"),
        QStringLiteral("Flip Horizontally"),
        QStringLiteral("FlipHorizontally.svg"),
      },
      {
        QStringLiteral("flip_v"),
        QStringLiteral("Flip Vertically"),
        QStringLiteral("FlipVertically.svg"),
      },
      {
        QStringLiteral("hide_selected"),
        QStringLiteral("Hide Selected"),
        QStringLiteral("Hidden.svg"),
      },
      {
        QStringLiteral("isolate_selected"),
        QStringLiteral("Isolate Selected"),
        QStringLiteral("Hidden.svg"),
      },
      {
        QStringLiteral("unhide_all"),
        QStringLiteral("Unhide All"),
        QStringLiteral("Hidden.svg"),
      },
      {
        QStringLiteral("center_camera"),
        QStringLiteral("Center Camera on Selection"),
        QStringLiteral("ViewPreferences.svg"),
      },
    };

    auto seen = std::unordered_set<QString>{};
    for (const auto& item : list)
    {
      seen.insert(item.id);
    }

    for (const auto& desc : toolDescriptors())
    {
      if (!desc.showInRadialQuickAccess)
      {
        continue;
      }
      const auto id = QString::fromStdString(desc.id);
      if (seen.insert(id).second)
      {
        list.push_back(RadialQuickAccessActionMeta{
          id,
          QString::fromStdString(desc.label),
          QString::fromStdString(desc.iconFile),
        });
      }
    }

    return list;
  }();
  return actions;
}

bool isValidWedgeCategoryId(const QString& id)
{
  const auto& categories = cachedWedgeCategories();
  return std::ranges::any_of(
    categories, [&](const auto& meta) { return meta.id == id; });
}

bool isValidQuickAccessId(const QString& id)
{
  const auto& actions = cachedQuickAccessActions();
  return std::ranges::any_of(actions, [&](const auto& meta) { return meta.id == id; });
}

QString pickFallbackCategory(
  const std::unordered_set<QString>& usedIds, const size_t slotIndex)
{
  const auto& categories = cachedWedgeCategories();
  for (const auto& meta : categories)
  {
    if (!usedIds.contains(meta.id))
    {
      return meta.id;
    }
  }
  return categories[slotIndex % categories.size()].id;
}

} // namespace

std::vector<RadialWedgeCategoryMeta> radialWedgeCategories()
{
  return cachedWedgeCategories();
}

std::optional<RadialWedgeCategoryMeta> findRadialWedgeCategory(const QString& id)
{
  for (const auto& meta : cachedWedgeCategories())
  {
    if (meta.id == id)
    {
      return meta;
    }
  }
  return std::nullopt;
}

std::vector<RadialQuickAccessActionMeta> radialQuickAccessActions()
{
  return cachedQuickAccessActions();
}

std::optional<RadialQuickAccessActionMeta> findRadialQuickAccessAction(const QString& id)
{
  for (const auto& meta : cachedQuickAccessActions())
  {
    if (meta.id == id)
    {
      return meta;
    }
  }
  return std::nullopt;
}

RadialMenuConfigData defaultRadialMenuConfig()
{
  return RadialMenuConfigData{
    DefaultRadialWedges,
    {
      QStringLiteral("geometry"),
      QStringLiteral("brush_shape"),
      QStringLiteral("sculpt"),
      QStringLiteral("create"),
      QStringLiteral("groups"),
      QStringLiteral("surface"),
    },
    {
      QStringLiteral("properties"),
      QStringLiteral("create_light"),
      QStringLiteral("create_sound"),
      QStringLiteral("group_objects"),
      QStringLiteral("ungroup_objects"),
      QStringLiteral("save_prefab"),
    },
  };
}

RadialMenuConfigData normalizeRadialMenuConfig(RadialMenuConfigData config)
{
  config.wedgeCount = std::clamp(config.wedgeCount, MinRadialWedges, MaxRadialWedges);

  if (config.wedgeCategoryIds.size() > config.wedgeCount)
  {
    config.wedgeCategoryIds.resize(config.wedgeCount);
  }

  auto usedWedgeIds = std::unordered_set<QString>{};
  auto keepSlot = std::vector<bool>(config.wedgeCategoryIds.size(), false);
  for (size_t i = 0u; i < config.wedgeCategoryIds.size(); ++i)
  {
    const auto& id = config.wedgeCategoryIds[i];
    if (isValidWedgeCategoryId(id) && usedWedgeIds.insert(id).second)
    {
      keepSlot[i] = true;
    }
  }

  for (size_t i = 0u; i < config.wedgeCategoryIds.size(); ++i)
  {
    if (!keepSlot[i])
    {
      const auto fallback = pickFallbackCategory(usedWedgeIds, i);
      config.wedgeCategoryIds[i] = fallback;
      usedWedgeIds.insert(fallback);
    }
  }

  while (config.wedgeCategoryIds.size() < config.wedgeCount)
  {
    const auto fallback =
      pickFallbackCategory(usedWedgeIds, config.wedgeCategoryIds.size());
    config.wedgeCategoryIds.push_back(fallback);
    usedWedgeIds.insert(fallback);
  }

  auto normalizedQuickAccess = std::vector<QString>{};
  normalizedQuickAccess.reserve(config.quickAccessIds.size());
  auto seenQuickAccess = std::unordered_set<QString>{};
  for (const auto& rawId : config.quickAccessIds)
  {
    const auto id = rawId.trimmed();
    if (isValidQuickAccessId(id) && seenQuickAccess.insert(id).second)
    {
      normalizedQuickAccess.push_back(id);
    }
  }
  config.quickAccessIds = std::move(normalizedQuickAccess);

  return config;
}

std::string serializeRadialMenuConfig(const RadialMenuConfigData& config)
{
  const auto normalized = normalizeRadialMenuConfig(config);

  QJsonObject root;
  root.insert(
    QStringLiteral("wedgeCount"), static_cast<int>(normalized.wedgeCount));

  QJsonArray wedgesArray;
  for (const auto& id : normalized.wedgeCategoryIds)
  {
    wedgesArray.append(id);
  }
  root.insert(QStringLiteral("wedges"), wedgesArray);

  QJsonArray quickAccessArray;
  for (const auto& id : normalized.quickAccessIds)
  {
    quickAccessArray.append(id);
  }
  root.insert(QStringLiteral("quickAccess"), quickAccessArray);

  const auto bytes = QJsonDocument{root}.toJson(QJsonDocument::Compact);
  return std::string{bytes.constData(), static_cast<size_t>(bytes.size())};
}

RadialMenuConfigData parseRadialMenuConfig(const std::string& raw)
{
  if (raw.empty())
  {
    return defaultRadialMenuConfig();
  }

  QJsonParseError err{};
  const auto doc = QJsonDocument::fromJson(
    QByteArray::fromRawData(raw.data(), static_cast<qsizetype>(raw.size())), &err);
  if (err.error != QJsonParseError::NoError || !doc.isObject())
  {
    return defaultRadialMenuConfig();
  }

  const auto root = doc.object();
  auto defaults = defaultRadialMenuConfig();
  auto result = RadialMenuConfigData{};

  const auto wedgesVal = root.value(QStringLiteral("wedges"));
  const bool hasWedgesArray = wedgesVal.isArray();

  if (const auto countVal = root.value(QStringLiteral("wedgeCount")); countVal.isDouble())
  {
    const int clampedCount = std::clamp(
      countVal.toInt(static_cast<int>(DefaultRadialWedges)),
      static_cast<int>(MinRadialWedges),
      static_cast<int>(MaxRadialWedges));
    result.wedgeCount = static_cast<size_t>(clampedCount);
  }
  else if (hasWedgesArray && !wedgesVal.toArray().isEmpty())
  {
    result.wedgeCount = std::clamp(
      static_cast<size_t>(wedgesVal.toArray().size()), MinRadialWedges, MaxRadialWedges);
  }
  else
  {
    result.wedgeCount = DefaultRadialWedges;
  }

  if (hasWedgesArray)
  {
    for (const auto& item : wedgesVal.toArray())
    {
      result.wedgeCategoryIds.push_back(
        item.isString() ? item.toString().trimmed() : QString{});
    }
  }
  else
  {
    result.wedgeCategoryIds = defaults.wedgeCategoryIds;
  }

  if (
    root.contains(QStringLiteral("quickAccess"))
    && root.value(QStringLiteral("quickAccess")).isArray())
  {
    for (const auto& item : root.value(QStringLiteral("quickAccess")).toArray())
    {
      if (item.isString())
      {
        result.quickAccessIds.push_back(item.toString().trimmed());
      }
    }
  }
  else
  {
    result.quickAccessIds = defaults.quickAccessIds;
  }

  return normalizeRadialMenuConfig(std::move(result));
}

} // namespace tb::ui
