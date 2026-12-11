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
#include "gl/MaterialCollection.h"
#include "gl/MaterialManager.h"
#include "gl/Texture.h"
#include "gl/TextureResource.h"
#include "mdl/BezierPatch.h"
#include "mdl/Brush.h"
#include "mdl/BrushBuilder.h"
#include "mdl/BrushFace.h"
#include "mdl/BrushNode.h"
#include "mdl/CatchConfig.h"
#include "mdl/EditorContext.h"
#include "mdl/Entity.h"
#include "mdl/EntityNode.h"
#include "mdl/Group.h"
#include "mdl/GroupNode.h"
#include "mdl/Map.h"
#include "mdl/MapFixture.h"
#include "mdl/MapFormat.h"
#include "mdl/Map_Assets.h"
#include "mdl/Map_Brushes.h"
#include "mdl/Map_Nodes.h"
#include "mdl/Map_Patches.h"
#include "mdl/Map_Selection.h"
#include "mdl/PatchNode.h"
#include "mdl/PatchPrimitives.h"
#include "mdl/PatchUtils.h"
#include "mdl/PatchUv.h"
#include "mdl/PushSelection.h"
#include "mdl/Selection.h"
#include "mdl/TestFactory.h"
#include "mdl/UvAttributes.h"
#include "mdl/WorldNode.h"

#include "kd/result.h"

#include "vm/approx.h"
#include "vm/bbox.h"
#include "vm/constants.h"
#include "vm/scalar.h"
#include "vm/vec.h"
#include "vm/vec_io.h" // IWYU pragma: keep

#include <cmath>
#include <optional>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_vector.hpp>

