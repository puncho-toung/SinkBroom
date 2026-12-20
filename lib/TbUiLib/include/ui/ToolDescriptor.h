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

#include "ui/KeyboardShortcutUtils.h"

#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace tb::ui
{
class MapViewToolBox;

enum class ToolActivationKind
{
  /** Operates on selected geometry; can be armed with nothing selected. */
  Manipulation,
  /** Draws or creates new geometry; empty-space clicks/drags belong to the tool. */
  Creation,
  /** Mode toggle or palette-driven tool. */
  ModeToggle,
};

/**
 * Declarative registry entry for an interactive viewport tool.
 *
 * Centralizes tool identity, UI metadata, shortcut classification, radial menu
 * integration, top-toolbar eligibility, and idempotent arm/toggle hooks so future
 * tools can register in one place.
 */
struct ToolDescriptor
{
  std::string id;
  std::string label;
  std::string iconFile;
  std::string actionPrefPath;
  ShortcutCategory shortcutCategory = ShortcutCategory::ToolsAndGeometry;
  ToolActivationKind activationKind = ToolActivationKind::Manipulation;
  std::string radialCategoryId;
  bool showInRadialQuickAccess = true;
  bool topToolbarEligible = true;

  std::function<bool(const MapViewToolBox&)> isActive;
  std::function<bool(const MapViewToolBox&)> canActivate;
  std::function<void(MapViewToolBox&)> arm;
  std::function<void(MapViewToolBox&)> toggle;
};

const std::vector<ToolDescriptor>& toolDescriptors();
const ToolDescriptor* findToolDescriptor(std::string_view id);
const ToolDescriptor* findToolDescriptorByActionPath(std::string_view actionPrefPath);

} // namespace tb::ui
