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

#include <QString>

#include <cstddef>
#include <string>
#include <vector>

namespace tb::ui
{

inline constexpr auto TextureDocSidebarEntryId = "TextureDoc";
inline constexpr auto EntityEditorSidebarEntryId = "EntityEditor";

struct ToolSidebarEntryMeta
{
  QString id;
  QString label;
  QString iconFile;
};

struct ToolSidebarLayoutConfig
{
  std::vector<std::vector<QString>> islands;
  std::vector<QString> hiddenIds = {};

  bool operator==(const ToolSidebarLayoutConfig&) const = default;
};

struct TopToolbarEntryMeta
{
  QString id;
  QString label;
  QString iconFile;
  QString actionPrefPath;
  bool visibleByDefault = true;
  int group = 0;
};

struct TopToolbarLayoutConfig
{
  std::vector<QString> order;
  std::vector<QString> hiddenIds = {};

  bool operator==(const TopToolbarLayoutConfig&) const = default;
};

/**
 * Panel IDs that live on the top toolbar aligned over the viewport rather than in the
 * left ToolSidebar.
 */
std::vector<QString> topToolbarPanelIds();

/**
 * Returns true if the given panel ID belongs on the top toolbar instead of the left
 * ToolSidebar.
 */
bool isTopToolbarPanelId(const QString& panelId);

/**
 * Built-in catalog of left ToolSidebar entries (display label and icon metadata) for
 * both the sidebar and Preferences UI customization.
 */
std::vector<ToolSidebarEntryMeta> defaultToolSidebarEntryCatalog();

/**
 * Default 3-island grouping for the left ToolSidebar:
 *  - Island 0: Terrain, Prefabs, Entity Palette, Entity Editor...
 *  - Island 1: Material Palette, Auto-UV Palette, TextureDoc...
 *  - Island 2: Light Editor, AAS
 */
ToolSidebarLayoutConfig defaultToolSidebarLayout();

/**
 * Serializes a ToolSidebarLayoutConfig to compact JSON for Preferences::ToolSidebarLayout.
 */
std::string serializeToolSidebarLayout(const ToolSidebarLayoutConfig& config);

/**
 * Parses compact JSON back into a ToolSidebarLayoutConfig, falling back to
 * defaultToolSidebarLayout() if the input is empty or invalid.
 */
ToolSidebarLayoutConfig parseToolSidebarLayout(const std::string& raw);

/**
 * Reconciles a saved island layout against the currently registered entry IDs:
 *  - Drops unknown/stale IDs and duplicates
 *  - Prunes empty islands
 *  - Appends newly registered IDs not present in `saved` to the last island
 *    (or a new island if none exist)
 */
ToolSidebarLayoutConfig reconcileToolSidebarLayout(
  const ToolSidebarLayoutConfig& saved, const std::vector<QString>& registeredIds);

/**
 * Moves `entryId` into `targetIsland` at pre-removal insertion slot `targetIndex`
 * (in `[0, islands[targetIsland].size()]`; decremented by 1 when moving forward within
 * the same island so slot indices match visual gap positions), clamping bounds and
 * pruning any source island that becomes empty.
 */
ToolSidebarLayoutConfig moveToolSidebarEntry(
  ToolSidebarLayoutConfig config,
  const QString& entryId,
  size_t targetIsland,
  size_t targetIndex);

/**
 * Moves `entryId` into a brand-new island inserted at `insertIslandIndex`, pruning any
 * source island that becomes empty.
 */
ToolSidebarLayoutConfig moveToolSidebarEntryToNewIsland(
  ToolSidebarLayoutConfig config, const QString& entryId, size_t insertIslandIndex);

bool isToolSidebarEntryHidden(
  const ToolSidebarLayoutConfig& config, const QString& entryId);

ToolSidebarLayoutConfig setToolSidebarEntryHidden(
  ToolSidebarLayoutConfig config, const QString& entryId, bool hidden);

/**
 * Built-in catalog of customizable Top Tool Toolbar items (tools and core edit actions).
 */
std::vector<TopToolbarEntryMeta> defaultTopToolbarCatalog();

TopToolbarLayoutConfig defaultTopToolbarLayout();

std::string serializeTopToolbarLayout(const TopToolbarLayoutConfig& config);

TopToolbarLayoutConfig parseTopToolbarLayout(const std::string& raw);

TopToolbarLayoutConfig reconcileTopToolbarLayout(
  const TopToolbarLayoutConfig& saved, const std::vector<TopToolbarEntryMeta>& catalog);

bool isTopToolbarEntryHidden(
  const TopToolbarLayoutConfig& config, const QString& entryId);

TopToolbarLayoutConfig setTopToolbarEntryHidden(
  TopToolbarLayoutConfig config, const QString& entryId, bool hidden);

TopToolbarLayoutConfig moveTopToolbarEntry(
  TopToolbarLayoutConfig config, const QString& entryId, size_t targetIndex);

/**
 * Pure calculation for the dynamic top-toolbar spacer width that aligns the viewport
 * inspector panel buttons over the left edge of the viewport without overflowing the
 * toolbar or widening the main window.
 */
int computeTopToolbarViewportSpacerWidth(
  int viewportLeftInToolbar,
  int toolbarWidth,
  int leftContentRight,
  bool anyLeftOverflowed,
  int rightGroupWidth,
  int postSpacerSpacing,
  int rightMargin);

} // namespace tb::ui
