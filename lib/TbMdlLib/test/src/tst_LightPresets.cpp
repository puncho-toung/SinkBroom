/*
 Copyright (C) 2026 TrenchBroom contributors

 This file is part of TrenchBroom.

 TrenchBroom is free software: you can redistribute it and/or modify
 it under the terms of the GNU General Public License as published by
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

#include "TestParserStatus.h"
#include "mdl/CatchConfig.h"
#include "mdl/Doom3MaterialParser.h"
#include "mdl/Entity.h"
#include "mdl/EntityDefinition.h"
#include "mdl/EntityDefinitionManager.h"
#include "mdl/EntityModelManager.h"
#include "mdl/EntityNode.h"
#include "mdl/EntityProperties.h"
#include "mdl/GroupNode.h"
#include "mdl/Light.h"
#include "mdl/LightPresets.h"
#include "mdl/LightVolume.h"
#include "mdl/LoadMaterialCollections.h"
#include "mdl/Map.h"
#include "mdl/MapFixture.h"
#include "mdl/Map_Entities.h"
#include "mdl/Map_Groups.h"
#include "mdl/Map_NodeLocking.h"
#include "mdl/Map_Nodes.h"
#include "mdl/Map_Selection.h"
#include "mdl/PropertyDefinition.h"
#include "mdl/WorldNode.h"

#include "vm/mat.h"
#include "vm/vec.h"
#include "vm/vec_io.h" // IWYU pragma: keep

#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

namespace tb::mdl
{
namespace
{

EntityNode* addLight(Map& map, std::vector<EntityProperty> properties)
{
  auto* entityNode = new EntityNode{Entity{std::move(properties)}};
  REQUIRE(!addNodes(map, {{&parentForNodes(map), {entityNode}}}).empty());
  return entityNode;
}

std::string valueOf(const Entity& entity, const std::string& key)
{
  const auto* value = entity.property(key);
  REQUIRE(value != nullptr);
  return *value;
}

std::string serialize(const LightPresetConfig& config)
{
  auto stream = std::stringstream{};
  stream << toValue(config) << "\n";
  return stream.str();
}

} // namespace

TEST_CASE("LightPresets")
{
  SECTION("defaultLightPresetConfig")
  {
    const auto config = defaultLightPresetConfig();
    CHECK(config.defaultCreateType == LightType::Point);

    for (const auto type : {LightType::Point, LightType::Spot, LightType::Sun})
    {
      const auto& preset = presetForType(config, type);
      CHECK(preset.properties.type == type);
      CHECK(lightUsesEmitter(preset.properties));
      CHECK(preset.properties.emitter.hasBlock);
      CHECK(preset.properties.origin == vm::vec3d{0, 0, 0});
      CHECK_FALSE(preset.properties.hasLightOrigin);
      CHECK(preset.applyFields == availablePresetFields(type));
    }

    CHECK(config.point.properties.radius == vm::vec3d{288, 288, 288});
    CHECK(config.point.properties.equalRadius);
    CHECK(config.spot.properties.radius == vm::vec3d{288, 288, 288});
    CHECK(config.spot.properties.emitter.coneH == 60.0);
    CHECK(config.spot.properties.emitter.coneV == 60.0);
    CHECK(config.sun.properties.radius == vm::vec3d{2048, 2048, 1024});
    CHECK_FALSE(config.sun.properties.equalRadius);
  }

  SECTION("toValue and parseLightPresetConfig round-trip")
  {
    SECTION("default config")
    {
      const auto config = defaultLightPresetConfig();
      const auto parsed = parseLightPresetConfig(serialize(config));
      REQUIRE(parsed.is_success());
      CHECK(parsed.value() == config);
    }

    SECTION("customized presets and applyFields")
    {
      auto config = defaultLightPresetConfig();
      config.defaultCreateType = LightType::Spot;

      config.point.properties.color = vm::vec3d{2.0, 1.0, 0.5};
      config.point.properties.equalRadius = false;
      config.point.properties.radius = vm::vec3d{400, 200, 100};
      config.point.properties.hasCenter = true;
      config.point.properties.center = vm::vec3d{0, 0, 16};
      config.point.properties.emitter.autoRange = false;
      config.point.properties.emitter.falloff = LightFalloff::Exponential;
      config.point.properties.emitter.size = 128.0;
      config.point.properties.emitter.start = 12.0;
      config.point.properties.emitter.energyClamp = false;
      config.point.properties.emitter.pattern = LightPattern::Caustic;
      config.point.properties.emitter.patternStrength = 0.75;
      config.point.properties.emitter.patternScale = 2.0;
      config.point.properties.emitter.patternPhase = 1.5;
      config.point.properties.emitter.effect = 12;
      config.point.properties.emitter.effectSpeed = 3.0;
      config.point.properties.emitter.effectAmount = 0.5;
      config.point.properties.emitter.effectPhase = 0.25;
      config.point.properties.castShadows = false;
      config.point.properties.skipSpecular = true;
      config.point.properties.fog.volumetric = 2;
      config.point.applyFields = {
        LightPresetField::Hue, LightPresetField::Intensity, LightPresetField::Pattern};

      config.spot.properties.color = vm::vec3d{1.0, 0.5, 0.25};
      config.spot.properties.radius = vm::vec3d{480, 480, 480};
      config.spot.properties.emitter.size = 160.0;
      config.spot.properties.emitter.coneH = 45.0;
      config.spot.properties.emitter.coneV = 30.0;
      config.spot.properties.emitter.penumbra = 0.4;
      config.spot.properties.emitter.squareness = 4.0;
      config.spot.applyFields = {};

      config.sun.properties.radius = vm::vec3d{4096, 4096, 2048};
      config.sun.properties.hasCenter = true;
      config.sun.properties.center = vm::vec3d{10, 20, 100};
      config.sun.applyFields = {LightPresetField::Center, LightPresetField::CastShadows};

      const auto parsed = parseLightPresetConfig(serialize(config));
      REQUIRE(parsed.is_success());
      CHECK(parsed.value() == config);
    }

    SECTION("rejects invalid inputs")
    {
      CHECK(parseLightPresetConfig("{bad").is_error());
      CHECK(parseLightPresetConfig(R"({"version": 2})").is_error());
      CHECK(
        parseLightPresetConfig(R"({"version": 1, "defaultType": "laser"})").is_error());
      CHECK(parseLightPresetConfig(
              R"({"version": 1, "presets": {"point": {"falloff": "unknown"}}})")
              .is_error());
      CHECK(parseLightPresetConfig(
              R"({"version": 1, "presets": {"point": {"pattern": "unknown"}}})")
              .is_error());
      CHECK(parseLightPresetConfig(
              R"({"version": 1, "presets": {"point": {"effect": "unknown"}}})")
              .is_error());
    }
  }

  SECTION("isLightEntityDefinition")
  {
    const auto lightDef = EntityDefinition{
      "light", Color{}, "", {}, PointEntityDefinition{vm::bbox3d{8.0}, {}, {}}};
    const auto upperLightDef = EntityDefinition{
      "LIGHT", Color{}, "", {}, PointEntityDefinition{vm::bbox3d{8.0}, {}, {}}};
    const auto customLightDef = EntityDefinition{
      "env_lamp",
      Color{},
      "",
      {PropertyDefinition{"spawnclass", PropertyValueTypes::String{"idLight"}, "", ""}},
      PointEntityDefinition{vm::bbox3d{8.0}, {}, {}}};
    const auto nonLightDef = EntityDefinition{
      "light_decoration",
      Color{},
      "",
      {PropertyDefinition{
        "spawnclass", PropertyValueTypes::String{"idStaticEntity"}, "", ""}},
      PointEntityDefinition{vm::bbox3d{8.0}, {}, {}}};

    CHECK(isLightEntityDefinition(lightDef));
    CHECK(isLightEntityDefinition(upperLightDef));
    CHECK(isLightEntityDefinition(customLightDef));
    CHECK_FALSE(isLightEntityDefinition(nonLightDef));
  }

  SECTION("createPointEntity applies preset only in games with a light editor")
  {
    SECTION("Doom 3 BFG applies default kind preset")
    {
      auto fixtureConfig = Doom3BFGFixtureConfig;
      fixtureConfig.gameInfo.lightPresetConfig.defaultCreateType = LightType::Spot;
      fixtureConfig.gameInfo.lightPresetConfig.spot.properties.color =
        vm::vec3d{2.0, 1.0, 0.0};
      fixtureConfig.gameInfo.lightPresetConfig.spot.properties.emitter.coneH = 45.0;
      fixtureConfig.gameInfo.lightPresetConfig.spot.properties.emitter.coneV = 30.0;

      auto fixture = MapFixture{};
      auto& map = fixture.create(fixtureConfig);

      const auto* lightDef = map.entityDefinitionManager().definition("light");
      const auto* startDef =
        map.entityDefinitionManager().definition("info_player_start");
      REQUIRE(lightDef != nullptr);
      REQUIRE(startDef != nullptr);

      auto* lightNode = createPointEntity(map, *lightDef, {16, 32, 64});
      REQUIRE(lightNode != nullptr);

      const auto& entity = lightNode->entity();
      CHECK(valueOf(entity, "emitter") == "1");
      CHECK(valueOf(entity, "emit_shape") == "spot");
      CHECK(valueOf(entity, "emit_cone") == "45 30");
      CHECK(valueOf(entity, "_color") == "2 1 0");
      CHECK(valueOf(entity, "angles") == "90 0 0");
      CHECK(entity.origin() == vm::vec3d{16, 32, 64});
      CHECK(entity.property("name") != nullptr);

      // non-light entity does not receive emitter keys
      auto* startNode = createPointEntity(map, *startDef, {0, 0, 0});
      REQUIRE(startNode != nullptr);
      CHECK(startNode->entity().property("emitter") == nullptr);
    }

    SECTION("Quake without lightEditor does not receive emitter keys")
    {
      auto fixture = MapFixture{};
      auto& map = fixture.create(QuakeFixtureConfig);
      map.entityDefinitionManager().setDefinitions({
        {"light", Color{}, "", {}, PointEntityDefinition{vm::bbox3d{8.0}, {}, {}}},
      });

      const auto* lightDef = map.entityDefinitionManager().definition("light");
      REQUIRE(lightDef != nullptr);

      auto* lightNode = createPointEntity(map, *lightDef, {16, 32, 64});
      REQUIRE(lightNode != nullptr);
      CHECK(lightNode->entity().property("emitter") == nullptr);
      CHECK(lightNode->entity().property("emit_shape") == nullptr);
    }
  }

  SECTION("applyLightPresetToExistingEntity")
  {
    SECTION("toggles control exactly which fields change and preserve transform")
    {
      const auto entity = Entity{{
        {"classname", "light"},
        {"name", "spot_1"},
        {"origin", "12.5 34.25 56"},
        {"angles", "30 45 10"},
        {"_color", "2 2 2"},
        {"light_radius", "400 400 400"},
        {"emitter", "1"},
        {"emit_shape", "spot"},
        {"emit_auto_range", "0"},
        {"emit_falloff", "linear"},
        {"emit_size", "96"},
        {"emit_start", "0"},
        {"emit_clamp", "1"},
        {"emit_cone", "60"},
        {"emit_penumbra", "0.2"},
        {"emit_square", "2"},
        {"emit_pattern", "none"},
        {"emit_pattern_strength", "0"},
        {"emit_pattern_scale", "1"},
        {"emit_pattern_phase", "0"},
        {"emit_effect", "none"},
        {"emit_effect_speed", "1"},
        {"emit_effect_amount", "1"},
        {"emit_effect_phase", "0"},
      }};

      auto preset = defaultLightPreset(LightType::Spot);
      preset.properties.color = vm::vec3d{4.0, 2.0, 0.0}; // hue (1, 0.5, 0), intensity 4
      preset.properties.emitter.penumbra = 0.5;
      preset.properties.emitter.coneH = 30.0;
      preset.properties.emitter.coneV = 30.0;
      preset.applyFields = {LightPresetField::Hue, LightPresetField::Penumbra};

      const auto updated =
        applyLightPresetToExistingEntity(entity, preset, EntityRotationPolicy::IdTech4);
      REQUIRE(updated.has_value());

      // Only Hue (keeping existing intensity 2) and Penumbra changed
      CHECK(valueOf(*updated, "_color") == "2 1 0");
      CHECK(valueOf(*updated, "emit_penumbra") == "0.5");
      // Unticked fields, origin, angles and custom keys are preserved verbatim
      CHECK(valueOf(*updated, "origin") == "12.5 34.25 56");
      CHECK(valueOf(*updated, "angles") == "30 45 10");
      CHECK(valueOf(*updated, "name") == "spot_1");
      CHECK(valueOf(*updated, "emit_cone") == "60");
      CHECK(valueOf(*updated, "light_radius") == "400 400 400");
      CHECK(valueOf(*updated, "emit_falloff") == "linear");
    }

    SECTION("converts texture spot keeping aim and removing texture and style")
    {
      // Texture spot aimed along +Y (world direction (0, 256, 0))
      const auto entity = Entity{{
        {"classname", "light"},
        {"origin", "10 20 30"},
        {"light_target", "0 256 0"},
        {"light_right", "128 0 0"},
        {"light_up", "0 0 128"},
        {"texture", "lights/squarelight1"},
        {"style", "3"},
      }};

      auto preset = defaultLightPreset(LightType::Spot);
      preset.properties.emitter.penumbra = 0.35;
      preset.applyFields = {LightPresetField::Penumbra};

      const auto updated =
        applyLightPresetToExistingEntity(entity, preset, EntityRotationPolicy::IdTech4);
      REQUIRE(updated.has_value());

      CHECK(valueOf(*updated, "emitter") == "1");
      CHECK(valueOf(*updated, "emit_shape") == "spot");
      CHECK(valueOf(*updated, "emit_penumbra") == "0.35");
      // Style 3 seeded emit_effect because Effect was unticked, and style/texture removed
      CHECK(valueOf(*updated, "emit_effect") == "candle_a");
      CHECK(updated->property("texture") == nullptr);
      CHECK(updated->property("style") == nullptr);
      for (const auto* key :
           {"light_target", "light_right", "light_up", "light_start", "light_end"})
      {
        CHECK(updated->property(key) == nullptr);
      }

      // Forward axis of converted spot still points along +Y
      const auto R = lightRotation(*updated, EntityRotationPolicy::IdTech4);
      CHECK(R[0].x() == Catch::Approx(0.0).margin(1e-3));
      CHECK(R[0].y() == Catch::Approx(1.0).margin(1e-3));
      CHECK(R[0].z() == Catch::Approx(0.0).margin(1e-3));
      CHECK(valueOf(*updated, "origin") == "10 20 30");
    }

    SECTION("converts texture point with partial target keys and texture sun with stale "
            "spot keys")
    {
      const auto badPoint = Entity{{
        {"classname", "light"},
        {"origin", "0 0 0"},
        {"light", "250"},
        {"light_target", "0 0 -128"},
        {"texture", "lights/round"},
        {"style", "2"},
      }};
      auto pointPreset = defaultLightPreset(LightType::Point);
      pointPreset.applyFields = {};

      const auto updatedPoint = applyLightPresetToExistingEntity(
        badPoint, pointPreset, EntityRotationPolicy::IdTech4);
      REQUIRE(updatedPoint.has_value());
      CHECK(valueOf(*updatedPoint, "emitter") == "1");
      CHECK(valueOf(*updatedPoint, "emit_shape") == "omni");
      CHECK(valueOf(*updatedPoint, "light_radius") == "250 250 250");
      CHECK(updatedPoint->property("light") == nullptr);
      CHECK(updatedPoint->property("light_target") == nullptr);
      CHECK(updatedPoint->property("texture") == nullptr);
      CHECK(updatedPoint->property("style") == nullptr);

      const auto staleSun = Entity{{
        {"classname", "light"},
        {"origin", "0 0 0"},
        {"parallel", "1"},
        {"light_radius", "1024 1024 512"},
        {"light_target", "0 0 -256"},
        {"light_right", "-128 0 0"},
        {"light_up", "0 -128 0"},
        {"texture", "lights/sun"},
        {"style", "3"},
      }};
      auto sunPreset = defaultLightPreset(LightType::Sun);
      sunPreset.applyFields = {};

      const auto updatedSun = applyLightPresetToExistingEntity(
        staleSun, sunPreset, EntityRotationPolicy::IdTech4);
      REQUIRE(updatedSun.has_value());
      CHECK(valueOf(*updatedSun, "emitter") == "1");
      CHECK(valueOf(*updatedSun, "emit_shape") == "sun");
      CHECK(valueOf(*updatedSun, "parallel") == "1");
      CHECK(updatedSun->property("light_target") == nullptr);
      CHECK(updatedSun->property("light_right") == nullptr);
      CHECK(updatedSun->property("light_up") == nullptr);
      CHECK(updatedSun->property("texture") == nullptr);
      CHECK(updatedSun->property("style") == nullptr);
    }

    SECTION("auto-range rule (trap 6)")
    {
      const auto autoPoint = Entity{{
        {"classname", "light"},
        {"origin", "0 0 0"},
        {"_color", "1 1 1"},
        {"light_radius", "288 288 288"},
        {"emitter", "1"},
        {"emit_shape", "omni"},
        {"emit_auto_range", "1"},
        {"emit_falloff", "invsquare_clamped"},
        {"emit_size", "96"},
        {"emit_start", "0"},
        {"emit_clamp", "1"},
        {"emit_cone", "60"},
        {"emit_penumbra", "0.2"},
        {"emit_square", "2"},
        {"emit_pattern", "none"},
        {"emit_pattern_strength", "0"},
        {"emit_pattern_scale", "1"},
        {"emit_pattern_phase", "0"},
        {"emit_effect", "none"},
        {"emit_effect_speed", "1"},
        {"emit_effect_amount", "1"},
        {"emit_effect_phase", "0"},
      }};

      SECTION("Intensity ticked with Range unticked recomputes Range to keep auto_range")
      {
        auto preset = defaultLightPreset(LightType::Point);
        preset.properties.color = vm::vec3d{4.0, 4.0, 4.0};
        preset.applyFields = {LightPresetField::Intensity};

        const auto updated = applyLightPresetToExistingEntity(
          autoPoint, preset, EntityRotationPolicy::IdTech4);
        REQUIRE(updated.has_value());

        const auto parsed = parseLightProperties(*updated);
        CHECK(parsed.emitter.autoRange);
        CHECK(lightIntensity(parsed) == Catch::Approx(4.0));
        const auto expectedRange = emitterAutoRange(parsed.emitter, 4.0);
        CHECK(emitterRange(parsed.radius) == Catch::Approx(expectedRange).margin(0.02));
      }

      SECTION("Hand-set auto_range 0 keeps Range untouched when Intensity is ticked")
      {
        auto manualPoint = autoPoint;
        manualPoint.addOrUpdateProperty("emit_auto_range", "0");
        manualPoint.addOrUpdateProperty("light_radius", "500 500 500");

        auto preset = defaultLightPreset(LightType::Point);
        preset.properties.color = vm::vec3d{4.0, 4.0, 4.0};
        preset.applyFields = {LightPresetField::Intensity};

        const auto updated = applyLightPresetToExistingEntity(
          manualPoint, preset, EntityRotationPolicy::IdTech4);
        REQUIRE(updated.has_value());

        const auto parsed = parseLightProperties(*updated);
        CHECK_FALSE(parsed.emitter.autoRange);
        CHECK(parsed.radius == vm::vec3d{500, 500, 500});
      }

      SECTION("Range ticked with Size unticked recomputes Size to keep auto_range")
      {
        auto preset = defaultLightPreset(LightType::Point);
        preset.properties.radius = vm::vec3d{600, 600, 600};
        preset.applyFields = {LightPresetField::Range};

        const auto updated = applyLightPresetToExistingEntity(
          autoPoint, preset, EntityRotationPolicy::IdTech4);
        REQUIRE(updated.has_value());

        const auto parsed = parseLightProperties(*updated);
        CHECK(parsed.emitter.autoRange);
        CHECK(emitterRange(parsed.radius) == Catch::Approx(600.0));
        CHECK(parsed.emitter.size == Catch::Approx(200.0).margin(0.01));
      }

      SECTION("Both Range and Size ticked out of step with existing Intensity clears "
              "auto_range honestly")
      {
        auto brightPoint = autoPoint;
        brightPoint.addOrUpdateProperty("_color", "4 4 4");
        brightPoint.addOrUpdateProperty("light_radius", "600 600 600");

        auto preset = defaultLightPreset(LightType::Point);
        preset.properties.radius = vm::vec3d{288, 288, 288};
        preset.properties.emitter.size = 96.0;
        preset.properties.emitter.autoRange = true;
        preset.applyFields = {
          LightPresetField::Range, LightPresetField::Size, LightPresetField::AutoRange};

        const auto updated = applyLightPresetToExistingEntity(
          brightPoint, preset, EntityRotationPolicy::IdTech4);
        REQUIRE(updated.has_value());

        CHECK(valueOf(*updated, "light_radius") == "288 288 288");
        CHECK(valueOf(*updated, "emit_size") == "96");
        CHECK(valueOf(*updated, "emit_auto_range") == "0");
      }
    }

    SECTION(
      "unticked Falloff, Pattern, or Effect does not overwrite inactive sub-fields "
      "(A4-4)")
    {
      const auto makeEmitter = [](
                                 const std::string& falloff,
                                 const std::string& autoRange,
                                 const std::string& pattern,
                                 const std::string& effect) {
        return Entity{{
          {"classname", "light"},
          {"origin", "0 0 0"},
          {"light_radius", "288 288 288"},
          {"emitter", "1"},
          {"emit_shape", "omni"},
          {"emit_auto_range", autoRange},
          {"emit_falloff", falloff},
          {"emit_size", "96"},
          {"emit_start", "0"},
          {"emit_clamp", "1"},
          {"emit_cone", "60"},
          {"emit_penumbra", "0.2"},
          {"emit_square", "2"},
          {"emit_pattern", pattern},
          {"emit_pattern_strength", "0"},
          {"emit_pattern_scale", "1"},
          {"emit_pattern_phase", "0"},
          {"emit_effect", effect},
          {"emit_effect_speed", "1"},
          {"emit_effect_amount", "1"},
          {"emit_effect_phase", "0"},
        }};
      };

      // Unticked Effect with ticked sub-fields leaves steady lights untouched while
      // updating animated lights
      auto effectPreset = defaultLightPreset(LightType::Point);
      effectPreset.properties.emitter.effect = 1; // flicker_a
      effectPreset.properties.emitter.effectSpeed = 2.5;
      effectPreset.properties.emitter.effectAmount = 0.5;
      effectPreset.properties.emitter.effectPhase = 0.25;
      effectPreset.applyFields = {
        LightPresetField::EffectSpeed,
        LightPresetField::EffectAmount,
        LightPresetField::EffectPhase,
      };

      const auto steadyLight = makeEmitter("invsquare_clamped", "1", "none", "none");
      const auto animatedLight = makeEmitter("invsquare_clamped", "1", "none", "pulse");
      CHECK_FALSE(
        applyLightPresetToExistingEntity(
          steadyLight, effectPreset, EntityRotationPolicy::IdTech4)
          .has_value());
      const auto updatedAnimated = applyLightPresetToExistingEntity(
        animatedLight, effectPreset, EntityRotationPolicy::IdTech4);
      REQUIRE(updatedAnimated.has_value());
      CHECK(valueOf(*updatedAnimated, "emit_effect") == "pulse");
      CHECK(valueOf(*updatedAnimated, "emit_effect_speed") == "2.5");
      CHECK(valueOf(*updatedAnimated, "emit_effect_amount") == "0.5");
      CHECK(valueOf(*updatedAnimated, "emit_effect_phase") == "0.25");

      // Unticked Pattern with ticked sub-fields leaves unpatterned lights untouched
      // while updating patterned lights
      auto patternPreset = defaultLightPreset(LightType::Point);
      patternPreset.properties.emitter.pattern = LightPattern::Caustic;
      patternPreset.properties.emitter.patternStrength = 0.75;
      patternPreset.properties.emitter.patternScale = 2.0;
      patternPreset.properties.emitter.patternPhase = 1.5;
      patternPreset.applyFields = {
        LightPresetField::PatternStrength,
        LightPresetField::PatternScale,
        LightPresetField::PatternPhase,
      };

      const auto plainLight = makeEmitter("invsquare_clamped", "1", "none", "none");
      const auto patternedLight = makeEmitter("invsquare_clamped", "1", "banded", "none");
      CHECK_FALSE(
        applyLightPresetToExistingEntity(
          plainLight, patternPreset, EntityRotationPolicy::IdTech4)
          .has_value());
      const auto updatedPatterned = applyLightPresetToExistingEntity(
        patternedLight, patternPreset, EntityRotationPolicy::IdTech4);
      REQUIRE(updatedPatterned.has_value());
      CHECK(valueOf(*updatedPatterned, "emit_pattern") == "banded");
      CHECK(valueOf(*updatedPatterned, "emit_pattern_strength") == "0.75");
      CHECK(valueOf(*updatedPatterned, "emit_pattern_scale") == "2");
      CHECK(valueOf(*updatedPatterned, "emit_pattern_phase") == "1.5");

      // Unticked Falloff with ticked AutoRange/Size leaves Linear lights untouched
      // while updating InvSquareClamped lights
      auto reachPreset = defaultLightPreset(LightType::Point);
      reachPreset.properties.emitter.falloff = LightFalloff::InvSquareClamped;
      reachPreset.properties.emitter.autoRange = true;
      reachPreset.properties.emitter.size = 128.0;
      reachPreset.applyFields = {LightPresetField::AutoRange, LightPresetField::Size};

      const auto linearLight = makeEmitter("linear", "0", "none", "none");
      const auto invSquareLight = makeEmitter("invsquare_clamped", "1", "none", "none");
      CHECK_FALSE(
        applyLightPresetToExistingEntity(
          linearLight, reachPreset, EntityRotationPolicy::IdTech4)
          .has_value());
      const auto updatedInvSquare = applyLightPresetToExistingEntity(
        invSquareLight, reachPreset, EntityRotationPolicy::IdTech4);
      REQUIRE(updatedInvSquare.has_value());
      CHECK(valueOf(*updatedInvSquare, "emit_size") == "128");
      CHECK(valueOf(*updatedInvSquare, "light_radius") == "384 384 384");
    }
  }

  SECTION("applyLightPresetToMap")
  {
    auto fixture = MapFixture{};
    auto& map = fixture.create(Doom3BFGFixtureConfig);

    SECTION("applies to matching kind in one undo step and skips fog, legacy and locked")
    {
      auto status = TestParserStatus{};
      map.entityModelManager().setShaders(
        std::make_shared<const IndexedShaders>(Doom3MaterialParser{R"(
fogs/basicFog
{
  fogLight
  {
    map _fog
  }
}
lights/round
{
  {
    map _white
  }
}
)"}
                                                 .parse(status)));

      auto* texPoint = addLight(
        map,
        {
          {"classname", "light"},
          {"origin", "0 0 0"},
          {"light_radius", "300 300 300"},
          {"texture", "lights/round"},
        });
      auto* emitterPoint = addLight(
        map,
        {
          {"classname", "light"},
          {"origin", "64 0 0"},
          {"light_radius", "288 288 288"},
          {"emitter", "1"},
          {"emit_shape", "omni"},
          {"emit_auto_range", "1"},
          {"emit_falloff", "invsquare_clamped"},
          {"emit_size", "96"},
          {"emit_start", "0"},
          {"emit_clamp", "1"},
          {"emit_cone", "60"},
          {"emit_penumbra", "0.2"},
          {"emit_square", "2"},
          {"emit_pattern", "none"},
          {"emit_pattern_strength", "0"},
          {"emit_pattern_scale", "1"},
          {"emit_pattern_phase", "0"},
          {"emit_effect", "none"},
          {"emit_effect_speed", "1"},
          {"emit_effect_amount", "1"},
          {"emit_effect_phase", "0"},
        });
      auto* spotLight = addLight(
        map,
        {
          {"classname", "light"},
          {"origin", "128 0 0"},
          {"light_target", "0 0 -256"},
          {"light_right", "-128 0 0"},
          {"light_up", "0 -128 0"},
        });
      auto* fogLight = addLight(
        map,
        {
          {"classname", "light"},
          {"origin", "192 0 0"},
          {"light_radius", "400 400 400"},
          {"texture", "fogs/basicFog"},
        });
      auto* legacyLight = addLight(
        map,
        {
          {"classname", "light"},
          {"light_origin", "256 0 0"},
          {"light_radius", "300 300 300"},
        });
      auto* lockedLight = addLight(
        map,
        {
          {"classname", "light"},
          {"origin", "320 0 0"},
          {"light_radius", "300 300 300"},
        });
      lockNodes(map, {lockedLight});

      auto preset = defaultLightPreset(LightType::Point);
      preset.properties.color = vm::vec3d{1.0, 0.5, 0.0};
      preset.applyFields = {LightPresetField::Hue};

      const auto res = applyLightPresetToMap(map, preset);
      CHECK(res.succeeded);
      CHECK_FALSE(res.usedFogPrefixHeuristic);
      CHECK(res.changedCount == 2u);
      CHECK(res.convertedCount == 1u);
      CHECK(res.skippedFogCount == 1u);
      CHECK(res.skippedLegacyCount == 1u);
      CHECK(res.skippedLockedCount == 1u);

      CHECK(valueOf(texPoint->entity(), "emitter") == "1");
      CHECK(valueOf(texPoint->entity(), "_color") == "1 0.5 0");
      CHECK(texPoint->entity().property("texture") == nullptr);
      CHECK(valueOf(emitterPoint->entity(), "_color") == "1 0.5 0");

      // Spot, fog, legacy and locked lights untouched
      CHECK(spotLight->entity().property("emitter") == nullptr);
      CHECK(fogLight->entity().property("emitter") == nullptr);
      CHECK(valueOf(fogLight->entity(), "texture") == "fogs/basicFog");
      CHECK(legacyLight->entity().property("emitter") == nullptr);
      CHECK(lockedLight->entity().property("emitter") == nullptr);

      // Single undo step reverts both point lights at once
      REQUIRE(map.undoCommandName() != nullptr);
      CHECK(*map.undoCommandName() == "Apply Point Light Preset");
      map.undoCommand();
      CHECK(texPoint->entity().property("emitter") == nullptr);
      CHECK(valueOf(texPoint->entity(), "texture") == "lights/round");
      CHECK(emitterPoint->entity().property("_color") == nullptr);
    }

    SECTION("without loaded materials uses fogs/ prefix fallback (trap 3)")
    {
      map.entityModelManager().setShaders(std::make_shared<const IndexedShaders>());

      auto* fogLight = addLight(
        map,
        {
          {"classname", "light"},
          {"origin", "0 0 0"},
          {"light_radius", "400 400 400"},
          {"texture", "fogs/basicFog"},
        });
      auto* normalLight = addLight(
        map,
        {
          {"classname", "light"},
          {"origin", "64 0 0"},
          {"light_radius", "300 300 300"},
          {"texture", "lights/round"},
        });

      const auto preset = defaultLightPreset(LightType::Point);
      const auto res = applyLightPresetToMap(map, preset);
      CHECK(res.succeeded);
      CHECK(res.usedFogPrefixHeuristic);
      CHECK(res.changedCount == 1u);
      CHECK(res.convertedCount == 1u);
      CHECK(res.skippedFogCount == 1u);
      CHECK(fogLight->entity().property("emitter") == nullptr);
      CHECK(valueOf(normalLight->entity(), "emitter") == "1");
    }

    SECTION("deduplicates linked groups so sibling instances update in one step (trap 4)")
    {
      auto* lightInGroup = addLight(
        map,
        {
          {"classname", "light"},
          {"origin", "0 0 0"},
          {"light_radius", "300 300 300"},
        });
      selectNodes(map, {lightInGroup});
      auto* group1 = groupSelectedNodes(map, "lamp_group");
      REQUIRE(group1 != nullptr);
      deselectAll(map);
      selectNodes(map, {group1});
      auto* group2 = createLinkedDuplicate(map);
      REQUIRE(group2 != nullptr);
      deselectAll(map);

      auto preset = defaultLightPreset(LightType::Point);
      preset.properties.color = vm::vec3d{0.0, 1.0, 0.5};
      preset.applyFields = {LightPresetField::Hue};

      const auto res = applyLightPresetToMap(map, preset);
      CHECK(res.succeeded);
      CHECK(res.changedCount == 2u);
      CHECK(res.convertedCount == 2u);

      const auto* g1Light = dynamic_cast<const EntityNode*>(group1->children().front());
      const auto* g2Light = dynamic_cast<const EntityNode*>(group2->children().front());
      REQUIRE(g1Light != nullptr);
      REQUIRE(g2Light != nullptr);
      CHECK(valueOf(g1Light->entity(), "emitter") == "1");
      CHECK(valueOf(g1Light->entity(), "_color") == "0 1 0.5");
      CHECK(valueOf(g2Light->entity(), "emitter") == "1");
      CHECK(valueOf(g2Light->entity(), "_color") == "0 1 0.5");

      // Undoing reverts both linked instances in one undo step
      map.undoCommand();
      const auto* g1AfterUndo =
        dynamic_cast<const EntityNode*>(group1->children().front());
      const auto* g2AfterUndo =
        dynamic_cast<const EntityNode*>(group2->children().front());
      REQUIRE(g1AfterUndo != nullptr);
      REQUIRE(g2AfterUndo != nullptr);
      CHECK(g1AfterUndo->entity().property("emitter") == nullptr);
      CHECK(g2AfterUndo->entity().property("emitter") == nullptr);
    }

    SECTION("linked groups with locked lights pick an unlocked instance or skip")
    {
      auto* lightA = addLight(
        map,
        {
          {"classname", "light"},
          {"origin", "0 0 0"},
          {"light_radius", "300 300 300"},
        });
      auto* lightB = addLight(
        map,
        {
          {"classname", "light"},
          {"origin", "64 0 0"},
          {"light_radius", "300 300 300"},
        });
      selectNodes(map, {lightA, lightB});
      auto* group1 = groupSelectedNodes(map, "two_lights");
      REQUIRE(group1 != nullptr);
      deselectAll(map);
      selectNodes(map, {group1});
      auto* group2 = createLinkedDuplicate(map);
      REQUIRE(group2 != nullptr);
      deselectAll(map);

      REQUIRE(group1->children().size() == 2u);
      REQUIRE(group2->children().size() == 2u);

      const auto childLights = [](const GroupNode* group) {
        auto result = std::vector<EntityNode*>{};
        for (auto* child : group->children())
        {
          auto* entityNode = dynamic_cast<EntityNode*>(child);
          REQUIRE(entityNode != nullptr);
          result.push_back(entityNode);
        }
        return result;
      };

      auto preset = defaultLightPreset(LightType::Point);
      preset.properties.color = vm::vec3d{0.0, 1.0, 0.5};
      preset.applyFields = {LightPresetField::Hue};

      SECTION("chooses the instance whose copies are all unlocked")
      {
        // Lock only the first light in group1; group2 has both lights unlocked
        lockNodes(map, {childLights(group1)[0]});

        const auto res = applyLightPresetToMap(map, preset);
        CHECK(res.succeeded);
        CHECK(res.changedCount == 4u);
        CHECK(res.convertedCount == 4u);
        CHECK(res.skippedLockedCount == 0u);

        for (auto* g : {group1, group2})
        {
          for (auto* lightNode : childLights(g))
          {
            CHECK(valueOf(lightNode->entity(), "emitter") == "1");
            CHECK(valueOf(lightNode->entity(), "_color") == "0 1 0.5");
          }
        }
      }

      SECTION("skips every copy when all copies in every linked instance are locked")
      {
        lockNodes(map, {group1, group2});
        const auto modCountBefore = map.modificationCount();

        const auto res = applyLightPresetToMap(map, preset);
        CHECK(res.succeeded);
        CHECK(res.changedCount == 0u);
        CHECK(res.convertedCount == 0u);
        CHECK(res.skippedLockedCount == 4u);
        CHECK(map.modificationCount() == modCountBefore);

        for (auto* g : {group1, group2})
        {
          for (auto* lightNode : childLights(g))
          {
            CHECK(lightNode->entity().property("emitter") == nullptr);
          }
        }
      }

      SECTION("crossed locks skip the locked light in every instance without counting it "
              "as changed")
      {
        // Lock light 0 in group1 and light 1 in group2: neither instance has both lights
        // unlocked. Whichever instance is chosen edits only its unlocked light, while the
        // locked light stays unchanged and is counted as skipped in both instances.
        const auto g1LightsBefore = childLights(group1);
        const auto g2LightsBefore = childLights(group2);
        const auto linkId0 = g1LightsBefore[0]->linkId();
        const auto linkId1 = g1LightsBefore[1]->linkId();
        REQUIRE(g2LightsBefore[0]->linkId() == linkId0);
        REQUIRE(g2LightsBefore[1]->linkId() == linkId1);

        lockNodes(map, {g1LightsBefore[0], g2LightsBefore[1]});

        const auto res = applyLightPresetToMap(map, preset);
        CHECK(res.succeeded);
        CHECK(res.changedCount == 2u);
        CHECK(res.convertedCount == 2u);
        CHECK(res.skippedLockedCount == 2u);

        // group1 is chosen (tie broken by order): linkId0 stayed unchanged in both
        // instances, while linkId1 was updated and propagated to both instances.
        for (auto* g : {group1, group2})
        {
          const auto lights = childLights(g);
          CHECK(lights[0]->entity().property("emitter") == nullptr);
          CHECK(valueOf(lights[1]->entity(), "emitter") == "1");
          CHECK(valueOf(lights[1]->entity(), "_color") == "0 1 0.5");
        }
      }
    }
  }
}

} // namespace tb::mdl
