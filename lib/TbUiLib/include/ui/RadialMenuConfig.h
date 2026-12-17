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
#include <optional>
#include <string>
#include <vector>

namespace tb::ui
{

inline constexpr size_t MinRadialWedges = 2u;
inline constexpr size_t MaxRadialWedges = 8u;
inline constexpr size_t DefaultRadialWedges = 6u;

struct RadialWedgeCategoryMeta
{
  QString id;
  QString label;
  QString description;
  QString iconFile;
};

struct RadialQuickAccessActionMeta
{
  QString id;
  QString label;
  QString iconFile;
};

struct RadialMenuConfigData
{
  size_t wedgeCount = DefaultRadialWedges;
  std::vector<QString> wedgeCategoryIds;
  std::vector<QString> quickAccessIds;

  bool operator==(const RadialMenuConfigData&) const = default;
};

/**
 * Modular catalog of radial wedge categories available for assignment in Settings.
 */
std::vector<RadialWedgeCategoryMeta> radialWedgeCategories();

/**
 * Looks up a radial wedge category by its stable ID.
 */
std::optional<RadialWedgeCategoryMeta> findRadialWedgeCategory(const QString& id);

/**
 * Modular catalog of 6 o'clock Quick Access actions available in Settings.
 */
std::vector<RadialQuickAccessActionMeta> radialQuickAccessActions();

/**
 * Looks up a 6 o'clock Quick Access action by its stable ID.
 */
std::optional<RadialQuickAccessActionMeta> findRadialQuickAccessAction(const QString& id);

/**
 * Default radial menu configuration: 6 upper/side wedges plus 6 central Quick Access
 * actions at 6 o'clock.
 */
RadialMenuConfigData defaultRadialMenuConfig();

/**
 * Normalizes a RadialMenuConfigData in place:
 *  - Clamps wedgeCount to [MinRadialWedges, MaxRadialWedges]
 *  - Ensures wedgeCategoryIds has length wedgeCount with valid category IDs
 *  - Deduplicates and filters quickAccessIds to valid action IDs (empty list allowed)
 */
RadialMenuConfigData normalizeRadialMenuConfig(RadialMenuConfigData config);

/**
 * Serializes a RadialMenuConfigData to compact JSON for Preferences::RadialMenuConfig.
 */
std::string serializeRadialMenuConfig(const RadialMenuConfigData& config);

/**
 * Parses compact JSON into a normalized RadialMenuConfigData, falling back to
 * defaultRadialMenuConfig() on empty or invalid input. Distinguishes an explicit empty
 * "quickAccess":[] array from a missing "quickAccess" key.
 */
RadialMenuConfigData parseRadialMenuConfig(const std::string& raw);

} // namespace tb::ui