namespace tb::mdl
{
namespace
{

BezierPatch makeFlatZPatch(
  const double minX,
  const double minY,
  const double maxX,
  const double maxY,
  const double z,
  const std::string& materialName = "material",
  const double scale = 64.0)
{
  auto cps = std::vector<BezierPatch::Point>{};
  cps.reserve(9u);
  for (size_t r = 0u; r < 3u; ++r)
  {
    const double ty = static_cast<double>(r) / 2.0;
    const double y = vm::mix(maxY, minY, ty);
    for (size_t c = 0u; c < 3u; ++c)
    {
      const double tx = static_cast<double>(c) / 2.0;
      const double x = vm::mix(minX, maxX, tx);
      cps.push_back(BezierPatch::Point{x, y, z, x / scale, -y / scale});
    }
  }
  return BezierPatch{3u, 3u, std::move(cps), materialName};
}

void checkAllUvsFinite(const BezierPatch& patch)
{
  for (const auto& cp : patch.controlPoints())
  {
    CHECK(std::isfinite(cp[3]));
    CHECK(std::isfinite(cp[4]));
  }
}

void checkUvBounds(
  const BezierPatch& patch,
  const double expectedMinU,
  const double expectedMaxU,
  const double expectedMinV,
  const double expectedMaxV,
  const double eps = 1e-4)
{
  const auto& cps = patch.controlPoints();
  REQUIRE(!cps.empty());
  double minU = cps.front()[3];
  double maxU = cps.front()[3];
  double minV = cps.front()[4];
  double maxV = cps.front()[4];
  for (const auto& cp : cps)
  {
    minU = std::min(minU, cp[3]);
    maxU = std::max(maxU, cp[3]);
    minV = std::min(minV, cp[4]);
    maxV = std::max(maxV, cp[4]);
  }
  CHECK(minU == vm::approx{expectedMinU, eps});
  CHECK(maxU == vm::approx{expectedMaxU, eps});
  CHECK(minV == vm::approx{expectedMinV, eps});
  CHECK(maxV == vm::approx{expectedMaxV, eps});
}

} // namespace

TEST_CASE("PatchUv.patchTextureSizeAndSummary")
{
  auto mat64 = gl::Material{"stone", gl::createTextureResource(gl::Texture{64, 64})};
  auto matRect = gl::Material{"trim", gl::createTextureResource(gl::Texture{64, 128})};

  SECTION("untextured patch returns {64, 64} texture size")
  {
    const auto patch = makeFlatZPatch(0.0, 0.0, 128.0, 128.0, 0.0, "stone");
    CHECK(patchTextureSize(patch) == vm::vec2f{64.0f, 64.0f});
  }

  SECTION("textured 64x64 patch computes offset, scale, and rotation")
  {
    auto patch = makeFlatZPatch(0.0, -128.0, 128.0, 0.0, 0.0, "stone");
    patch.setMaterial(&mat64);
    CHECK(patchTextureSize(patch) == vm::vec2f{64.0f, 64.0f});

    const auto summary = computePatchUvSummary(patch);
    CHECK(summary.offset == vm::approx{vm::vec2f{0.0f, 0.0f}});
    CHECK(summary.scale == vm::approx{vm::vec2f{1.0f, 1.0f}});
    CHECK(summary.rotation == vm::approx{0.0f});
  }

  SECTION("preserves negative scale sign after flipping")
  {
    auto patch = makeFlatZPatch(0.0, -128.0, 128.0, 0.0, 0.0, "stone");
    patch.setMaterial(&mat64);

    flipPatchUv(patch, true, false);
    const auto flippedU = computePatchUvSummary(patch);
    CHECK(flippedU.scale.x() == vm::approx{-1.0f});
    CHECK(flippedU.scale.y() == vm::approx{1.0f});

    flipPatchUv(patch, true, false);
    flipPatchUv(patch, false, true);
    const auto flippedV = computePatchUvSummary(patch);
    CHECK(flippedV.scale.x() == vm::approx{1.0f});
    CHECK(flippedV.scale.y() == vm::approx{-1.0f});
  }

  SECTION("non-square texture rotates in texel space without shearing")
  {
    auto patch = makeFlatZPatch(0.0, -128.0, 128.0, 0.0, 0.0, "trim");
    patch.setMaterial(&matRect);
    for (size_t r = 0u; r < 3u; ++r)
    {
      for (size_t c = 0u; c < 3u; ++c)
      {
        auto& cp = patch.controlPoint(r, c);
        cp[3] = cp.x() / 64.0;
        cp[4] = -cp.y() / 128.0;
      }
    }

    const auto before = computePatchUvSummary(patch);
    CHECK(before.scale == vm::approx{vm::vec2f{1.0f, 1.0f}});
    CHECK(before.rotation == vm::approx{0.0f});

    rotatePatchUv(patch, 90.0f);
    const auto after = computePatchUvSummary(patch);
    CHECK(after.scale == vm::approx{vm::vec2f{1.0f, 1.0f}, 1e-3f});
    CHECK(after.rotation == vm::approx{90.0f, 1e-3f});
  }
}

TEST_CASE("PatchUv.applyFaceToPatch")
{
  const auto worldBounds = vm::bbox3d{8192.0};
  auto mat = gl::Material{"brick", gl::createTextureResource(gl::Texture{64, 128})};

  auto builder = BrushBuilder{MapFormat::Valve, worldBounds};
  auto cube = builder.createCube(128.0, "brick") | kdl::value();

  const auto topIdx = cube.findFace(vm::vec3d{0, 0, 1});
  const auto sideIdx = cube.findFace(vm::vec3d{1, 0, 0});
  REQUIRE(topIdx);
  REQUIRE(sideIdx);

  auto& topFace = cube.face(*topIdx);
  topFace.setMaterial(&mat);
  REQUIRE(topFace
            .setUvAttributes(UvAttributes{
              .offset = {16.0f, 32.0f},
              .scale = {2.0f, 0.5f},
              .rotation = 30.0f,
            })
            .is_success());

  auto& sideFace = cube.face(*sideIdx);
  sideFace.setMaterial(&mat);

  SECTION("flat patch under Projection matches sourceFace.uvCoords exactly")
  {
    auto patch = makeFlatZPatch(64.0, -64.0, 192.0, 64.0, 64.0, "old");
    applyFaceToPatch(patch, topFace, WrapStyle::Projection);

    CHECK(patch.materialName() == "brick");
    for (const auto& cp : patch.controlPoints())
    {
      const auto expectedUv = vm::vec2d{topFace.uvCoords(cp.xyz())};
      CHECK(cp[3] == vm::approx{expectedUv.x(), 1e-5});
      CHECK(cp[4] == vm::approx{expectedUv.y(), 1e-5});
    }
  }

  SECTION("materialOnly=true changes only materialName and preserves UVs")
  {
    auto patch = makeFlatZPatch(0.0, 0.0, 64.0, 64.0, 0.0, "old");
    const auto originalCps = patch.controlPoints();

    applyFaceToPatch(patch, topFace, WrapStyle::Projection, std::nullopt, true);
    CHECK(patch.materialName() == "brick");
    CHECK(patch.controlPoints() == originalCps);
  }

  SECTION("curved cylinder patch wraps cleanly under both Projection and Rotation")
  {
    auto cylPatches = createPatchCylinder(
                        vm::bbox3d{{-64, -64, -64}, {64, 64, 64}},
                        vm::axis::z,
                        3u,
                        9u,
                        false,
                        16.0,
                        "old")
                      | kdl::value();
    REQUIRE(cylPatches.size() == 3u);

    for (const auto style : {WrapStyle::Projection, WrapStyle::Rotation})
    {
      auto tube = cylPatches[0];
      const auto hit = vm::vec3d{64.0, 0.0, 64.0};
      applyFaceToPatch(tube, sideFace, style, hit);

      CHECK(tube.materialName() == "brick");
      checkAllUvsFinite(tube);

      const auto expectedAnchorUv = vm::vec2d{sideFace.uvCoords(tube.controlPoint(0u, 0u).xyz())};
      CHECK(tube.controlPoint(0u, 0u)[3] == vm::approx{expectedAnchorUv.x(), 1e-5});
      CHECK(tube.controlPoint(0u, 0u)[4] == vm::approx{expectedAnchorUv.y(), 1e-5});

      const double uSpan =
        std::abs(tube.controlPoint(0u, tube.pointColumnCount() - 1u)[3] - tube.controlPoint(0u, 0u)[3]);
      const double vSpan =
        std::abs(tube.controlPoint(tube.pointRowCount() - 1u, 0u)[4] - tube.controlPoint(0u, 0u)[4]);
      CHECK(uSpan > 1.0);
      CHECK(vSpan > 0.5);
    }
  }

  SECTION("cone patch wraps without apex column slanting")
  {
    auto conePatches =
      createPatchCone(vm::bbox3d{{-64, -64, -48}, {64, 64, 48}}, vm::axis::z, 3u, 31u, "old")
      | kdl::value();
    REQUIRE(conePatches.size() == 2u);
    REQUIRE(conePatches[0].pointColumnCount() == 31u);

    for (const auto style : {WrapStyle::Projection, WrapStyle::Rotation})
    {
      auto coneBody = conePatches[0];
      applyFaceToPatch(coneBody, sideFace, style, vm::vec3d{64.0, 0.0, -48.0});

      CHECK(coneBody.materialName() == "brick");
      checkAllUvsFinite(coneBody);

      // Apex row (row 0) should receive the same unwrapped column U spacing as the base row
      const size_t lastCol = coneBody.pointColumnCount() - 1u;
      const size_t lastRow = coneBody.pointRowCount() - 1u;
      const double apexUSpan =
        std::abs(coneBody.controlPoint(0u, lastCol)[3] - coneBody.controlPoint(0u, 0u)[3]);
      const double baseUSpan =
        std::abs(coneBody.controlPoint(lastRow, lastCol)[3] - coneBody.controlPoint(lastRow, 0u)[3]);
      CHECK(apexUSpan > 1.0);
      CHECK(apexUSpan == vm::approx{baseUSpan, 1e-5});

      // Base row and apex row differ in V by slant length
      const double vDiff =
        std::abs(coneBody.controlPoint(lastRow, 0u)[4] - coneBody.controlPoint(0u, 0u)[4]);
      CHECK(vDiff > 0.5);
    }
  }
}

TEST_CASE("PatchUv.applyPatchToPatchAndFace")
{
  const auto worldBounds = vm::bbox3d{8192.0};
  auto mat = gl::Material{"tile", gl::createTextureResource(gl::Texture{64, 64})};

  auto srcPatch = makeFlatZPatch(0.0, -64.0, 64.0, 0.0, 0.0, "tile", 32.0);
  srcPatch.setMaterial(&mat);

  SECTION("applyPatchToPatch projects seamlessly onto adjacent flat patch")
  {
    auto targetPatch = makeFlatZPatch(64.0, -64.0, 128.0, 0.0, 0.0, "old", 64.0);
    applyPatchToPatch(targetPatch, srcPatch, WrapStyle::Projection);

    CHECK(targetPatch.materialName() == "tile");
    // Shared seam edge at x = 64 should match sourcePatch column 2 exactly
    for (size_t r = 0u; r < 3u; ++r)
    {
      CHECK(targetPatch.controlPoint(r, 0u)[3] == vm::approx{srcPatch.controlPoint(r, 2u)[3], 1e-5});
      CHECK(targetPatch.controlPoint(r, 0u)[4] == vm::approx{srcPatch.controlPoint(r, 2u)[4], 1e-5});
    }
    // Right edge at x = 128 continues at 1/32 scale
    CHECK(targetPatch.controlPoint(0u, 2u)[3] == vm::approx{4.0, 1e-5});
  }

  SECTION("applyPatchToPatch wraps onto curved cylinder patch")
  {
    auto cylPatches = createPatchCylinder(
                        vm::bbox3d{{-64, -64, -64}, {64, 64, 64}},
                        vm::axis::z,
                        3u,
                        9u,
                        false,
                        16.0,
                        "old")
                      | kdl::value();
    auto tube = cylPatches[0];
    applyPatchToPatch(tube, srcPatch, WrapStyle::Rotation);

    CHECK(tube.materialName() == "tile");
    checkAllUvsFinite(tube);
    const double uSpan =
      std::abs(tube.controlPoint(0u, tube.pointColumnCount() - 1u)[3] - tube.controlPoint(0u, 0u)[3]);
    CHECK(uSpan > 1.0);
  }

  SECTION("applyPatchToPatch falls back to material-only when source UVs are degenerate")
  {
    auto degenSrc = makeFlatZPatch(0.0, 0.0, 64.0, 64.0, 0.0, "tile");
    for (size_t r = 0u; r < 3u; ++r)
    {
      for (size_t c = 0u; c < 3u; ++c)
      {
        auto& cp = degenSrc.controlPoint(r, c);
        cp[3] = 0.0;
        cp[4] = 0.0;
      }
    }

    auto target = makeFlatZPatch(0.0, -64.0, 64.0, 0.0, 0.0, "old");
    const auto origCps = target.controlPoints();
    applyPatchToPatch(target, degenSrc, WrapStyle::Projection);

    CHECK(target.materialName() == "tile");
    CHECK(target.controlPoints() == origCps);
  }

  SECTION("applyPatchToFace transfers UVs to ParallelUvCoordSystem brush faces")
  {
    auto builder = BrushBuilder{MapFormat::Valve, worldBounds};
    auto cube = builder.createCube(64.0, "old") | kdl::value();
    const auto topIdx = cube.findFace(vm::vec3d{0, 0, 1});
    const auto sideIdx = cube.findFace(vm::vec3d{1, 0, 0});
    REQUIRE(topIdx);
    REQUIRE(sideIdx);

    auto& topFace = cube.face(*topIdx);
    topFace.setMaterial(&mat);
    applyPatchToFace(topFace, srcPatch, WrapStyle::Projection);

    CHECK(topFace.materialName() == "tile");
    for (size_t r = 0u; r < 3u; ++r)
    {
      for (size_t c = 0u; c < 3u; ++c)
      {
        const auto& cp = srcPatch.controlPoint(r, c);
        const auto faceUv = vm::vec2d{topFace.uvCoords(cp.xyz())};
        CHECK(faceUv.x() == vm::approx{cp[3], 1e-4});
        CHECK(faceUv.y() == vm::approx{cp[4], 1e-4});
      }
    }

    auto& sideFace = cube.face(*sideIdx);
    sideFace.setMaterial(&mat);
    applyPatchToFace(sideFace, srcPatch, WrapStyle::Projection);
    CHECK(sideFace.materialName() == "tile");
    CHECK(!vm::is_zero(vm::cross(sideFace.uAxis(), sideFace.vAxis()), 1e-6));

    applyPatchToFace(sideFace, srcPatch, WrapStyle::Rotation);
    CHECK(!vm::is_zero(vm::cross(sideFace.uAxis(), sideFace.vAxis()), 1e-6));
  }

  SECTION("applyPatchToFace materialOnly and Paraxial fallback set material only")
  {
    auto stdBuilder = BrushBuilder{MapFormat::Standard, worldBounds};
    auto stdCube = stdBuilder.createCube(64.0, "old") | kdl::value();
    auto& paraxialFace = stdCube.faces().front();
    const auto origAttrs = paraxialFace.uvAttributes();

    applyPatchToFace(paraxialFace, srcPatch, WrapStyle::Projection);
    CHECK(paraxialFace.materialName() == "tile");
    CHECK(paraxialFace.uvAttributes() == origAttrs);

    auto valveBuilder = BrushBuilder{MapFormat::Valve, worldBounds};
    auto valveCube = valveBuilder.createCube(64.0, "old") | kdl::value();
    auto& valveFace = valveCube.faces().front();
    const auto origValveAttrs = valveFace.uvAttributes();

    applyPatchToFace(valveFace, srcPatch, WrapStyle::Projection, true);
    CHECK(valveFace.materialName() == "tile");
    CHECK(valveFace.uvAttributes() == origValveAttrs);
  }
}

TEST_CASE("PatchUv.directTransformAndAlignmentOps")
{
  auto mat = gl::Material{"tex", gl::createTextureResource(gl::Texture{64, 64})};

  SECTION("setPatchUvOffset and setPatchUvScale round-trip through summary")
  {
    auto patch = makeFlatZPatch(0.0, -64.0, 64.0, 0.0, 0.0, "tex");
    patch.setMaterial(&mat);

    setPatchUvOffset(patch, 16.0f, -24.0f);
    auto summary = computePatchUvSummary(patch);
    CHECK(summary.offset == vm::approx{vm::vec2f{16.0f, -24.0f}, 1e-4f});

    setPatchUvScale(patch, 2.0f, -0.5f);
    summary = computePatchUvSummary(patch);
    CHECK(summary.scale.x() == vm::approx{2.0f, 1e-4f});
    CHECK(summary.scale.y() == vm::approx{-0.5f, 1e-4f});

    // Zero scale clamps cleanly away from zero without NaN
    setPatchUvScale(patch, 0.0f, 1.0f);
    checkAllUvsFinite(patch);
  }

  SECTION("setPatchUvRotation and alignPatchUv cycle 90-degree alignments")
  {
    auto patch = makeFlatZPatch(0.0, -64.0, 64.0, 0.0, 0.0, "tex");
    patch.setMaterial(&mat);

    setPatchUvRotation(patch, 35.0f);
    CHECK(computePatchUvSummary(patch).rotation == vm::approx{35.0f, 1e-3f});

    alignPatchUv(patch, UvPolicy::best);
    CHECK(computePatchUvSummary(patch).rotation == vm::approx{0.0f, 1e-3f});

    alignPatchUv(patch, UvPolicy::next);
    CHECK(computePatchUvSummary(patch).rotation == vm::approx{90.0f, 1e-3f});

    alignPatchUv(patch, UvPolicy::next);
    CHECK(computePatchUvSummary(patch).rotation == vm::approx{180.0f, 1e-3f});

    alignPatchUv(patch, UvPolicy::prev);
    CHECK(computePatchUvSummary(patch).rotation == vm::approx{90.0f, 1e-3f});
  }

  SECTION("flipPatchUvCameraRelative and translatePatchUv")
  {
    auto patch = makeFlatZPatch(0.0, -64.0, 64.0, 0.0, 0.0, "tex");
    patch.setMaterial(&mat);

    const auto cameraUp = vm::vec3d{0, 1, 0};
    const auto cameraRight = vm::vec3d{1, 0, 0};

    flipPatchUvCameraRelative(patch, cameraUp, cameraRight, vm::direction::left);
    CHECK(computePatchUvSummary(patch).scale.x() == vm::approx{-1.0f, 1e-4f});
    CHECK(computePatchUvSummary(patch).scale.y() == vm::approx{1.0f, 1e-4f});

    // Restore horizontal flip
    flipPatchUvCameraRelative(patch, cameraUp, cameraRight, vm::direction::right);
    CHECK(computePatchUvSummary(patch).scale.x() == vm::approx{1.0f, 1e-4f});

    const auto oldOff = computePatchUvSummary(patch).offset;
    translatePatchUv(patch, cameraUp, cameraRight, vm::vec2f{16.0f, 8.0f});
    const auto newOff = computePatchUvSummary(patch).offset;
    CHECK(newOff.x() == vm::approx{oldOff.x() - 16.0f, 1e-4f});
    CHECK(newOff.y() == vm::approx{oldOff.y() + 8.0f, 1e-4f});
  }

  SECTION("autoFitPatchUv and fitPatchUv")
  {
    auto patch = makeFlatZPatch(32.0, -96.0, 160.0, -32.0, 0.0, "tex");
    patch.setMaterial(&mat);

    autoFitPatchUv(patch);
    checkUvBounds(patch, 0.0, 1.0, 0.0, 1.0);

    // Scale to 0.5 tile span (pivoting on cp(0,0)) and test trimSheet vs fitToFace
    setPatchUvScale(patch, 2.0f, 2.0f);
    fitPatchUv(patch, UvFitDirection::Horizontal, UvPolicy::best, UvFitMode::fitToFace);
    checkUvBounds(patch, 0.0, 1.0, 0.0, 0.5);

    fitPatchUv(patch, UvFitDirection::Vertical, UvPolicy::best, UvFitMode::trimSheet);
    checkUvBounds(patch, 0.0, 1.0, 0.0, 0.5);

    // Degenerate zero-span fallback
    for (size_t r = 0u; r < 3u; ++r)
    {
      for (size_t c = 0u; c < 3u; ++c)
      {
        auto& cp = patch.controlPoint(r, c);
        cp[3] = 0.5;
        cp[4] = 0.5;
      }
    }
    autoFitPatchUv(patch);
    checkUvBounds(patch, 0.0, 1.0, 0.0, 1.0);
  }

  SECTION("justifyPatchUv aligns edges and cycles subdivisions")
  {
    auto patch = makeFlatZPatch(0.0, -32.0, 32.0, 0.0, 0.0, "tex");
    patch.setMaterial(&mat);
    setPatchUvOffset(patch, 16.0f, 16.0f);

    justifyPatchUv(patch, UvJustifyDirection::Left, UvPolicy::best);
    checkUvBounds(patch, 0.0, 0.5, 0.25, 0.75);

    justifyPatchUv(patch, UvJustifyDirection::Right, UvPolicy::best);
    checkUvBounds(patch, 0.5, 1.0, 0.25, 0.75);

    justifyPatchUv(patch, UvJustifyDirection::Up, UvPolicy::best);
    checkUvBounds(patch, 0.5, 1.0, 0.0, 0.5);

    justifyPatchUv(patch, UvJustifyDirection::Down, UvPolicy::best);
    checkUvBounds(patch, 0.5, 1.0, 0.5, 1.0);

    justifyPatchUv(patch, UvJustifyDirection::Left, UvPolicy::best);
    checkUvBounds(patch, 0.0, 0.5, 0.5, 1.0);
    justifyPatchUv(patch, UvJustifyDirection::Left, UvPolicy::next);
    checkUvBounds(patch, 0.5, 1.0, 0.5, 1.0);
  }

  SECTION("resetPatchUv and resetPatchUvToWorld handle untextured virtual {64, 64}")
  {
    auto untextured = makeFlatZPatch(0.0, 0.0, 128.0, 128.0, 0.0, "mat");
    autoFitPatchUv(untextured);

    resetPatchUv(untextured, UvAttributes{.scale = {1.0f, 1.0f}});
    CHECK(untextured.controlPoint(0u, 0u)[3] == vm::approx{0.0, 1e-5});
    CHECK(untextured.controlPoint(0u, 0u)[4] == vm::approx{0.0, 1e-5});
    CHECK(untextured.controlPoint(2u, 2u)[3] == vm::approx{2.0, 1e-5});
    CHECK(untextured.controlPoint(2u, 2u)[4] == vm::approx{2.0, 1e-5});

    resetPatchUvToWorld(untextured, UvAttributes{.scale = {2.0f, 2.0f}});
    for (const auto& cp : untextured.controlPoints())
    {
      CHECK(cp[3] == vm::approx{cp.x() / 128.0, 1e-5});
      CHECK(cp[4] == vm::approx{-cp.y() / 128.0, 1e-5});
    }
  }
}

TEST_CASE("PatchUv.wrapPatchUv")
{
  auto mat = gl::Material{"wrap", gl::createTextureResource(gl::Texture{64, 64})};

  SECTION("Cylindrical unwrap reaches 2*pi repeats smoothly at closed seam")
  {
    auto cylPatches = createPatchCylinder(
                        vm::bbox3d{{-64, -64, -64}, {64, 64, 64}},
                        vm::axis::z,
                        3u,
                        9u,
                        false,
                        16.0,
                        "wrap")
                      | kdl::value();
    auto tube = cylPatches[0];
    tube.setMaterial(&mat);

    const auto bounds = vm::bbox3d{{-64, -64, -64}, {64, 64, 64}};
    wrapPatchUv(tube, bounds, vm::vec3d{0, 0, 1}, UvWrapMode::Cylindrical, true);

    const size_t cols = tube.pointColumnCount();
    const double uStart = tube.controlPoint(0u, 0u)[3];
    const double uEnd = tube.controlPoint(0u, cols - 1u)[3];

    // Circumference = 2 * pi * 64 ~ 402.12 -> rounds to 6 repeats of 64
    CHECK(uStart == vm::approx{0.0, 1e-4});
    CHECK(uEnd == vm::approx{6.0, 1e-4});
    for (size_t c = 0u; c + 1u < cols; ++c)
    {
      CHECK(tube.controlPoint(0u, c + 1u)[3] > tube.controlPoint(0u, c)[3]);
    }
    CHECK(tube.controlPoint(0u, 0u)[4] == vm::approx{0.0, 1e-4});
    CHECK(tube.controlPoint(2u, 0u)[4] == vm::approx{2.0, 1e-4});
  }

  SECTION("Spherical wrap on hemispheres")
  {
    auto domes = createPatchUvSphere(
                   vm::bbox3d{{-64, -64, -64}, {64, 64, 64}}, vm::axis::z, 5u, 9u, "wrap")
                 | kdl::value();
    REQUIRE(domes.size() == 2u);
    auto north = domes[0];
    north.setMaterial(&mat);

    wrapPatchUv(
      north,
      vm::bbox3d{{-64, -64, -64}, {64, 64, 64}},
      vm::vec3d{0, 0, 1},
      UvWrapMode::Spherical,
      true);
    checkAllUvsFinite(north);
    const size_t cols = north.pointColumnCount();
    CHECK(north.controlPoint(2u, cols - 1u)[3] - north.controlPoint(2u, 0u)[3]
          == vm::approx{6.0, 1e-4});
    CHECK(north.controlPoint(0u, 0u)[4] == vm::approx{0.0, 1e-4});
    CHECK(north.controlPoint(north.pointRowCount() - 1u, 0u)[4] > 1.0);
  }

  SECTION("Planar and Box wrap modes")
  {
    auto cuboid =
      createPatchCuboid(vm::bbox3d{{0, 0, 0}, {128, 128, 64}}, 3u, 3u, "wrap")
      | kdl::value();
    REQUIRE(cuboid.size() == 6u);

    auto top = cuboid[0];
    top.setMaterial(&mat);
    wrapPatchUv(
      top, vm::bbox3d{{0, 0, 0}, {128, 128, 64}}, vm::vec3d{0, 0, 1}, UvWrapMode::Planar);
    checkAllUvsFinite(top);
    CHECK(top.controlPoint(0u, 2u)[3] - top.controlPoint(0u, 0u)[3]
          == vm::approx{2.0, 1e-4});

    for (auto& p : cuboid)
    {
      p.setMaterial(&mat);
      wrapPatchUv(
        p, vm::bbox3d{{0, 0, 0}, {128, 128, 64}}, vm::vec3d{0, 0, 1}, UvWrapMode::Box);
      checkAllUvsFinite(p);
    }
    // Bottom (-Z) face shares bounds.min corner (0, 0, 0)
    CHECK(cuboid[1].controlPoint(0u, 0u)[3] == vm::approx{0.0, 1e-4});
    CHECK(cuboid[1].controlPoint(0u, 0u)[4] == vm::approx{0.0, 1e-4});
  }
}

TEST_CASE("Selection.allPatches")
{
  using namespace Catch::Matchers;

  auto fixture = MapFixture{};
  auto& map = fixture.create();

  auto* outerGroup = new GroupNode{Group{"outer"}};
  auto* innerGroup = new GroupNode{Group{"inner"}};
  auto* entityNode = new EntityNode{Entity{}};

  auto* standalonePatch = createPatchNode("mat");
  auto* nestedPatch = createPatchNode("mat");
  auto* entityPatch = createPatchNode("mat");

  innerGroup->addChild(nestedPatch);
  outerGroup->addChild(innerGroup);
  entityNode->addChild(entityPatch);

  addNodes(map, {{&parentForNodes(map), {outerGroup, entityNode, standalonePatch}}});

  CHECK(map.selection().allPatches().empty());

  selectNodes(map, {standalonePatch});
  CHECK_THAT(
    map.selection().allPatches(), UnorderedEquals(std::vector<PatchNode*>{standalonePatch}));

  selectNodes(map, {outerGroup});
  CHECK_THAT(
    map.selection().allPatches(),
    UnorderedEquals(std::vector<PatchNode*>{standalonePatch, nestedPatch}));

  deselectAll(map);
  CHECK(map.selection().allPatches().empty());

  selectNodes(map, {entityNode});
  CHECK_THAT(
    map.selection().allPatches(), UnorderedEquals(std::vector<PatchNode*>{entityPatch}));
}

TEST_CASE("Map_Patches.uvOperationsAndUndoRedo")
{
  auto fixture = MapFixture{};
  auto& map = fixture.create(QuakeFixtureConfig);

  auto* groupNode = new GroupNode{Group{"patch_group"}};
  auto* patchNode = createPatchNode("old_mat");
  groupNode->addChild(patchNode);

  auto cyl =
    createPatchCylinder(
      vm::bbox3d{{-64, -64, -64}, {64, 64, 64}}, vm::axis::z, 3u, 9u, false, 16.0, "old_mat")
    | kdl::value();
  auto* cylNode = new PatchNode{cyl[0]};

  addNodes(map, {{&parentForNodes(map), {groupNode, cylNode}}});

  SECTION("setPatchMaterial acts on grouped patches via Selection::allPatches")
  {
    selectNodes(map, {groupNode});
    REQUIRE(setPatchMaterial(map, "new_mat"));
    CHECK(patchNode->patch().materialName() == "new_mat");

    map.undoCommand();
    CHECK(patchNode->patch().materialName() == "old_mat");

    map.redoCommand();
    CHECK(patchNode->patch().materialName() == "new_mat");
  }

  SECTION("applyBrushFaceToPatch and applyPatchToPatch support undo and redo")
  {
    const auto builder = BrushBuilder{MapFormat::Valve, map.worldBounds()};
    const auto cube = builder.createCube(64.0, "face_mat") | kdl::value();
    const auto& sourceFace = cube.faces().front();
    const auto originalCps = patchNode->patch().controlPoints();

    REQUIRE(applyBrushFaceToPatch(map, sourceFace, *patchNode, WrapStyle::Projection));
    CHECK(patchNode->patch().materialName() == "face_mat");

    map.undoCommand();
    CHECK(patchNode->patch().materialName() == "old_mat");
    CHECK(patchNode->patch().controlPoints() == originalCps);

    map.redoCommand();
    CHECK(patchNode->patch().materialName() == "face_mat");

    auto srcPatch = makeFlatZPatch(0.0, -64.0, 64.0, 0.0, 0.0, "src_patch_mat");
    REQUIRE(applyPatchToPatch(map, srcPatch, *patchNode, WrapStyle::Rotation));
    CHECK(patchNode->patch().materialName() == "src_patch_mat");

    map.undoCommand();
    CHECK(patchNode->patch().materialName() == "face_mat");
  }

  SECTION("selection UV commands mutate patch and round-trip undo/redo")
  {
    selectNodes(map, {patchNode});
    const auto originalCps = patchNode->patch().controlPoints();

    REQUIRE(autoFitPatchUv(map));
    checkUvBounds(patchNode->patch(), 0.0, 1.0, 0.0, 1.0);

    map.undoCommand();
    CHECK(patchNode->patch().controlPoints() == originalCps);

    map.redoCommand();
    checkUvBounds(patchNode->patch(), 0.0, 1.0, 0.0, 1.0);

    REQUIRE(flipPatchUv(map, true, false));
    REQUIRE(rotatePatchUv(map, 90.0f));
    REQUIRE(setPatchUvOffset(map, 0.25f, 0.5f));
    REQUIRE(setPatchUvScale(map, 2.0f, 1.0f));
    REQUIRE(setPatchUvRotation(map, 45.0f));
    REQUIRE(alignPatchUv(map, UvPolicy::best));
    REQUIRE(justifyPatchUv(map, UvJustifyDirection::Left, UvPolicy::best));
    REQUIRE(fitPatchUv(map, UvFitDirection::Horizontal, UvPolicy::best, UvFitMode::fitToFace));
    REQUIRE(translatePatchUv(map, vm::vec3f{0, 1, 0}, vm::vec3f{1, 0, 0}, vm::vec2f{8, 8}));
    REQUIRE(flipPatchUvCameraRelative(
      map, vm::vec3f{0, 1, 0}, vm::vec3f{1, 0, 0}, vm::direction::left));
    REQUIRE(resetPatchUv(map));
    REQUIRE(resetPatchUvToWorld(map));

    checkAllUvsFinite(patchNode->patch());
  }

  SECTION("wrapPatchUv detects symmetry axis and supports undo/redo")
  {
    deselectAll(map);
    CHECK(!wrapPatchUv(map, UvWrapMode::Cylindrical));

    selectNodes(map, {cylNode});
    const auto origCylCps = cylNode->patch().controlPoints();

    REQUIRE(wrapPatchUv(map, UvWrapMode::Cylindrical, true));
    REQUIRE(map.undoCommandName() != nullptr);
    CHECK(*map.undoCommandName() == "Wrap UV (Cylindrical)");
    checkAllUvsFinite(cylNode->patch());

    const size_t cols = cylNode->patch().pointColumnCount();
    CHECK(cylNode->patch().controlPoint(0u, cols - 1u)[3]
          > cylNode->patch().controlPoint(0u, 0u)[3] + 1.0);

    map.undoCommand();
    CHECK(cylNode->patch().controlPoints() == origCylCps);

    map.redoCommand();
    CHECK(cylNode->patch().controlPoint(0u, cols - 1u)[3]
          > cylNode->patch().controlPoint(0u, 0u)[3] + 1.0);
  }
}

TEST_CASE("PatchUv.scaleGuardsAndUntexturedConsistency")
{
  SECTION("untextured patch consistently uses 64x64 fallback size")
  {
    auto patch = makeFlatZPatch(0.0, -64.0, 64.0, 0.0, 0.0, "missing");
    CHECK(patchTextureSize(patch) == vm::vec2f{64.0f, 64.0f});
  }

  SECTION("setPatchUvScale ignores zero scale and preserves rotation on rotated patch")
  {
    auto mat = gl::Material{"tex", gl::createTextureResource(gl::Texture{64, 64})};
    auto patch = makeFlatZPatch(0.0, -64.0, 64.0, 0.0, 0.0, "tex");
    patch.setMaterial(&mat);

    const auto origCps = patch.controlPoints();
    setPatchUvScale(patch, 0.0f, std::nullopt);
    CHECK(patch.controlPoints() == origCps);

    setPatchUvRotation(patch, 45.0f);
    setPatchUvScale(patch, 2.0f, std::nullopt);
    const auto summary = computePatchUvSummary(patch);
    CHECK(summary.rotation == vm::approx{45.0f, 1e-2f});
    CHECK(summary.scale.x() == vm::approx{2.0f, 1e-2f});
    CHECK(summary.scale.y() == vm::approx{1.0f, 1e-2f});
  }

  SECTION("setPatchUvScale and setPatchUvRotation keep cp(0,0) offset invariant")
  {
    auto mat = gl::Material{"tex", gl::createTextureResource(gl::Texture{64, 64})};
    auto patch = makeFlatZPatch(0.0, -64.0, 64.0, 0.0, 0.0, "tex");
    patch.setMaterial(&mat);

    setPatchUvOffset(patch, 12.0f, -8.0f);
    const auto offBefore = computePatchUvSummary(patch).offset;

    setPatchUvScale(patch, 2.0f, 0.5f);
    CHECK(computePatchUvSummary(patch).offset == vm::approx{offBefore, 1e-4f});

    setPatchUvRotation(patch, 30.0f);
    CHECK(computePatchUvSummary(patch).offset == vm::approx{offBefore, 1e-4f});
  }

  SECTION("translatePatchUvInUvSpace, rotatePatchUvAbout, and scalePatchUvAbout")
  {
    auto mat = gl::Material{"tex", gl::createTextureResource(gl::Texture{64, 64})};
    auto patch = makeFlatZPatch(0.0, -64.0, 64.0, 0.0, 0.0, "tex");
    patch.setMaterial(&mat);

    translatePatchUvInUvSpace(patch, vm::vec2f{16.0f, -32.0f});
    CHECK(computePatchUvSummary(patch).offset == vm::approx{vm::vec2f{16.0f, -32.0f}, 1e-4f});

    const auto pivot = vm::vec2f{16.0f, -32.0f};
    scalePatchUvAbout(patch, vm::vec2f{0.5f, 0.5f}, pivot);
    CHECK(computePatchUvSummary(patch).offset == vm::approx{pivot, 1e-4f});
    CHECK(computePatchUvSummary(patch).scale == vm::approx{vm::vec2f{2.0f, 2.0f}, 1e-3f});

    rotatePatchUvAbout(patch, 90.0f, pivot);
    CHECK(computePatchUvSummary(patch).offset == vm::approx{pivot, 1e-4f});
    CHECK(computePatchUvSummary(patch).rotation == vm::approx{90.0f, 1e-3f});
  }

  SECTION("non-finite parameters are safe no-ops and 90-deg negative scale stays stable")
  {
    auto mat = gl::Material{"tex", gl::createTextureResource(gl::Texture{64, 64})};
    auto patch = makeFlatZPatch(0.0, -64.0, 64.0, 0.0, 0.0, "tex");
    patch.setMaterial(&mat);

    const float nanVal = std::numeric_limits<float>::quiet_NaN();
    const float infVal = std::numeric_limits<float>::infinity();
    const auto origCps = patch.controlPoints();
    setPatchUvOffset(patch, nanVal, 10.0f);
    setPatchUvScale(patch, nanVal, std::nullopt);
    setPatchUvScale(patch, infVal, std::nullopt);
    rotatePatchUvAbout(patch, 45.0f, vm::vec2f{nanVal, 0.0f});
    scalePatchUvAbout(patch, vm::vec2f{2.0f, 2.0f}, vm::vec2f{0.0f, infVal});
    CHECK(patch.controlPoints() == origCps);

    setPatchUvRotation(patch, 90.0f);
    setPatchUvScale(patch, -1.0f, std::nullopt);
    const auto flipped = computePatchUvSummary(patch);
    CHECK(flipped.scale.x() == vm::approx{-1.0f, 1e-2f});
    CHECK(flipped.scale.y() == vm::approx{1.0f, 1e-2f});

    setPatchUvScale(patch, -2.0f, std::nullopt);
    const auto scaled = computePatchUvSummary(patch);
    CHECK(scaled.scale.x() == vm::approx{-2.0f, 1e-2f});
    CHECK(scaled.scale.y() == vm::approx{1.0f, 1e-2f});
  }

  SECTION("Map_Patches no-op UV calls push no undo command")
  {
    auto fixture = MapFixture{};
    auto& map = fixture.create();
    auto* patchNode = new PatchNode{makeFlatZPatch(0.0, -64.0, 64.0, 0.0, 0.0, "tex")};
    addNodes(map, {{&parentForNodes(map), {patchNode}}});
    selectNodes(map, {patchNode});

    const auto* beforeUndo = map.undoCommandName();
    CHECK_FALSE(translatePatchUvInUvSpace(map, vm::vec2f{0.0f, 0.0f}));
    CHECK_FALSE(rotatePatchUvAbout(map, 0.0f, vm::vec2f{0.0f, 0.0f}));
    CHECK_FALSE(scalePatchUvAbout(map, vm::vec2f{1.0f, 1.0f}, vm::vec2f{0.0f, 0.0f}));
    CHECK(map.undoCommandName() == beforeUndo);
  }
}

TEST_CASE("PatchUv.exitCrashRegressionAndFaceSelection")
{
  SECTION("NodeContents strips BezierPatch material so reloadMaterialCollections and Map destruction never crash")
  {
    auto fixture = MapFixture{};
    auto& map = fixture.create();
    {
      auto mats = std::vector<gl::Material>{};
      mats.emplace_back("tex_a", gl::createTextureResource(gl::Texture{64, 64}));
      mats.emplace_back("tex_b", gl::createTextureResource(gl::Texture{64, 64}));
      auto cols = std::vector<gl::MaterialCollection>{};
      cols.emplace_back("test", std::move(mats));
      map.materialManager().setMaterialCollections(std::move(cols));
    }

    auto* patchNode = new PatchNode{makeFlatZPatch(0.0, -64.0, 64.0, 0.0, 0.0, "tex_a")};
    addNodes(map, {{&parentForNodes(map), {patchNode}}});
    REQUIRE(patchNode->patch().material() != nullptr);
    CHECK(patchNode->patch().material()->usageCount() == 1u);

    // Mutate patch UVs and material -> creates SwapNodeContentsCommand holding NodeContents(BezierPatch)
    selectPatchFaces(map, {patchNode});
    REQUIRE(translatePatchUvInUvSpace(map, vm::vec2f{16.0f, 8.0f}));
    REQUIRE(setPatchMaterial(map, "tex_b"));
    REQUIRE(patchNode->patch().material() != nullptr);
    CHECK(patchNode->patch().material()->name() == "tex_b");

    // Reloading material collections destroys all old gl::Material objects; undo history
    // must NOT hold dangling AssetReference<gl::Material> pointers.
    reloadMaterialCollections(map);
    map.undoCommand();
    CHECK(patchNode->patch().materialName() == "tex_a");
    // Destroying fixture/Map here exercises ~CommandProcessor -> ~NodeContents -> ~BezierPatch
  }

  SECTION("selectPatchFaces enables face-mode selection, UV ops, undo/redo, and PushSelection")
  {
    auto fixture = MapFixture{};
    auto& map = fixture.create(MapFixtureConfig{.mapFormat = MapFormat::Valve});

    auto* patchNode = new PatchNode{makeFlatZPatch(0.0, -64.0, 64.0, 0.0, 0.0, "tex_a")};
    addNodes(map, {{&parentForNodes(map), {patchNode}}});

    selectPatchFaces(map, {patchNode});
    CHECK(patchNode->faceSelected());
    CHECK_FALSE(patchNode->selected());
    CHECK_FALSE(map.selection().hasNodes());
    CHECK(map.selection().hasPatchFaces());
    CHECK(map.selection().hasAnyFaces());
    CHECK(map.selection().hasAny());
    CHECK(map.selection().allPatches() == std::vector<PatchNode*>{patchNode});
    CHECK(map.currentMaterialName() == "tex_a");

    // UV operations operate on face-selected patches directly
    REQUIRE(
      translatePatchUv(map, vm::vec3f{0, 1, 0}, vm::vec3f{1, 0, 0}, vm::vec2f{16.0f, 0.0f}));
    CHECK(computePatchUvSummary(patchNode->patch()).offset.x() == vm::approx{-16.0f, 1e-3f});
    REQUIRE(rotatePatchUv(map, 90.0f));
    CHECK(computePatchUvSummary(patchNode->patch()).rotation == vm::approx{90.0f, 1e-3f});
    REQUIRE(setPatchMaterial(map, "tex_b"));
    CHECK(patchNode->patch().materialName() == "tex_b");

    // Deselect and undo back to patch face selection
    deselectAll(map);
    CHECK_FALSE(patchNode->faceSelected());
    CHECK_FALSE(map.selection().hasPatchFaces());
    map.undoCommand();
    CHECK(patchNode->faceSelected());
    CHECK(map.selection().patchFaces == std::vector<PatchNode*>{patchNode});
  }

  SECTION("mixed brushFaces + patchFaces via convertToFaceSelection, PushSelection, closed group, and removal")
  {
    auto fixture = MapFixture{};
    auto& map = fixture.create(MapFixtureConfig{.mapFormat = MapFormat::Valve});
    const auto builder = BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};

    auto* brushNode = new BrushNode{
      builder.createCuboid(vm::bbox3d{{0, 0, 0}, {64, 64, 64}}, "wall") | kdl::value()};
    auto* patchNode = new PatchNode{makeFlatZPatch(128.0, 0.0, 192.0, 64.0, 0.0, "patch")};
    auto* groupNode = new GroupNode{Group{"closed_group"}};
    auto* groupedPatch =
      new PatchNode{makeFlatZPatch(256.0, 0.0, 320.0, 64.0, 0.0, "grouped")};
    groupNode->addChild(groupedPatch);

    addNodes(map, {{&parentForNodes(map), {brushNode, patchNode, groupNode}}});

    // Patch inside closed group is selectable as a patch face (matching brush faces)
    CHECK_FALSE(map.editorContext().selectable(*groupedPatch));
    CHECK(map.editorContext().selectablePatchFace(*groupedPatch));
    selectPatchFaces(map, {groupedPatch});
    CHECK(groupedPatch->faceSelected());
    CHECK(map.selection().patchFaces == std::vector<PatchNode*>{groupedPatch});
    deselectAll(map);

    // Converting mixed brush + patch node selection produces both brushFaces and patchFaces
    selectNodes(map, {brushNode, patchNode});
    convertToFaceSelection(map);
    CHECK_FALSE(map.selection().hasNodes());
    CHECK(map.selection().brushFaces.size() == brushNode->brush().faceCount());
    CHECK(map.selection().patchFaces == std::vector<PatchNode*>{patchNode});

    // PushSelection preserves BOTH brushFaces and patchFaces
    {
      const auto push = PushSelection{map};
      deselectAll(map);
      CHECK_FALSE(map.selection().hasAny());
    }
    CHECK(map.selection().brushFaces.size() == brushNode->brush().faceCount());
    CHECK(map.selection().patchFaces == std::vector<PatchNode*>{patchNode});

    // Removing a face-selected patch cleanly removes it from Selection::patchFaces
    removeNodes(map, {patchNode});
    CHECK(map.selection().patchFaces.empty());
  }
}

} // namespace tb::mdl
