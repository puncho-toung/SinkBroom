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

#include "gl/Material.h"
#include "gl/Texture.h"
#include "gl/TextureResource.h"
#include "mdl/Brush.h"
#include "mdl/BrushBuilder.h"
#include "mdl/BrushFace.h"
#include "mdl/BrushGeometry.h"
#include "mdl/BrushNode.h"
#include "mdl/CatchConfig.h"
#include "mdl/CircleShape.h"
#include "mdl/Map.h"
#include "mdl/MapFixture.h"
#include "mdl/MapFormat.h"
#include "mdl/Map_Brushes.h"
#include "mdl/Map_Nodes.h"
#include "mdl/Map_Selection.h"
#include "mdl/SurfaceAttributes.h"
#include "mdl/UvAttributes.h"
#include "mdl/UvWrap.h"

#include "kd/result.h"

#include "vm/approx.h"
#include "vm/bbox.h"
#include "vm/constants.h"
#include "vm/mat.h"
#include "vm/mat_ext.h"
#include "vm/scalar.h"
#include "vm/vec.h"
#include "vm/vec_io.h" // IWYU pragma: keep

#include <cmath>
#include <limits>
#include <optional>
#include <vector>

#include <catch2/catch_test_macros.hpp>

namespace tb::mdl
{
namespace
{

std::vector<const BrushFace*> collectFacePtrs(const Brush& brush)
{
  auto ptrs = std::vector<const BrushFace*>{};
  ptrs.reserve(brush.faceCount());
  for (const auto& face : brush.faces())
  {
    ptrs.push_back(&face);
  }
  return ptrs;
}

void attachMaterial(Brush& brush, gl::Material& material)
{
  for (auto& face : brush.faces())
  {
    face.setMaterial(&material);
  }
}

void checkValidProjectionMatrix(const BrushFace& face)
{
  const auto axisCross = vm::cross(face.uAxis(), face.vAxis());
  REQUIRE(!vm::is_zero(axisCross, vm::Cd::almost_zero()));
  const auto projNormal = vm::normalize(axisCross);
  CHECK(vm::abs(vm::dot(projNormal, face.normal())) > 1e-3);

  const auto projMat = face.projectToBoundaryMatrix();
  for (size_t c = 0u; c < 4u; ++c)
  {
    for (size_t r = 0u; r < 4u; ++r)
    {
      CHECK(vm::is_finite(projMat[c][r]));
    }
  }
  CHECK(projMat * face.center() == vm::approx{face.center(), 1e-4});

  const auto attrs = face.uvAttributes();
  CHECK(vm::invert(face.uvCoordSystem().toMatrix(attrs.offset, attrs.scale)).has_value());

  const auto fromUvMat = face.fromUvCoordSystemMatrix(attrs.offset, attrs.scale);
  for (size_t c = 0u; c < 4u; ++c)
  {
    for (size_t r = 0u; r < 4u; ++r)
    {
      CHECK(vm::is_finite(fromUvMat[c][r]));
    }
  }
}

} // namespace

TEST_CASE("BrushFace::setParallelUvAxes")
{
  const auto worldBounds = vm::bbox3d{8192.0};

  SECTION("rejects paraxial faces")
  {
    auto builder = BrushBuilder{MapFormat::Standard, worldBounds};
    auto cube = builder.createCube(64.0, "material") | kdl::value();
    auto& face = cube.faces().front();

    const auto result =
      face.setParallelUvAxes(vm::vec3d{1, 0, 0}, vm::vec3d{0, 1, 0}, UvAttributes{});
    CHECK(result.is_error());
  }

  SECTION("rejects colinear, perpendicular, and invalid UV inputs")
  {
    auto builder = BrushBuilder{MapFormat::Valve, worldBounds};
    auto cube = builder.createCube(64.0, "material") | kdl::value();
    const auto topIndex = cube.findFace(vm::vec3d{0, 0, 1});
    REQUIRE(topIndex);
    auto& topFace = cube.face(*topIndex);

    // Colinear axes
    CHECK(topFace
            .setParallelUvAxes(vm::vec3d{1, 0, 0}, vm::vec3d{2, 0, 0}, UvAttributes{})
            .is_error());

    // UV projection normal (0, 1, 0) is perpendicular to top face normal (0, 0, 1)
    CHECK(topFace
            .setParallelUvAxes(vm::vec3d{1, 0, 0}, vm::vec3d{0, 0, 1}, UvAttributes{})
            .is_error());

    // Non-finite attribute
    const auto nan = std::numeric_limits<float>::quiet_NaN();
    CHECK(topFace
            .setParallelUvAxes(
              vm::vec3d{1, 0, 0}, vm::vec3d{0, 1, 0}, UvAttributes{{0, 0}, {1, 1}, nan})
            .is_error());

    // Extreme scale producing non-invertible coordinate matrix
    CHECK(topFace
            .setParallelUvAxes(
              vm::vec3d{1, 0, 0},
              vm::vec3d{0, 1, 0},
              UvAttributes{{0, 0}, {1e30f, 1e30f}, 0.0f})
            .is_error());
  }

  SECTION("sets explicit axes without re-rotating them")
  {
    auto builder = BrushBuilder{MapFormat::Valve, worldBounds};
    auto cube = builder.createCube(64.0, "material") | kdl::value();
    const auto topIndex = cube.findFace(vm::vec3d{0, 0, 1});
    REQUIRE(topIndex);
    auto& topFace = cube.face(*topIndex);

    const auto uAxis = vm::normalize(vm::vec3d{1, 1, 0});
    const auto vAxis = vm::normalize(vm::vec3d{-1, 1, 0});
    const auto attrs = UvAttributes{
      .offset = {12.5f, -4.0f},
      .scale = {2.0f, -1.5f},
      .rotation = 33.0f,
    };

    REQUIRE(topFace.setParallelUvAxes(uAxis, vAxis, attrs).is_success());
    CHECK(topFace.uAxis() == vm::approx{uAxis});
    CHECK(topFace.vAxis() == vm::approx{vAxis});
    CHECK(topFace.uvAttributes() == attrs);
    checkValidProjectionMatrix(topFace);
  }
}

TEST_CASE("UvWrap")
{
  const auto worldBounds = vm::bbox3d{8192.0};
  auto material =
    gl::Material{"material", gl::createTextureResource(gl::Texture{64, 64})};

  SECTION("Cylindrical wrap on 24-sided shallow cone")
  {
    auto builder = BrushBuilder{MapFormat::Valve, worldBounds};
    auto cone = builder.createCone(
                  vm::bbox3d{{-64, -64, -24}, {64, 64, 24}},
                  EdgeAlignedCircle{24},
                  vm::axis::z,
                  "material")
                | kdl::value();
    attachMaterial(cone, material);

    const auto ctx = computeUvWrapContext(collectFacePtrs(cone));
    CHECK(ctx.axis == vm::approx{vm::vec3d{0, 0, 1}});
    CHECK(ctx.hasApex);
    CHECK(ctx.apexAxial == vm::approx{24.0, 1e-2});

    const auto apex = vm::vec3d{0, 0, 24};
    std::optional<float> firstApexV;
    size_t sideFaceCount = 0u;

    for (auto& face : cone.faces())
    {
      REQUIRE(applyUvWrap(face, ctx, UvWrapMode::Cylindrical, true).is_success());
      checkValidProjectionMatrix(face);

      if (face.vertexCount() == 3u)
      {
        ++sideFaceCount;
        CHECK(std::abs(face.uAxis().z()) < 1e-6);

        const auto apexV = face.uvCoords(apex).y();
        if (!firstApexV)
        {
          firstApexV = apexV;
        }
        else
        {
          CHECK(std::abs(apexV - *firstApexV) < 1e-3f);
        }
      }
    }

    CHECK(sideFaceCount == 24u);
  }

  SECTION("Cylindrical wrap on off-center inverted shallow cone")
  {
    auto builder = BrushBuilder{MapFormat::Valve, worldBounds};
    auto cone = builder.createCone(
                  vm::bbox3d{{-64, -64, -24}, {64, 64, 24}},
                  EdgeAlignedCircle{24},
                  vm::axis::z,
                  "material")
                | kdl::value();

    const auto xform =
      vm::translation_matrix(vm::vec3d{180, -140, 60})
      * vm::rotation_matrix(vm::to_radians(180.0), 0.0, 0.0);
    REQUIRE(cone.transform(worldBounds, xform, false).is_success());
    attachMaterial(cone, material);

    const auto ctx = computeUvWrapContext(collectFacePtrs(cone));
    CHECK(ctx.axis == vm::approx{vm::vec3d{0, 0, 1}});
    CHECK(ctx.hasApex);
    CHECK(ctx.apexAxial == vm::approx{ctx.minAxial, 1e-2});

    const auto apex = vm::vec3d{180, -140, 36};
    size_t sideFaceCount = 0u;

    for (auto& face : cone.faces())
    {
      REQUIRE(applyUvWrap(face, ctx, UvWrapMode::Cylindrical, true).is_success());
      checkValidProjectionMatrix(face);

      if (face.vertexCount() == 3u)
      {
        ++sideFaceCount;
        CHECK(std::abs(face.uAxis().z()) < 1e-6);

        const auto apexV = face.uvCoords(apex).y();
        CHECK(std::abs(apexV - std::round(apexV)) < 1e-3f);
      }
    }

    CHECK(sideFaceCount == 24u);
  }

  SECTION("Cylindrical wrap on 24-sided steep cone")
  {
    auto builder = BrushBuilder{MapFormat::Valve, worldBounds};
    auto cone = builder.createCone(
                  vm::bbox3d{{-32, -32, -64}, {32, 32, 64}},
                  EdgeAlignedCircle{24},
                  vm::axis::z,
                  "material")
                | kdl::value();
    attachMaterial(cone, material);

    SECTION("with all faces selected")
    {
      const auto ctx = computeUvWrapContext(collectFacePtrs(cone));
      CHECK(ctx.axis == vm::approx{vm::vec3d{0, 0, 1}});
      CHECK(ctx.hasApex);

      const auto apex = vm::vec3d{0, 0, 64};
      std::optional<float> firstApexV;

      for (auto& face : cone.faces())
      {
        REQUIRE(applyUvWrap(face, ctx, UvWrapMode::Cylindrical, true).is_success());
        checkValidProjectionMatrix(face);

        if (face.vertexCount() == 3u)
        {
          CHECK(std::abs(face.uAxis().z()) < 1e-6);
          const auto expectedDir = vm::normalize(vm::cross(ctx.axis, face.normal()));
          CHECK(face.uAxis() == vm::approx{expectedDir});

          const auto apexV = face.uvCoords(apex).y();
          if (!firstApexV)
          {
            firstApexV = apexV;
          }
          else
          {
            CHECK(std::abs(apexV - *firstApexV) < 1e-3f);
          }
        }
      }
    }

    SECTION("with only side faces selected (Step 2 axis detection)")
    {
      auto sideFaces = std::vector<const BrushFace*>{};
      for (const auto& face : cone.faces())
      {
        if (face.vertexCount() == 3u)
        {
          sideFaces.push_back(&face);
        }
      }
      REQUIRE(sideFaces.size() == 24u);

      const auto ctx = computeUvWrapContext(sideFaces);
      CHECK(ctx.axis == vm::approx{vm::vec3d{0, 0, 1}});
      CHECK(ctx.hasApex);
    }
  }

  SECTION("Cylindrical wrap on 24-sided vertical and horizontal cylinders")
  {
    auto builder = BrushBuilder{MapFormat::Valve, worldBounds};

    SECTION("vertical cylinder (+Z axis)")
    {
      auto cylinder = builder.createCylinder(
                        vm::bbox3d{{-64, -64, -64}, {64, 64, 64}},
                        EdgeAlignedCircle{24},
                        vm::axis::z,
                        "material")
                      | kdl::value();
      attachMaterial(cylinder, material);

      const auto ctx = computeUvWrapContext(collectFacePtrs(cylinder));
      CHECK(ctx.axis == vm::approx{vm::vec3d{0, 0, 1}});
      CHECK(!ctx.hasApex);

      auto sideFacesOnly = std::vector<const BrushFace*>{};
      for (const auto& face : cylinder.faces())
      {
        if (face.vertexCount() == 4u)
        {
          sideFacesOnly.push_back(&face);
        }
      }
      REQUIRE(sideFacesOnly.size() == 24u);
      CHECK(computeUvWrapContext(sideFacesOnly).axis == vm::approx{vm::vec3d{0, 0, 1}});

      const auto circ = 2.0 * vm::Cd::pi() * ctx.maxRadius;
      for (auto& face : cylinder.faces())
      {
        REQUIRE(applyUvWrap(face, ctx, UvWrapMode::Cylindrical, true).is_success());
        checkValidProjectionMatrix(face);

        if (face.vertexCount() == 4u)
        {
          CHECK(std::abs(face.uAxis().z()) < 1e-6);
          CHECK(face.vAxis() == vm::approx{vm::vec3d{0, 0, -1}});

          const auto repeats =
            circ / (64.0 * std::abs(static_cast<double>(face.uvAttributes().scale.x())));
          CHECK(repeats == vm::approx{std::round(repeats), 1e-4});
        }
      }
    }

    SECTION("horizontal cylinder (+X axis detected automatically)")
    {
      auto cylinder = builder.createCylinder(
                        vm::bbox3d{{-96, -48, -48}, {96, 48, 48}},
                        EdgeAlignedCircle{24},
                        vm::axis::x,
                        "material")
                      | kdl::value();
      attachMaterial(cylinder, material);

      const auto ctx = computeUvWrapContext(collectFacePtrs(cylinder));
      CHECK(ctx.axis == vm::approx{vm::vec3d{1, 0, 0}});
      CHECK(!ctx.hasApex);

      auto sideFacesOnly = std::vector<const BrushFace*>{};
      for (const auto& face : cylinder.faces())
      {
        if (face.vertexCount() == 4u)
        {
          sideFacesOnly.push_back(&face);
        }
      }
      REQUIRE(sideFacesOnly.size() == 24u);
      CHECK(computeUvWrapContext(sideFacesOnly).axis == vm::approx{vm::vec3d{1, 0, 0}});

      for (auto& face : cylinder.faces())
      {
        REQUIRE(applyUvWrap(face, ctx, UvWrapMode::Cylindrical, true).is_success());
        checkValidProjectionMatrix(face);

        if (face.vertexCount() == 4u)
        {
          CHECK(std::abs(face.uAxis().x()) < 1e-6);
          CHECK(face.vAxis() == vm::approx{vm::vec3d{-1, 0, 0}});
        }
        else
        {
          CHECK(face.uAxis() == vm::approx{vm::vec3d{0, 1, 0}});
          CHECK(face.vAxis() == vm::approx{vm::vec3d{0, 0, -1}});
        }
      }
    }
  }

  SECTION("Spherical wrap on quad sphere")
  {
    auto builder = BrushBuilder{MapFormat::Valve, worldBounds};

    SECTION("subdivided quad sphere")
    {
      auto sphere =
        builder.createQuadSphere(vm::bbox3d{{-64, -64, -64}, {64, 64, 64}}, 3, "material")
        | kdl::value();
      attachMaterial(sphere, material);

      const auto ctx = computeUvWrapContext(collectFacePtrs(sphere));
      CHECK(ctx.axis == vm::approx{vm::vec3d{0, 0, 1}});

      for (auto& face : sphere.faces())
      {
        REQUIRE(applyUvWrap(face, ctx, UvWrapMode::Spherical, true).is_success());
        checkValidProjectionMatrix(face);
      }
    }

    SECTION("minimal quad sphere exercises polar cap fallback")
    {
      auto sphere =
        builder.createQuadSphere(vm::bbox3d{{-64, -64, -64}, {64, 64, 64}}, 1, "material")
        | kdl::value();
      attachMaterial(sphere, material);

      const auto ctx = computeUvWrapContext(collectFacePtrs(sphere));
      CHECK(ctx.axis == vm::approx{vm::vec3d{0, 0, 1}});

      for (auto& face : sphere.faces())
      {
        REQUIRE(applyUvWrap(face, ctx, UvWrapMode::Spherical, true).is_success());
        checkValidProjectionMatrix(face);
      }
    }
  }

  SECTION("Planar and Box wrap modes including edge-on faces")
  {
    auto builder = BrushBuilder{MapFormat::Valve, worldBounds};

    SECTION("Planar on cuboid with strictly edge-on faces")
    {
      auto cuboid =
        builder.createCuboid(vm::vec3d{64, 128, 32}, "material") | kdl::value();
      attachMaterial(cuboid, material);

      const auto ctx = computeUvWrapContext(collectFacePtrs(cuboid));
      CHECK(ctx.meanNormal == vm::approx{vm::vec3d{0, 0, 1}});

      for (auto& face : cuboid.faces())
      {
        REQUIRE(applyUvWrap(face, ctx, UvWrapMode::Planar).is_success());
        checkValidProjectionMatrix(face);
      }
    }

    SECTION("Planar on dome / cone faces with oblique meanNormal")
    {
      auto cone = builder.createCone(
                    vm::bbox3d{{-64, -64, -24}, {64, 64, 24}},
                    EdgeAlignedCircle{24},
                    vm::axis::z,
                    "material")
                  | kdl::value();
      attachMaterial(cone, material);

      // Select subset biased to +X so meanNormal is oblique and some faces are edge-on
      auto subset = std::vector<const BrushFace*>{};
      for (const auto& face : cone.faces())
      {
        if (face.normal().x() > -0.2)
        {
          subset.push_back(&face);
        }
      }
      REQUIRE(!subset.empty());

      const auto ctx = computeUvWrapContext(subset);
      for (auto& face : cone.faces())
      {
        REQUIRE(applyUvWrap(face, ctx, UvWrapMode::Planar).is_success());
        checkValidProjectionMatrix(face);
      }
    }

    SECTION("Box on cuboid and rotated shallow cone")
    {
      auto cuboid =
        builder.createCuboid(vm::bbox3d{{-32, -64, -16}, {96, 64, 48}}, "material")
        | kdl::value();
      attachMaterial(cuboid, material);

      const auto cubeCtx = computeUvWrapContext(collectFacePtrs(cuboid));
      for (auto& face : cuboid.faces())
      {
        REQUIRE(applyUvWrap(face, cubeCtx, UvWrapMode::Box).is_success());
        checkValidProjectionMatrix(face);

        if (
          face.normal() == vm::vec3d{-1, 0, 0} || face.normal() == vm::vec3d{0, -1, 0}
          || face.normal() == vm::vec3d{0, 0, -1})
        {
          const auto minUv = face.uvCoords(cuboid.bounds().min);
          CHECK(std::abs(minUv.x() - std::round(minUv.x())) < 1e-4f);
          CHECK(std::abs(minUv.y() - std::round(minUv.y())) < 1e-4f);
        }
      }

      auto cone = builder.createCone(
                    vm::bbox3d{{-64, -64, -24}, {64, 64, 24}},
                    EdgeAlignedCircle{24},
                    vm::axis::z,
                    "material")
                  | kdl::value();
      REQUIRE(cone
                .transform(
                  worldBounds,
                  vm::rotation_matrix(vm::to_radians(25.0), vm::to_radians(15.0), 0.0),
                  false)
                .is_success());
      attachMaterial(cone, material);

      const auto coneCtx = computeUvWrapContext(collectFacePtrs(cone));
      for (auto& face : cone.faces())
      {
        REQUIRE(applyUvWrap(face, coneCtx, UvWrapMode::Box).is_success());
        checkValidProjectionMatrix(face);
      }
    }
  }
}

TEST_CASE("Map_Brushes::wrapUv")
{
  auto fixture = MapFixture{};

  SECTION("returns false on paraxial (Standard) map format")
  {
    auto& map = fixture.create(MapFixtureConfig{.mapFormat = MapFormat::Standard});
    auto builder = BrushBuilder{MapFormat::Standard, map.worldBounds()};
    auto* brushNode = new BrushNode{
      builder.createCone(
        vm::bbox3d{{-64, -64, -24}, {64, 64, 24}},
        EdgeAlignedCircle{24},
        vm::axis::z,
        "material")
      | kdl::value()};
    addNodes(map, {{&parentForNodes(map), {brushNode}}});
    selectNodes(map, {brushNode});
    const auto* undoNameBefore = map.undoCommandName();
    const auto undoNameBeforeValue = undoNameBefore ? *undoNameBefore : std::string{};

    CHECK(!wrapUv(map, UvWrapMode::Cylindrical));
    CHECK(!wrapUv(map, UvWrapMode::Spherical));
    CHECK(!wrapUv(map, UvWrapMode::Planar));
    CHECK(!wrapUv(map, UvWrapMode::Box));
    CHECK(map.undoCommandName() == undoNameBefore);
    if (undoNameBefore)
    {
      CHECK(*map.undoCommandName() == undoNameBeforeValue);
    }
  }

  SECTION("returns false when no faces are selected")
  {
    auto& map = fixture.create(QuakeFixtureConfig);
    CHECK(!wrapUv(map, UvWrapMode::Cylindrical));
  }

  SECTION("wraps selected cone on Valve map and supports undo/redo")
  {
    auto& map = fixture.create(QuakeFixtureConfig);
    auto builder = BrushBuilder{MapFormat::Valve, map.worldBounds()};
    auto* brushNode = new BrushNode{
      builder.createCone(
        vm::bbox3d{{-64, -64, -24}, {64, 64, 24}},
        EdgeAlignedCircle{24},
        vm::axis::z,
        "material")
      | kdl::value()};
    addNodes(map, {{&parentForNodes(map), {brushNode}}});
    selectNodes(map, {brushNode});

    const auto originalFirstUAxis = brushNode->brush().face(0).uAxis();

    REQUIRE(wrapUv(map, UvWrapMode::Cylindrical, true));
    REQUIRE(map.undoCommandName() != nullptr);
    CHECK(*map.undoCommandName() == "Wrap UV (Cylindrical)");

    for (const auto& face : brushNode->brush().faces())
    {
      checkValidProjectionMatrix(face);
      if (face.vertexCount() == 3u)
      {
        CHECK(std::abs(face.uAxis().z()) < 1e-6);
      }
    }

    map.undoCommand();
    CHECK(brushNode->brush().face(0).uAxis() == vm::approx{originalFirstUAxis});

    map.redoCommand();
    for (const auto& face : brushNode->brush().faces())
    {
      if (face.vertexCount() == 3u)
      {
        CHECK(std::abs(face.uAxis().z()) < 1e-6);
      }
    }

    REQUIRE(wrapUv(map, UvWrapMode::Spherical, true));
    REQUIRE(map.undoCommandName() != nullptr);
    CHECK(*map.undoCommandName() == "Wrap UV (Spherical)");

    REQUIRE(wrapUv(map, UvWrapMode::Planar));
    REQUIRE(map.undoCommandName() != nullptr);
    CHECK(*map.undoCommandName() == "Wrap UV (Planar)");

    REQUIRE(wrapUv(map, UvWrapMode::Box));
    REQUIRE(map.undoCommandName() != nullptr);
    CHECK(*map.undoCommandName() == "Wrap UV (Box)");
  }
}

} // namespace tb::mdl
