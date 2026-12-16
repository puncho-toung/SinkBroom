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

#include "mdl/ArchShapes.h"
#include "mdl/Brush.h"
#include "mdl/BrushBuilder.h"
#include "mdl/CatchConfig.h"
#include "mdl/CircleShape.h"
#include "mdl/GameConfig.h"
#include "mdl/GameInfo.h"
#include "mdl/Map.h"
#include "mdl/WorldNode.h"
#include "ui/DrawShapeToolExtensions.h"
#include "ui/DrawShapeToolParameters.h"
#include "ui/MapDocument.h"
#include "ui/MapDocumentFixture.h"

#include "kd/ranges/concat_view.h"
#include "kd/ranges/to.h"
#include "kd/result.h"

#include <string>
#include <vector>

#include <catch2/catch_test_macros.hpp>

namespace tb::ui
{

TEST_CASE("DrawShapeToolArchExtension.presetsAndModifiers")
{
  auto fixture = MapDocumentFixture{};
  auto& document = fixture.create();
  auto& map = document.map();
  auto extension = DrawShapeToolArchExtension{document};
  auto parameters = DrawShapeToolParameters{};

  const auto builder = mdl::BrushBuilder{
    map.worldNode().mapFormat(),
    map.worldBounds(),
    map.gameInfo().gameConfig.faceAttribsConfig.defaultUvAttributes,
    map.gameInfo().gameConfig.faceAttribsConfig.defaultSurfaceAttributes};
  const auto materialName = map.currentMaterialName();

  CHECK(parameters.archProfile().preset == mdl::ArchPreset::RoundSegmental);
  CHECK_FALSE(mdl::archProfileUsesLegacyRoundFastPath(parameters.archProfile()));

  SECTION("Unmodified Round base curve matches BrushBuilder::createArch bit-for-bit")
  {
    auto roundProfile = mdl::ArchProfile{};
    roundProfile.baseCurve = mdl::ArchBaseCurve::Round;
    roundProfile.flatness = 0.0;
    parameters.setArchProfile(roundProfile);
    CHECK(mdl::archProfileUsesLegacyRoundFastPath(parameters.archProfile()));

    const auto bounds = vm::bbox3d{{-128, -32, 0}, {128, 32, 96}};
    for (const auto& circleShape : std::vector<mdl::CircleShape>{
           mdl::EdgeAlignedCircle{8},
           mdl::VertexAlignedCircle{12},
           mdl::ScalableCircle{1}})
    {
      for (const auto spandrel : {false, true})
      {
        for (const auto axis : {vm::axis::x, vm::axis::y, vm::axis::z})
        {
          parameters.setCircleShape(circleShape);
          parameters.setCreateSpandrel(spandrel);
          parameters.setThickness(24.0);
          parameters.setAxis(axis);

          auto expected =
            builder.createArch(bounds, 24.0, circleShape, axis, materialName)
            | kdl::value();
          if (spandrel)
          {
            auto spandrels =
              builder.createSpandrelForArch(bounds, 24.0, circleShape, axis, materialName)
              | kdl::value();
            expected =
              kdl::views::concat(expected, spandrels) | kdl::ranges::to<std::vector>();
          }

          const auto result = extension.createBrushes(bounds, parameters);
          REQUIRE(result.is_success());
          CHECK(result.value() == expected);
        }
      }
    }
  }

  SECTION("Every preset builds valid brushes via DrawShapeToolArchExtension")
  {
    const auto bounds = vm::bbox3d{{-128, -32, 0}, {128, 32, 192}};
    for (const auto preset : mdl::allArchPresets())
    {
      CAPTURE(std::string{mdl::archPresetDisplayName(preset)});
      parameters.setArchPreset(preset);
      parameters.setAxis(vm::axis::y);
      parameters.setThickness(16.0);

      parameters.setCreateSpandrel(false);
      const auto plain = extension.createBrushes(bounds, parameters);
      REQUIRE(plain.is_success());
      CHECK(!plain.value().empty());

      parameters.setCreateSpandrel(true);
      const auto filled = extension.createBrushes(bounds, parameters);
      REQUIRE(filled.is_success());
      CHECK(!filled.value().empty());

      if (!mdl::archProfileUsesSpandrel(parameters.archProfile()))
      {
        CHECK(filled.value().size() == plain.value().size());
      }
      else
      {
        CHECK(filled.value().size() >= plain.value().size());
      }

      for (const auto& brush : filled.value())
      {
        CHECK(bounds.expand(1e-6).contains(brush.bounds()));
      }
    }
  }

  SECTION("Adding keystone to Round base curve switches off legacy fast path cleanly")
  {
    const auto bounds = vm::bbox3d{{-128, -32, 0}, {128, 32, 128}};
    auto profile = mdl::ArchProfile{};
    profile.baseCurve = mdl::ArchBaseCurve::Round;
    profile.flatness = 0.0;
    profile.keystone = true;
    parameters.setAxis(vm::axis::y);
    parameters.setThickness(16.0);
    parameters.setArchProfile(profile);

    CHECK_FALSE(mdl::archProfileUsesLegacyRoundFastPath(parameters.archProfile()));
    const auto result = extension.createBrushes(bounds, parameters);
    REQUIRE(result.is_success());
    CHECK(!result.value().empty());
    for (const auto& brush : result.value())
    {
      CHECK(bounds.expand(1e-6).contains(brush.bounds()));
    }
  }
}

} // namespace tb::ui
