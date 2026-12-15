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

#include "base/Result.h"
#include "el/Value.h"
#include "mdl/EntityProperties.h"
#include "mdl/Light.h"

#include "kd/reflection_decl.h"

#include <cstddef>
#include <iosfwd>
#include <optional>
#include <string_view>
#include <vector>

namespace tb::mdl
{
class Entity;
struct EntityDefinition;
class Map;

/**
 * The fields of a light preset that can be toggled individually for map-wide mass apply.
 * Position (origin) and orientation (angles/rotation) are deliberately excluded.
 */
enum class LightPresetField
{
  Hue,
  Intensity,
  EqualRadius,
  Radius,
  Range,
  AutoRange,
  Size,
  Start,
  Falloff,
  Center,
  Cone,
  Penumbra,
  Squareness,
  EnergyClamp,
  Pattern,
  PatternStrength,
  PatternScale,
  PatternPhase,
  Effect,
  EffectSpeed,
  EffectAmount,
  EffectPhase,
  CastShadows,
  SkipSpecular,
  Volumetric,
};

std::ostream& operator<<(std::ostream& lhs, LightPresetField rhs);

/**
 * The canonical serialization name of a preset field (e.g. "hue", "autoRange").
 */
std::string_view lightPresetFieldName(LightPresetField field);

/**
 * Parses a preset field name without regard to case.
 */
std::optional<LightPresetField> parseLightPresetFieldName(std::string_view name);

/**
 * All preset fields that belong to an emitter light of the given type, in canonical
 * order.
 */
std::vector<LightPresetField> availablePresetFields(LightType type);

/**
 * One emitter preset for a light kind (Point, Spot or Sun), together with the subset of
 * fields ticked for "Apply to all".
 */
struct LightPreset
{
  LightProperties properties;
  std::vector<LightPresetField> applyFields;

  kdl_reflect_decl(LightPreset, properties, applyFields);
};

/**
 * Per-game light presets: the default kind for newly placed lights and one emitter preset
 * per kind.
 */
struct LightPresetConfig
{
  LightType defaultCreateType = LightType::Point;
  LightPreset point;
  LightPreset spot;
  LightPreset sun;

  kdl_reflect_decl(LightPresetConfig, defaultCreateType, point, spot, sun);
};

/**
 * Returns the default emitter preset for the given light type, with all of its fields
 * ticked for mass apply.
 */
LightPreset defaultLightPreset(LightType type);

/**
 * Returns the default per-game light preset configuration (default kind Point, default
 * emitter presets for Point, Spot and Sun).
 */
LightPresetConfig defaultLightPresetConfig();

const LightPreset& presetForType(const LightPresetConfig& config, LightType type);
LightPreset& presetForType(LightPresetConfig& config, LightType type);

bool hasApplyField(const LightPreset& preset, LightPresetField field);
void setApplyField(LightPreset& preset, LightPresetField field, bool enabled);

/**
 * Whether an entity definition defines a light entity that receives a light preset on
 * placement: classname "light" (case-insensitive) or property "spawnclass" with default
 * "idLight". Matches isLightEntity() for defined entities before Entity::definition() is
 * bound.
 */
bool isLightEntityDefinition(const EntityDefinition& definition);

/**
 * Writes the default preset's emitter keys onto a brand-new light entity (plus
 * EmitterSpotPitchYawRoll angles when defaultCreateType is Spot).
 */
Entity applyLightPresetToNewEntity(
  Entity entity, const LightPresetConfig& config, EntityRotationPolicy policy);

/**
 * Applies the ticked fields of `preset` onto an existing light entity of the same type,
 * converting texture lights into emitters while preserving position, rotation (and for
 * converted texture spots, baking the old frustum aim into angles), and removing unused
 * texture/style and target keys on conversion when `clearTextureAndStyle` is true.
 *
 * Returns nullopt if the entity has a different type, has legacy `light_origin`, or would
 * not change.
 */
std::optional<Entity> applyLightPresetToExistingEntity(
  const Entity& entity,
  const LightPreset& preset,
  EntityRotationPolicy policy,
  bool clearTextureAndStyle = true);

struct ApplyLightPresetResult
{
  // Total lights of the target kind whose properties were updated (including sibling
  // instances updated via linked-group propagation).
  size_t changedCount = 0;
  // Subset of changedCount that were texture lights converted into emitters.
  size_t convertedCount = 0;
  // Lights of the target kind skipped because they are fog lights, legacy light_origin
  // lights, or locked.
  size_t skippedFogCount = 0;
  size_t skippedLegacyCount = 0;
  size_t skippedLockedCount = 0;
  // True if map materials were not loaded, so fog exclusion used the "fogs/" prefix.
  bool usedFogPrefixHeuristic = false;
  // False if the map transaction failed.
  bool succeeded = true;

  kdl_reflect_decl(
    ApplyLightPresetResult,
    changedCount,
    convertedCount,
    skippedFogCount,
    skippedLegacyCount,
    skippedLockedCount,
    usedFogPrefixHeuristic,
    succeeded);
};

/**
 * Applies `preset` to every matching light of `preset.properties.type` in `map` in a
 * single undoable transaction, skipping fog lights, legacy light_origin lights and
 * explicitly locked lights, and deduplicating linked-group link sets so sibling instances
 * update cleanly through linked-group propagation.
 */
ApplyLightPresetResult applyLightPresetToMap(Map& map, const LightPreset& preset);

el::Value toValue(const LightPresetConfig& config);
Result<LightPresetConfig> parseLightPresetConfig(std::string_view str);

} // namespace tb::mdl
