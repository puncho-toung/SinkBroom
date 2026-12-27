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

#include "mdl/Validator.h"
#include "ui/CatchConfig.h"
#include "ui/ProblemCategories.h"

#include <string>
#include <utility>
#include <vector>

#include <catch2/catch_test_macros.hpp>

namespace tb::ui
{
namespace
{

class TestValidator : public mdl::Validator
{
public:
  TestValidator(const mdl::IssueType issueType, std::string issueDescription)
    : mdl::Validator{issueType, std::move(issueDescription)}
  {
  }
};

} // namespace

TEST_CASE("ProblemCategories")
{
  SECTION("console labels and filter mapping")
  {
    static_assert(ConsoleFilterCount == 9);
    static_assert(IssueFilterCount == 7);
    CHECK(ConsoleFilterCount == 9);
    CHECK(IssueFilterCount == 7);

    CHECK(
      consoleCategoryLabel(ConsoleCategory::MaterialsAndShaders)
      == "Materials & Shaders");
    CHECK(consoleCategoryLabel(ConsoleCategory::ModelsAndSkins) == "Models & Skins");
    CHECK(
      consoleCategoryLabel(ConsoleCategory::EntitiesAndDefinitions) == "Entities & FGD");
    CHECK(consoleCategoryLabel(ConsoleCategory::MapAndGeometry) == "Map & Geometry");
    CHECK(
      consoleCategoryLabel(ConsoleCategory::LitPreview) == "Lit Preview & Renderer");
    CHECK(
      consoleCategoryLabel(ConsoleCategory::AasTerrainPrefabs)
      == "AAS / Terrain / Prefabs");
    CHECK(consoleCategoryLabel(ConsoleCategory::Other) == "Other");
    CHECK(consoleCategoryLabel(ConsoleCategory::Count) == "Other");

    CHECK(consoleFilterLabel(ConsoleFilter::AllMessages) == "All Messages");
    CHECK(
      consoleFilterLabel(ConsoleFilter::AllWarningsAndErrors) == "All Warnings & Errors");
    CHECK(
      consoleFilterLabel(ConsoleFilter::MaterialsAndShaders) == "Materials & Shaders");
    CHECK(consoleFilterLabel(ConsoleFilter::ModelsAndSkins) == "Models & Skins");
    CHECK(consoleFilterLabel(ConsoleFilter::EntitiesAndDefinitions) == "Entities & FGD");
    CHECK(consoleFilterLabel(ConsoleFilter::MapAndGeometry) == "Map & Geometry");
    CHECK(consoleFilterLabel(ConsoleFilter::LitPreview) == "Lit Preview & Renderer");
    CHECK(
      consoleFilterLabel(ConsoleFilter::AasTerrainPrefabs) == "AAS / Terrain / Prefabs");
    CHECK(consoleFilterLabel(ConsoleFilter::Other) == "Other");

    CHECK(
      consoleFilterForCategory(ConsoleCategory::MaterialsAndShaders)
      == ConsoleFilter::MaterialsAndShaders);
    CHECK(
      consoleFilterForCategory(ConsoleCategory::ModelsAndSkins)
      == ConsoleFilter::ModelsAndSkins);
    CHECK(
      consoleFilterForCategory(ConsoleCategory::EntitiesAndDefinitions)
      == ConsoleFilter::EntitiesAndDefinitions);
    CHECK(
      consoleFilterForCategory(ConsoleCategory::MapAndGeometry)
      == ConsoleFilter::MapAndGeometry);
    CHECK(
      consoleFilterForCategory(ConsoleCategory::LitPreview) == ConsoleFilter::LitPreview);
    CHECK(
      consoleFilterForCategory(ConsoleCategory::AasTerrainPrefabs)
      == ConsoleFilter::AasTerrainPrefabs);
    CHECK(consoleFilterForCategory(ConsoleCategory::Other) == ConsoleFilter::Other);
  }

  SECTION("classifyConsoleMessage")
  {
    // LitPreview (highest priority, including messages mentioning materials/shaders)
    CHECK(
      classifyConsoleMessage("Lit preview materials: failed to resolve stage")
      == ConsoleCategory::LitPreview);
    CHECK(
      classifyConsoleMessage("sink_render_bridge: Vulkan GPU device lost")
      == ConsoleCategory::LitPreview);
    CHECK(
      classifyConsoleMessage("NVRHI render bridge failed on render thread")
      == ConsoleCategory::LitPreview);
    CHECK(
      classifyConsoleMessage("Could not create QOpenGLContext for QSurfaceFormat")
      == ConsoleCategory::LitPreview);
    CHECK(
      classifyConsoleMessage("Frame log truncated while running Sink Bridge")
      == ConsoleCategory::LitPreview);

    // AasTerrainPrefabs (word-bounded AAS + terrain/prefab/thumbnail)
    CHECK(
      classifyConsoleMessage("AAS edit: area 12 has no reachability")
      == ConsoleCategory::AasTerrainPrefabs);
    CHECK(
      classifyConsoleMessage("Could not load maps/foo.aas")
      == ConsoleCategory::AasTerrainPrefabs);
    CHECK(
      classifyConsoleMessage("Invalid aas_solid marker brush")
      == ConsoleCategory::AasTerrainPrefabs);
    CHECK(
      classifyConsoleMessage("Missing .aas file for level")
      == ConsoleCategory::AasTerrainPrefabs);
    CHECK(
      classifyConsoleMessage("Cannot place prefab 'doors/arch.map'")
      == ConsoleCategory::AasTerrainPrefabs);
    CHECK(
      classifyConsoleMessage("Terrain mesh generation failed")
      == ConsoleCategory::AasTerrainPrefabs);
    CHECK(
      classifyConsoleMessage("Could not render thumbnail")
      == ConsoleCategory::AasTerrainPrefabs);
    CHECK(
      classifyConsoleMessage("haas: AAS edit recovered")
      == ConsoleCategory::AasTerrainPrefabs);
    CHECK(
      classifyConsoleMessage("Could not read maps/test.aasvis")
      == ConsoleCategory::AasTerrainPrefabs);
    CHECK(
      classifyConsoleMessage("Invalid maps/test.aas48")
      == ConsoleCategory::AasTerrainPrefabs);

    // ModelsAndSkins (priority over AasTerrainPrefabs and MaterialsAndShaders)
    CHECK(
      classifyConsoleMessage("Failed to load entity model 'models/foo.ase'")
      == ConsoleCategory::ModelsAndSkins);
    CHECK(
      classifyConsoleMessage("Failed to load entity model 'models/prefabs/arch.ase'")
      == ConsoleCategory::ModelsAndSkins);
    CHECK(
      classifyConsoleMessage("Could not load model 'models/clear/mesh.md5mesh'")
      == ConsoleCategory::ModelsAndSkins);
    CHECK(
      classifyConsoleMessage("Material index 3 is out of bounds.")
      == ConsoleCategory::ModelsAndSkins);
    CHECK(
      classifyConsoleMessage("Vertex index 128 out of range")
      == ConsoleCategory::ModelsAndSkins);
    CHECK(
      classifyConsoleMessage("UV index 14 out of range")
      == ConsoleCategory::ModelsAndSkins);
    CHECK(
      classifyConsoleMessage("Could not load skin 'skins/imp.skin'")
      == ConsoleCategory::ModelsAndSkins);
    CHECK(
      classifyConsoleMessage("Assimp failed to parse props/crate.fbx")
      == ConsoleCategory::ModelsAndSkins);
    CHECK(
      classifyConsoleMessage("Unsupported MD3 model format")
      == ConsoleCategory::ModelsAndSkins);
    CHECK(
      classifyConsoleMessage("Invalid SPR render mode")
      == ConsoleCategory::ModelsAndSkins);

    // EntitiesAndDefinitions
    CHECK(
      classifyConsoleMessage("Could not load entity definition file 'base/doom3.def'")
      == ConsoleCategory::EntitiesAndDefinitions);
    CHECK(
      classifyConsoleMessage("Missing entity classname for brush entity")
      == ConsoleCategory::EntitiesAndDefinitions);
    CHECK(
      classifyConsoleMessage("Found multiple model properties in generated FGD")
      == ConsoleCategory::EntitiesAndDefinitions);
    CHECK(
      classifyConsoleMessage("Numeric default value for string property 'target'")
      == ConsoleCategory::EntitiesAndDefinitions);
    CHECK(
      classifyConsoleMessage("Unknown spawnarg on point entity")
      == ConsoleCategory::EntitiesAndDefinitions);
    CHECK(
      classifyConsoleMessage("No matching super class found for 'func_custom'")
      == ConsoleCategory::EntitiesAndDefinitions);

    // MaterialsAndShaders (generic "models/" or "terrain/" path must classify here)
    CHECK(
      classifyConsoleMessage("Could not load material 'models/props/chair'")
      == ConsoleCategory::MaterialsAndShaders);
    CHECK(
      classifyConsoleMessage("Could not load material 'textures/terrain/rock'")
      == ConsoleCategory::MaterialsAndShaders);
    CHECK(
      classifyConsoleMessage("materials/base.mtr: line 42: unexpected token")
      == ConsoleCategory::MaterialsAndShaders);
    CHECK(
      classifyConsoleMessage("Could not load texture 'textures/common/caulk'")
      == ConsoleCategory::MaterialsAndShaders);
    CHECK(
      classifyConsoleMessage("Could not open WAD file 'quake.wad'")
      == ConsoleCategory::MaterialsAndShaders);
    CHECK(
      classifyConsoleMessage("Auto-UV failed on face attributes")
      == ConsoleCategory::MaterialsAndShaders);
    CHECK(
      classifyConsoleMessage("Missing decl name in shader file")
      == ConsoleCategory::MaterialsAndShaders);

    // MapAndGeometry
    CHECK(
      classifyConsoleMessage("Could not load maps/e1m1.map")
      == ConsoleCategory::MapAndGeometry);
    CHECK(
      classifyConsoleMessage("Could not clip brush against plane")
      == ConsoleCategory::MapAndGeometry);
    CHECK(
      classifyConsoleMessage("Visportal face is degenerate")
      == ConsoleCategory::MapAndGeometry);
    CHECK(
      classifyConsoleMessage("Could not update linked group during autosave")
      == ConsoleCategory::MapAndGeometry);
    CHECK(
      classifyConsoleMessage("Could not save document: permission denied")
      == ConsoleCategory::MapAndGeometry);
    CHECK(
      classifyConsoleMessage("Compact transform failed on current selection")
      == ConsoleCategory::MapAndGeometry);
    CHECK(
      classifyConsoleMessage("Could not select the light")
      == ConsoleCategory::MapAndGeometry);

    // Oversized message (> 5000 chars) preserves tail filename/extension
    const auto oversizedTailMtr =
      std::string{"Warning: "} + std::string(5200, 'x') + " assets/base.mtr";
    CHECK(
      classifyConsoleMessage(oversizedTailMtr) == ConsoleCategory::MaterialsAndShaders);

    // Other (false-positive word/extension boundary checks and non-ASCII bytes)
    CHECK(
      classifyConsoleMessage("Backed up malformed config file")
      == ConsoleCategory::Other);
    CHECK(classifyConsoleMessage("haas warning") == ConsoleCategory::Other);
    CHECK(classifyConsoleMessage("Cannot read config.default") == ConsoleCategory::Other);
    CHECK(
      classifyConsoleMessage("Unexpected surface dispatch knowledge")
      == ConsoleCategory::Other);
    CHECK(
      classifyConsoleMessage("Invalid .object or .mapping reference")
      == ConsoleCategory::Other);
    CHECK(classifyConsoleMessage("") == ConsoleCategory::Other);
    CHECK(classifyConsoleMessage("\xC3\xA4\xC3\xB6\xC3\xBC warning")
          == ConsoleCategory::Other);
    CHECK(
      classifyConsoleMessage("\xC3\xA4" "aas warning") == ConsoleCategory::Other);
  }

  SECTION("consoleEntryMatchesFilter and consoleCountForFilter")
  {
    CHECK_FALSE(isConsoleProblemLevel(LogLevel::Debug));
    CHECK_FALSE(isConsoleProblemLevel(LogLevel::Info));
    CHECK(isConsoleProblemLevel(LogLevel::Warn));
    CHECK(isConsoleProblemLevel(LogLevel::Error));

    const auto cat = ConsoleCategory::MaterialsAndShaders;

    // AllMessages matches every level and category
    CHECK(consoleEntryMatchesFilter(LogLevel::Debug, cat, ConsoleFilter::AllMessages));
    CHECK(consoleEntryMatchesFilter(LogLevel::Info, cat, ConsoleFilter::AllMessages));
    CHECK(consoleEntryMatchesFilter(LogLevel::Warn, cat, ConsoleFilter::AllMessages));
    CHECK(consoleEntryMatchesFilter(LogLevel::Error, cat, ConsoleFilter::AllMessages));

    // AllWarningsAndErrors matches only Warn and Error
    CHECK_FALSE(consoleEntryMatchesFilter(
      LogLevel::Debug, cat, ConsoleFilter::AllWarningsAndErrors));
    CHECK_FALSE(
      consoleEntryMatchesFilter(LogLevel::Info, cat, ConsoleFilter::AllWarningsAndErrors));
    CHECK(
      consoleEntryMatchesFilter(LogLevel::Warn, cat, ConsoleFilter::AllWarningsAndErrors));
    CHECK(consoleEntryMatchesFilter(
      LogLevel::Error, cat, ConsoleFilter::AllWarningsAndErrors));

    // Specific category filter matches only Warn/Error of that exact category
    CHECK_FALSE(consoleEntryMatchesFilter(
      LogLevel::Debug, cat, ConsoleFilter::MaterialsAndShaders));
    CHECK_FALSE(consoleEntryMatchesFilter(
      LogLevel::Info, cat, ConsoleFilter::MaterialsAndShaders));
    CHECK(consoleEntryMatchesFilter(
      LogLevel::Warn, cat, ConsoleFilter::MaterialsAndShaders));
    CHECK(consoleEntryMatchesFilter(
      LogLevel::Error, cat, ConsoleFilter::MaterialsAndShaders));
    CHECK_FALSE(
      consoleEntryMatchesFilter(LogLevel::Warn, cat, ConsoleFilter::ModelsAndSkins));
    CHECK_FALSE(
      consoleEntryMatchesFilter(LogLevel::Error, cat, ConsoleFilter::Other));

    auto counts = ConsoleCategoryCounts{};
    counts.totalMessages = 42;
    counts.totalProblems = 15;
    counts.byCategory[static_cast<size_t>(ConsoleCategory::MaterialsAndShaders)] = 5;
    counts.byCategory[static_cast<size_t>(ConsoleCategory::ModelsAndSkins)] = 3;
    counts.byCategory[static_cast<size_t>(ConsoleCategory::EntitiesAndDefinitions)] = 2;
    counts.byCategory[static_cast<size_t>(ConsoleCategory::MapAndGeometry)] = 1;
    counts.byCategory[static_cast<size_t>(ConsoleCategory::LitPreview)] = 2;
    counts.byCategory[static_cast<size_t>(ConsoleCategory::AasTerrainPrefabs)] = 1;
    counts.byCategory[static_cast<size_t>(ConsoleCategory::Other)] = 1;

    CHECK(consoleCountForFilter(counts, ConsoleFilter::AllMessages) == 42);
    CHECK(consoleCountForFilter(counts, ConsoleFilter::AllWarningsAndErrors) == 15);
    CHECK(consoleCountForFilter(counts, ConsoleFilter::MaterialsAndShaders) == 5);
    CHECK(consoleCountForFilter(counts, ConsoleFilter::ModelsAndSkins) == 3);
    CHECK(consoleCountForFilter(counts, ConsoleFilter::EntitiesAndDefinitions) == 2);
    CHECK(consoleCountForFilter(counts, ConsoleFilter::MapAndGeometry) == 1);
    CHECK(consoleCountForFilter(counts, ConsoleFilter::LitPreview) == 2);
    CHECK(consoleCountForFilter(counts, ConsoleFilter::AasTerrainPrefabs) == 1);
    CHECK(consoleCountForFilter(counts, ConsoleFilter::Other) == 1);
    CHECK(consoleCountForFilter(counts, static_cast<ConsoleFilter>(99)) == 0);

    const auto sameCounts = counts;
    CHECK(counts == sameCounts);
  }

  SECTION("classifyValidatorDescription covers all 24 validators")
  {
    // Entities & Definitions (7)
    CHECK(
      classifyValidatorDescription("Missing entity classname")
      == IssueCategory::EntitiesAndDefinitions);
    CHECK(
      classifyValidatorDescription("Missing entity definition")
      == IssueCategory::EntitiesAndDefinitions);
    CHECK(
      classifyValidatorDescription("Empty brush entity")
      == IssueCategory::EntitiesAndDefinitions);
    CHECK(
      classifyValidatorDescription("Point entity with brushes")
      == IssueCategory::EntitiesAndDefinitions);
    CHECK(
      classifyValidatorDescription("Duplicate or invalid entity name")
      == IssueCategory::EntitiesAndDefinitions);
    CHECK(
      classifyValidatorDescription("Brush entity model differs from its name")
      == IssueCategory::EntitiesAndDefinitions);
    CHECK(
      classifyValidatorDescription(
        "Entity rotation property that TrenchBroom does not write")
      == IssueCategory::EntitiesAndDefinitions);

    // Properties & Links (8)
    CHECK(
      classifyValidatorDescription("Missing entity link source")
      == IssueCategory::PropertiesAndLinks);
    CHECK(
      classifyValidatorDescription("Missing entity link target")
      == IssueCategory::PropertiesAndLinks);
    CHECK(
      classifyValidatorDescription("Empty property name")
      == IssueCategory::PropertiesAndLinks);
    CHECK(
      classifyValidatorDescription("Empty property value")
      == IssueCategory::PropertiesAndLinks);
    CHECK(
      classifyValidatorDescription("Long entity property keys")
      == IssueCategory::PropertiesAndLinks);
    CHECK(
      classifyValidatorDescription("Long entity property value")
      == IssueCategory::PropertiesAndLinks);
    CHECK(
      classifyValidatorDescription("Invalid entity property keys")
      == IssueCategory::PropertiesAndLinks);
    CHECK(
      classifyValidatorDescription("Invalid entity property values")
      == IssueCategory::PropertiesAndLinks);

    // Geometry & UV (4)
    CHECK(
      classifyValidatorDescription("Non-integer vertices")
      == IssueCategory::GeometryAndUv);
    CHECK(
      classifyValidatorDescription("Mixed brush content flags")
      == IssueCategory::GeometryAndUv);
    CHECK(
      classifyValidatorDescription("Invalid UV scale") == IssueCategory::GeometryAndUv);
    CHECK(
      classifyValidatorDescription("Nearly coplanar faces")
      == IssueCategory::GeometryAndUv);

    // Map Bounds & Paths (4)
    CHECK(
      classifyValidatorDescription("Missing mod directory")
      == IssueCategory::MapBoundsAndPaths);
    CHECK(
      classifyValidatorDescription("Objects out of world bounds")
      == IssueCategory::MapBoundsAndPaths);
    CHECK(
      classifyValidatorDescription("Objects out of soft map bounds")
      == IssueCategory::MapBoundsAndPaths);
    CHECK(
      classifyValidatorDescription("Paths must use forward slashes")
      == IssueCategory::MapBoundsAndPaths);

    // Groups (1)
    CHECK(classifyValidatorDescription("Empty group") == IssueCategory::Groups);

    // Unknown -> Other (including word-boundary check for "uv")
    CHECK(
      classifyValidatorDescription("Some unknown validator") == IssueCategory::Other);
    CHECK(classifyValidatorDescription("Invalid curve segment") == IssueCategory::Other);
    CHECK(classifyValidatorDescription("") == IssueCategory::Other);
  }

  SECTION("issue labels, masks, filtering, and counts")
  {
    CHECK(
      issueCategoryLabel(IssueCategory::EntitiesAndDefinitions)
      == "Entities & Definitions");
    CHECK(issueCategoryLabel(IssueCategory::PropertiesAndLinks) == "Properties & Links");
    CHECK(issueCategoryLabel(IssueCategory::GeometryAndUv) == "Geometry & UV");
    CHECK(issueCategoryLabel(IssueCategory::MapBoundsAndPaths) == "Map Bounds & Paths");
    CHECK(issueCategoryLabel(IssueCategory::Groups) == "Groups");
    CHECK(issueCategoryLabel(IssueCategory::Other) == "Other");
    CHECK(issueCategoryLabel(IssueCategory::Count) == "Other");

    CHECK(issueFilterLabel(IssueFilter::AllIssues) == "All Issues");
    CHECK(
      issueFilterLabel(IssueFilter::EntitiesAndDefinitions) == "Entities & Definitions");
    CHECK(issueFilterLabel(IssueFilter::PropertiesAndLinks) == "Properties & Links");
    CHECK(issueFilterLabel(IssueFilter::GeometryAndUv) == "Geometry & UV");
    CHECK(issueFilterLabel(IssueFilter::MapBoundsAndPaths) == "Map Bounds & Paths");
    CHECK(issueFilterLabel(IssueFilter::Groups) == "Groups");
    CHECK(issueFilterLabel(IssueFilter::Other) == "Other");

    CHECK(
      issueFilterForCategory(IssueCategory::EntitiesAndDefinitions)
      == IssueFilter::EntitiesAndDefinitions);
    CHECK(
      issueFilterForCategory(IssueCategory::PropertiesAndLinks)
      == IssueFilter::PropertiesAndLinks);
    CHECK(
      issueFilterForCategory(IssueCategory::GeometryAndUv) == IssueFilter::GeometryAndUv);
    CHECK(
      issueFilterForCategory(IssueCategory::MapBoundsAndPaths)
      == IssueFilter::MapBoundsAndPaths);
    CHECK(issueFilterForCategory(IssueCategory::Groups) == IssueFilter::Groups);
    CHECK(issueFilterForCategory(IssueCategory::Other) == IssueFilter::Other);

    const auto vEntity1 = TestValidator{1 << 0, "Missing entity classname"};
    const auto vEntity2 =
      TestValidator{1 << 1, "Entity rotation property that TrenchBroom does not write"};
    const auto vProp = TestValidator{1 << 2, "Empty property value"};
    const auto vGeom = TestValidator{1 << 3, "Invalid UV scale"};
    const auto vBounds = TestValidator{1 << 4, "Objects out of world bounds"};
    const auto vGroup = TestValidator{1 << 5, "Empty group"};
    const auto vOther = TestValidator{1 << 6, "Custom unrecognized check"};

    const auto validators = std::vector<const mdl::Validator*>{
      &vEntity1,
      nullptr,
      &vEntity2,
      &vProp,
      &vGeom,
      &vBounds,
      &vGroup,
      &vOther,
    };

    const auto masks = buildIssueCategoryMasks(validators);
    CHECK(
      masks[static_cast<size_t>(IssueCategory::EntitiesAndDefinitions)]
      == ((1 << 0) | (1 << 1)));
    CHECK(masks[static_cast<size_t>(IssueCategory::PropertiesAndLinks)] == (1 << 2));
    CHECK(masks[static_cast<size_t>(IssueCategory::GeometryAndUv)] == (1 << 3));
    CHECK(masks[static_cast<size_t>(IssueCategory::MapBoundsAndPaths)] == (1 << 4));
    CHECK(masks[static_cast<size_t>(IssueCategory::Groups)] == (1 << 5));
    CHECK(masks[static_cast<size_t>(IssueCategory::Other)] == (1 << 6));

    CHECK(issueCategoryForType(1 << 0, masks) == IssueCategory::EntitiesAndDefinitions);
    CHECK(issueCategoryForType(1 << 1, masks) == IssueCategory::EntitiesAndDefinitions);
    CHECK(issueCategoryForType(1 << 2, masks) == IssueCategory::PropertiesAndLinks);
    CHECK(issueCategoryForType(1 << 3, masks) == IssueCategory::GeometryAndUv);
    CHECK(issueCategoryForType(1 << 4, masks) == IssueCategory::MapBoundsAndPaths);
    CHECK(issueCategoryForType(1 << 5, masks) == IssueCategory::Groups);
    CHECK(issueCategoryForType(1 << 6, masks) == IssueCategory::Other);
    // Unregistered bit and zero fall back to Other
    CHECK(issueCategoryForType(1 << 12, masks) == IssueCategory::Other);
    CHECK(issueCategoryForType(0, masks) == IssueCategory::Other);

    CHECK(issueMatchesFilter(1 << 0, IssueFilter::AllIssues, masks));
    CHECK(issueMatchesFilter(1 << 0, IssueFilter::EntitiesAndDefinitions, masks));
    CHECK_FALSE(issueMatchesFilter(1 << 0, IssueFilter::PropertiesAndLinks, masks));
    CHECK(issueMatchesFilter(1 << 1, IssueFilter::EntitiesAndDefinitions, masks));
    CHECK_FALSE(issueMatchesFilter(1 << 1, IssueFilter::PropertiesAndLinks, masks));
    CHECK(issueMatchesFilter(1 << 12, IssueFilter::AllIssues, masks));
    CHECK(issueMatchesFilter(1 << 12, IssueFilter::Other, masks));
    CHECK_FALSE(issueMatchesFilter(1 << 12, IssueFilter::Groups, masks));

    auto counts = IssueCategoryCounts{};
    counts.total = 17;
    counts.byCategory[static_cast<size_t>(IssueCategory::EntitiesAndDefinitions)] = 6;
    counts.byCategory[static_cast<size_t>(IssueCategory::PropertiesAndLinks)] = 4;
    counts.byCategory[static_cast<size_t>(IssueCategory::GeometryAndUv)] = 3;
    counts.byCategory[static_cast<size_t>(IssueCategory::MapBoundsAndPaths)] = 2;
    counts.byCategory[static_cast<size_t>(IssueCategory::Groups)] = 1;
    counts.byCategory[static_cast<size_t>(IssueCategory::Other)] = 1;

    CHECK(issueCountForFilter(counts, IssueFilter::AllIssues) == 17);
    CHECK(issueCountForFilter(counts, IssueFilter::EntitiesAndDefinitions) == 6);
    CHECK(issueCountForFilter(counts, IssueFilter::PropertiesAndLinks) == 4);
    CHECK(issueCountForFilter(counts, IssueFilter::GeometryAndUv) == 3);
    CHECK(issueCountForFilter(counts, IssueFilter::MapBoundsAndPaths) == 2);
    CHECK(issueCountForFilter(counts, IssueFilter::Groups) == 1);
    CHECK(issueCountForFilter(counts, IssueFilter::Other) == 1);
    CHECK(issueCountForFilter(counts, static_cast<IssueFilter>(99)) == 0);

    const auto sameCounts = counts;
    CHECK(counts == sameCounts);
  }
}

} // namespace tb::ui
