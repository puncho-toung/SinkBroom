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

#include "ui/KeyboardShortcutUtils.h"

#include <QKeySequence>

#include "ui/ActionInfo.h"
#include "ui/ToolDescriptor.h"

#include "kd/string_format.h"

#include <algorithm>
#include <filesystem>
#include <initializer_list>
#include <ranges>
#include <string>
#include <string_view>
#include <vector>

namespace tb::ui
{
namespace
{

bool isSupportedShortcutKey(const Qt::Key key)
{
  return key != Qt::Key_CapsLock && key != Qt::Key_NumLock && key != Qt::Key_ScrollLock;
}

std::vector<std::string> lowerPathParts(const std::filesystem::path& path)
{
  auto parts = std::vector<std::string>{};
  for (const auto& comp : path)
  {
    const auto s = kdl::str_to_lower(comp.string());
    if (!s.empty() && s != "/" && s != "\\")
    {
      parts.push_back(s);
    }
  }
  return parts;
}

std::string lowerJoined(const std::vector<std::string>& parts)
{
  std::string out;
  for (size_t i = 0u; i < parts.size(); ++i)
  {
    if (i > 0u)
    {
      out += '/';
    }
    out += parts[i];
  }
  return out;
}

bool containsAny(const std::string& haystack, std::initializer_list<std::string_view> needles)
{
  return std::ranges::any_of(needles, [&](const std::string_view needle) {
    return haystack.find(needle) != std::string::npos;
  });
}

bool startsWithAny(const std::string& str, std::initializer_list<std::string_view> prefixes)
{
  return std::ranges::any_of(prefixes, [&](const std::string_view prefix) {
    return str.starts_with(prefix);
  });
}

} // namespace

bool isSupportedShortcut(const QKeySequence& keySequence)
{
  return std::ranges::all_of(
    std::views::iota(0u, uint(keySequence.count())),
    [&](const auto i) { return isSupportedShortcutKey(keySequence[i].key()); });
}

std::vector<ShortcutCategory> allShortcutCategories()
{
  return {
    ShortcutCategory::All,
    ShortcutCategory::FileAndGeneral,
    ShortcutCategory::EditAndSelection,
    ShortcutCategory::ToolsAndGeometry,
    ShortcutCategory::TransformAndGrid,
    ShortcutCategory::MaterialsAndUv,
    ShortcutCategory::CameraAndView,
    ShortcutCategory::EntitiesAndTags,
  };
}

QString shortcutCategoryLabel(const ShortcutCategory category)
{
  switch (category)
  {
  case ShortcutCategory::All:
    return QStringLiteral("All");
  case ShortcutCategory::FileAndGeneral:
    return QStringLiteral("File & General");
  case ShortcutCategory::EditAndSelection:
    return QStringLiteral("Edit & Selection");
  case ShortcutCategory::ToolsAndGeometry:
    return QStringLiteral("Tools & Geometry");
  case ShortcutCategory::TransformAndGrid:
    return QStringLiteral("Transform & Grid");
  case ShortcutCategory::MaterialsAndUv:
    return QStringLiteral("Materials & UV");
  case ShortcutCategory::CameraAndView:
    return QStringLiteral("Camera & View");
  case ShortcutCategory::EntitiesAndTags:
    return QStringLiteral("Entities & Tags");
  }
  return QStringLiteral("All");
}

ShortcutCategory classifyShortcutCategory(const ActionInfo& actionInfo)
{
  if (const auto explicitCategory = actionInfo.explicitCategory())
  {
    return *explicitCategory;
  }

  if (
    const auto* desc =
      findToolDescriptorByActionPath(actionInfo.keyboardShortcutPreference().path.generic_string()))
  {
    return desc->shortcutCategory;
  }

  switch (actionInfo.type())
  {
  case ActionInfoType::Tag:
  case ActionInfoType::EntityDefinition:
    return ShortcutCategory::EntitiesAndTags;
  case ActionInfoType::Key:
    return ShortcutCategory::CameraAndView;
  case ActionInfoType::Menu:
  case ActionInfoType::View:
    break;
  }

  const auto displayParts = lowerPathParts(actionInfo.displayPath());
  const auto prefParts = lowerPathParts(actionInfo.keyboardShortcutPreference().path);
  const auto displayStr = lowerJoined(displayParts);
  const auto prefStr = lowerJoined(prefParts);

  const std::string c0 = !displayParts.empty() ? displayParts[0] : std::string{};
  const std::string c1 = displayParts.size() > 1u ? displayParts[1] : std::string{};
  const std::string leaf = !displayParts.empty() ? displayParts.back() : std::string{};
  // For ActionInfoType::View ("Map View » <label>"), labels containing '/' (such as
  // "Perform Inset/Subtract") are split into multiple path parts; join everything after
  // "map view" so prefix matching sees the full action label.
  std::string viewLabel = leaf;
  if (c0 == "map view" && displayParts.size() > 1u)
  {
    viewLabel.clear();
    for (size_t i = 1u; i < displayParts.size(); ++i)
    {
      if (i > 1u)
      {
        viewLabel += '/';
      }
      viewLabel += displayParts[i];
    }
  }

  if (actionInfo.type() == ActionInfoType::Menu)
  {
    if (c0 == "file" || c0 == "run" || c0 == "help" || c0 == "debug")
    {
      return ShortcutCategory::FileAndGeneral;
    }

    if (
      c0 == "tools"
      || (c0 == "edit"
          && (c1 == "tools" || c1 == "csg" || c1 == "vertices" || c1 == "patches")))
    {
      return ShortcutCategory::ToolsAndGeometry;
    }

    if ((c0 == "edit" && c1 == "transform") || (c0 == "view" && c1 == "grid"))
    {
      return ShortcutCategory::TransformAndGrid;
    }

    if (
      c0 == "edit"
      && (c1 == "materials" || c1 == "texture lock" || c1 == "uv lock"
          || leaf == "texture lock" || leaf == "uv lock"))
    {
      return ShortcutCategory::MaterialsAndUv;
    }

    if (c0 == "view")
    {
      if (prefStr.starts_with("menu/file/") || leaf == "preferences...")
      {
        return ShortcutCategory::FileAndGeneral;
      }
      return ShortcutCategory::CameraAndView;
    }

    if (c0 == "edit" || c0 == "selection" || c0 == "groups")
    {
      return ShortcutCategory::EditAndSelection;
    }
  }

  // ActionInfoType::View ("Map View » ...") and any remaining paths
  if (
    containsAny(prefStr, {"view filter"})
    || startsWithAny(
      viewLabel,
      {"center camera",
       "focus camera",
       "cycle map view",
       "cycle view",
       "reset camera",
       "move camera",
       "show ",
       "hide ",
       "toggle show",
       "toggle shade",
       "set view"}))
  {
    return ShortcutCategory::CameraAndView;
  }

  if (
    containsAny(viewLabel, {"texture", "uv"}) || containsAny(prefStr, {"texture", "uv"}))
  {
    return ShortcutCategory::MaterialsAndUv;
  }

  if (startsWithAny(
        viewLabel,
        {"create brush",
         "create patch",
         "create curve",
         "commit drawn shape",
         "toggle clip side",
         "perform clip",
         "perform twist",
         "perform inset",
         "decrease sculpt",
         "increase sculpt",
         "cycle sculpt",
         "deactivate current tool",
         "cancel",
         "make structural"}))
  {
    return ShortcutCategory::ToolsAndGeometry;
  }

  if (startsWithAny(
        viewLabel,
        {"move ",
         "duplicate and move",
         "roll ",
         "pitch ",
         "yaw ",
         "flip ",
         "nudge",
         "snap"}))
  {
    return ShortcutCategory::TransformAndGrid;
  }

  if (
    containsAny(displayStr, {"menu/edit/tools", "edit/tools"})
    || containsAny(prefStr, {"menu/edit/tools"}))
  {
    return ShortcutCategory::ToolsAndGeometry;
  }

  return ShortcutCategory::FileAndGeneral;
}

} // namespace tb::ui
