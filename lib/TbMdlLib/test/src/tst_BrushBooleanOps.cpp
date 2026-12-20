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

#include "mdl/Brush.h"
#include "mdl/BrushBooleanOps.h"
#include "mdl/BrushBuilder.h"
#include "mdl/BrushFace.h"
#include "mdl/BrushNode.h"
#include "mdl/CatchConfig.h"
#include "mdl/Entity.h"
#include "mdl/EntityNode.h"
#include "mdl/GroupNode.h"
#include "mdl/LayerNode.h"
#include "mdl/Map.h"
#include "mdl/MapFixture.h"
#include "mdl/Map_Groups.h"
#include "mdl/Map_NodeLocking.h"
#include "mdl/Map_NodeVisibility.h"
#include "mdl/Map_Nodes.h"
#include "mdl/Map_Selection.h"
#include "mdl/UvAttributes.h"
#include "mdl/WorldNode.h"

#include "kd/result.h"

#include "vm/bbox.h"
#include "vm/vec.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <string>
#include <vector>

namespace tb::mdl
{
namespace
{

BrushNode* addBox(
  Map& map,
  const vm::vec3d& min,
  const vm::vec3d& max,
  const std::string& material = "stone",
  const vm::vec2f& uvScale = vm::vec2f{1.0f, 1.0f})
{
  const auto builder = BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};
  auto brush = builder.createCuboid(vm::bbox3d{min, max}, material) | kdl::value();
  if (uvScale != vm::vec2f{1.0f, 1.0f})
  {
    for (auto& face : brush.faces())
    {
      auto attribs = face.uvAttributes();
      attribs.scale = uvScale;
      REQUIRE(face.setUvAttributes(attribs).is_success());
    }
  }
  auto* node = new BrushNode{std::move(brush)};
  REQUIRE(addNodes(map, {{&parentForNodes(map), {node}}}).size() == 1u);
  return node;
}

std::vector<BrushNode*> layerBrushes(const Map& map)
{
  auto result = std::vector<BrushNode*>{};
  for (auto* child : map.worldNode().defaultLayer()->children())
  {
    if (auto* brushNode = dynamic_cast<BrushNode*>(child))
    {
      result.push_back(brushNode);
    }
  }
  return result;
}

double totalBrushVolume(const std::vector<BrushNode*>& brushes)
{
  double total = 0.0;
  for (const auto* b : brushes)
  {
    total += brushVolume(b->brush());
  }
  return total;
}

bool anyPairOverlaps(const std::vector<BrushNode*>& brushes, const vm::bbox3d& worldBounds)
{
  for (size_t i = 0u; i < brushes.size(); ++i)
  {
    for (size_t j = i + 1u; j < brushes.size(); ++j)
    {
      if (brushesVolumetricallyOverlap(
            brushes[i]->brush(), brushes[j]->brush(), worldBounds))
      {
        return true;
      }
    }
  }
  return false;
}

} // namespace

TEST_CASE("BrushBooleanOps.OverlapAndVolume")
{
  auto fixture = MapFixture{};
  auto& map = fixture.create();
  const auto& wb = map.worldBounds();
  const auto builder = BrushBuilder{map.worldNode().mapFormat(), wb};

  const auto a =
    builder.createCuboid(vm::bbox3d{{0, 0, 0}, {64, 64, 64}}, "stone") | kdl::value();
  const auto bOverlap =
    builder.createCuboid(vm::bbox3d{{32, 0, 0}, {96, 64, 64}}, "brick") | kdl::value();
  const auto bFaceTouch =
    builder.createCuboid(vm::bbox3d{{64, 0, 0}, {128, 64, 64}}, "brick") | kdl::value();
  const auto bEdgeTouch =
    builder.createCuboid(vm::bbox3d{{64, 64, 0}, {128, 128, 64}}, "brick") | kdl::value();
  const auto bDisjoint =
    builder.createCuboid(vm::bbox3d{{200, 0, 0}, {264, 64, 64}}, "brick") | kdl::value();

  CHECK(brushVolume(a) == Catch::Approx(64.0 * 64.0 * 64.0).margin(1e-3));

  CHECK(brushesVolumetricallyOverlap(a, bOverlap, wb));
  const auto overlap = computeBrushOverlap(a, bOverlap, wb);
  REQUIRE(overlap.has_value());
  CHECK(brushVolume(*overlap) == Catch::Approx(32.0 * 64.0 * 64.0).margin(1e-3));

  // Face-touching, edge-touching, and disjoint brushes must NOT count as volumetric overlap
  CHECK_FALSE(brushesVolumetricallyOverlap(a, bFaceTouch, wb));
  CHECK_FALSE(computeBrushOverlap(a, bFaceTouch, wb).has_value());
  CHECK_FALSE(brushesVolumetricallyOverlap(a, bEdgeTouch, wb));
  CHECK_FALSE(brushesVolumetricallyOverlap(a, bDisjoint, wb));
}

TEST_CASE("BrushBooleanOps.FindOverlappingBrushesSpatialIndexAndGuards")
{
  auto fixture = MapFixture{};
  auto& map = fixture.create();

  auto* src = addBox(map, {0, 0, 0}, {64, 64, 64});
  auto* overlapOk = addBox(map, {32, 0, 0}, {96, 64, 64});
  auto* touchingOnly = addBox(map, {64, 0, 0}, {128, 64, 64});
  auto* disjoint = addBox(map, {256, 0, 0}, {320, 64, 64});
  auto* lockedOverlap = addBox(map, {0, 32, 0}, {64, 96, 64});
  auto* hiddenOverlap = addBox(map, {0, 0, 32}, {64, 64, 96});
  auto* groupedOverlap = addBox(map, {-32, 0, 0}, {32, 64, 64});

  lockNodes(map, {lockedOverlap});
  hideNodes(map, {hiddenOverlap});

  selectNodes(map, {groupedOverlap});
  REQUIRE(groupSelectedNodes(map, "closed_grp") != nullptr);
  deselectAll(map);

  const auto found = findOverlappingBrushes(map, {src});
  REQUIRE(found.size() == 1u);
  CHECK(found.front() == overlapOk);

  (void)touchingOnly;
  (void)disjoint;
}

TEST_CASE("BrushBooleanOps.Subtract")
{
  auto fixture = MapFixture{};
  auto& map = fixture.create();

  SECTION("Subtract with keepSource = false removes cutter, preserves UV scale, and undoes cleanly")
  {
    auto* target = addBox(map, {0, 0, 0}, {64, 64, 64}, "wall_mat", {2.0f, 0.5f});
    auto* cutter = addBox(map, {32, 32, 0}, {96, 96, 64}, "cut_mat");

    const auto res = executeBrushBoolean(
      map, BrushBooleanOp::Subtract, {cutter}, {target}, BrushBooleanOptions{false, false});

    REQUIRE(res.applied);
    CHECK(res.modifiedCount == 1u);
    CHECK(res.createdCount >= 2u);

    const auto remaining = layerBrushes(map);
    CHECK(remaining.size() == res.createdCount);
    const double expectedVol = (64.0 * 64.0 * 64.0) - (32.0 * 32.0 * 64.0);
    CHECK(totalBrushVolume(remaining) == Catch::Approx(expectedVol).margin(1e-2));
    CHECK_FALSE(anyPairOverlaps(remaining, map.worldBounds()));

    // Selection holds created fragments
    CHECK(map.selection().brushes.size() == res.createdCount);

    // Every face preserves target material and UV scale
    for (const auto* frag : remaining)
    {
      for (const auto& face : frag->brush().faces())
      {
        CHECK(face.materialName() == "wall_mat");
        CHECK(face.uvAttributes().scale.x() == Catch::Approx(2.0f).margin(1e-3f));
        CHECK(face.uvAttributes().scale.y() == Catch::Approx(0.5f).margin(1e-3f));
      }
    }

    // Single-step Undo & Redo
    REQUIRE(map.canUndoCommand());
    map.undoCommand();
    CHECK(layerBrushes(map).size() == 2u);
    REQUIRE(map.canRedoCommand());
    map.redoCommand();
    CHECK(layerBrushes(map).size() == res.createdCount);
  }

  SECTION("Subtract with keepSource = true retains and selects cutter")
  {
    auto* target = addBox(map, {0, 0, 0}, {64, 64, 64}, "wall_mat");
    auto* cutter = addBox(map, {32, 0, 0}, {96, 64, 64}, "cut_mat");

    const auto res = executeBrushBoolean(
      map, BrushBooleanOp::Subtract, {cutter}, {target}, BrushBooleanOptions{true, false});

    REQUIRE(res.applied);
    CHECK(res.modifiedCount == 1u);
    CHECK(res.createdCount == 1u);

    const auto remaining = layerBrushes(map);
    REQUIRE(remaining.size() == 2u);
    CHECK(std::ranges::find(remaining, cutter) != remaining.end());
    REQUIRE(map.selection().brushes.size() == 1u);
    CHECK(map.selection().brushes.front() == cutter);

    const auto* carved = remaining[0] == cutter ? remaining[1] : remaining[0];
    CHECK(brushVolume(carved->brush()) == Catch::Approx(32.0 * 64.0 * 64.0).margin(1e-2));
  }

  SECTION("Subtract with non-overlapping target is a safe no-op")
  {
    auto* target = addBox(map, {0, 0, 0}, {64, 64, 64});
    auto* cutter = addBox(map, {64, 0, 0}, {128, 64, 64}); // face-touching only

    const auto res = executeBrushBoolean(
      map, BrushBooleanOp::Subtract, {cutter}, {target}, BrushBooleanOptions{false, false});

    CHECK_FALSE(res.applied);
    CHECK(res.modifiedCount == 0u);
    CHECK(res.createdCount == 0u);
    CHECK(layerBrushes(map).size() == 2u);
  }
}

TEST_CASE("BrushBooleanOps.Union")
{
  auto fixture = MapFixture{};
  auto& map = fixture.create();

  SECTION("Convex overlapping union merges into a single brush")
  {
    auto* a = addBox(map, {0, 0, 0}, {64, 64, 64}, "stone");
    auto* b = addBox(map, {32, 0, 0}, {96, 64, 64}, "stone");

    const auto res = executeBrushBoolean(
      map, BrushBooleanOp::Union, {a, b}, {}, BrushBooleanOptions{false, false});

    REQUIRE(res.applied);
    CHECK(res.modifiedCount == 2u);
    CHECK(res.createdCount == 1u);

    const auto remaining = layerBrushes(map);
    REQUIRE(remaining.size() == 1u);
    CHECK(brushVolume(remaining.front()->brush()) == Catch::Approx(96.0 * 64.0 * 64.0).margin(1e-2));
    CHECK(map.selection().brushes.size() == 1u);

    // Single-step Undo/Redo
    REQUIRE(map.canUndoCommand());
    map.undoCommand();
    CHECK(layerBrushes(map).size() == 2u);
    REQUIRE(map.canRedoCommand());
    map.redoCommand();
    CHECK(layerBrushes(map).size() == 1u);
  }

  SECTION("Concave L-shape true boolean union preserves exact volume with zero interior overlap")
  {
    auto* a = addBox(map, {0, 0, 0}, {64, 32, 64}, "mat_a");
    auto* b = addBox(map, {0, 0, 0}, {32, 64, 64}, "mat_b");

    const auto res = executeBrushBoolean(
      map, BrushBooleanOp::Union, {a, b}, {}, BrushBooleanOptions{false, false});

    REQUIRE(res.applied);
    CHECK(res.modifiedCount == 2u);
    CHECK(res.createdCount >= 2u);

    const auto remaining = layerBrushes(map);
    CHECK(remaining.size() == res.createdCount);
    const double expectedVol =
      (64.0 * 32.0 * 64.0) + (32.0 * 64.0 * 64.0) - (32.0 * 32.0 * 64.0);
    CHECK(totalBrushVolume(remaining) == Catch::Approx(expectedVol).margin(1e-2));
    CHECK_FALSE(anyPairOverlaps(remaining, map.worldBounds()));
  }

  SECTION("Concave T-shape true boolean union of 3 brushes has exact volume and zero overlap")
  {
    auto* topBar = addBox(map, {0, 64, 0}, {96, 96, 64}, "mat_a");
    auto* stem = addBox(map, {32, 0, 0}, {64, 80, 64}, "mat_b");
    auto* foot = addBox(map, {16, 0, 0}, {80, 16, 64}, "mat_c");

    const auto res = executeBrushBoolean(
      map, BrushBooleanOp::Union, {topBar, stem, foot}, {}, BrushBooleanOptions{false, false});

    REQUIRE(res.applied);
    CHECK(res.modifiedCount == 3u);

    const auto remaining = layerBrushes(map);
    CHECK(remaining.size() == res.createdCount);
    // Exact volume: topBar(96*32*64) + stem_outside_top_and_foot(32*48*64) + foot(64*16*64)
    const double expectedVol =
      (96.0 * 32.0 * 64.0) + (32.0 * 48.0 * 64.0) + (64.0 * 16.0 * 64.0);
    CHECK(totalBrushVolume(remaining) == Catch::Approx(expectedVol).margin(1e-2));
    CHECK_FALSE(anyPairOverlaps(remaining, map.worldBounds()));
  }

  SECTION("convexHullUnion = true forces a single convex hull brush even on concave L-shape")
  {
    auto* a = addBox(map, {0, 0, 0}, {64, 32, 64}, "mat_a");
    auto* b = addBox(map, {0, 0, 0}, {32, 64, 64}, "mat_b");

    const auto res = executeBrushBoolean(
      map, BrushBooleanOp::Union, {a, b}, {}, BrushBooleanOptions{false, true});

    REQUIRE(res.applied);
    CHECK(res.modifiedCount == 2u);
    CHECK(res.createdCount == 1u);

    const auto remaining = layerBrushes(map);
    REQUIRE(remaining.size() == 1u);
    // Convex hull of L-shape (64x32 + 32x64) removes only the outer triangle (32x32/2)*64
    const double expectedHullVol = (64.0 * 64.0 - 0.5 * 32.0 * 32.0) * 64.0;
    CHECK(brushVolume(remaining.front()->brush()) == Catch::Approx(expectedHullVol).margin(1e-2));
  }

  SECTION("Disjoint brushes without convexHullUnion return applied = false without mutating map")
  {
    auto* a = addBox(map, {0, 0, 0}, {64, 64, 64});
    auto* b = addBox(map, {128, 0, 0}, {192, 64, 64});

    const auto res = executeBrushBoolean(
      map, BrushBooleanOp::Union, {a, b}, {}, BrushBooleanOptions{false, false});

    CHECK_FALSE(res.applied);
    CHECK(res.message.find("Convex Hull Merge") != std::string::npos);
    CHECK(layerBrushes(map).size() == 2u);
  }
}

TEST_CASE("BrushBooleanOps.Intersect")
{
  auto fixture = MapFixture{};
  auto& map = fixture.create();

  SECTION("Intersect with keepSource = false replaces operands with exact overlap and undoes cleanly")
  {
    auto* a = addBox(map, {0, 0, 0}, {64, 64, 64}, "mat_a");
    auto* b = addBox(map, {32, 16, 0}, {96, 80, 64}, "mat_b");

    const auto res = executeBrushBoolean(
      map, BrushBooleanOp::Intersect, {a}, {b}, BrushBooleanOptions{false, false});

    REQUIRE(res.applied);
    CHECK(res.modifiedCount == 2u);
    CHECK(res.createdCount == 1u);

    const auto remaining = layerBrushes(map);
    REQUIRE(remaining.size() == 1u);
    CHECK(brushVolume(remaining.front()->brush()) == Catch::Approx(32.0 * 48.0 * 64.0).margin(1e-2));
    CHECK(map.selection().brushes.size() == 1u);

    REQUIRE(map.canUndoCommand());
    map.undoCommand();
    CHECK(layerBrushes(map).size() == 2u);
    REQUIRE(map.canRedoCommand());
    map.redoCommand();
    CHECK(layerBrushes(map).size() == 1u);
  }

  SECTION("Intersect with keepSource = true keeps original brushes and creates overlap")
  {
    auto* a = addBox(map, {0, 0, 0}, {64, 64, 64}, "mat_a");
    auto* b = addBox(map, {32, 0, 0}, {96, 64, 64}, "mat_b");

    const auto res = executeBrushBoolean(
      map, BrushBooleanOp::Intersect, {a}, {b}, BrushBooleanOptions{true, false});

    REQUIRE(res.applied);
    CHECK(res.modifiedCount == 0u);
    CHECK(res.createdCount == 1u);

    const auto remaining = layerBrushes(map);
    REQUIRE(remaining.size() == 3u);
    REQUIRE(map.selection().brushes.size() == 1u);
    CHECK(
      brushVolume(map.selection().brushes.front()->brush())
      == Catch::Approx(32.0 * 64.0 * 64.0).margin(1e-2));
  }

  SECTION("Multi-selection intersect (targets empty) intersects all sources")
  {
    auto* a = addBox(map, {0, 0, 0}, {64, 64, 64});
    auto* b = addBox(map, {16, 0, 0}, {80, 64, 64});
    auto* c = addBox(map, {32, 16, 0}, {96, 48, 64});

    const auto res = executeBrushBoolean(
      map, BrushBooleanOp::Intersect, {a, b, c}, {}, BrushBooleanOptions{false, false});

    REQUIRE(res.applied);
    CHECK(res.createdCount == 1u);
    const auto remaining = layerBrushes(map);
    REQUIRE(remaining.size() == 1u);
    // Common intersection: x=[32,64], y=[16,48], z=[0,64]
    CHECK(brushVolume(remaining.front()->brush()) == Catch::Approx(32.0 * 32.0 * 64.0).margin(1e-2));
  }

  SECTION("Non-destructive on disjoint or face-touching brushes")
  {
    auto* a = addBox(map, {0, 0, 0}, {64, 64, 64});
    auto* bTouching = addBox(map, {64, 0, 0}, {128, 64, 64});
    auto* cDisjoint = addBox(map, {200, 0, 0}, {264, 64, 64});

    const auto resTouch = executeBrushBoolean(
      map, BrushBooleanOp::Intersect, {a}, {bTouching}, BrushBooleanOptions{false, false});
    CHECK_FALSE(resTouch.applied);
    CHECK(layerBrushes(map).size() == 3u);

    const auto resDisjoint = executeBrushBoolean(
      map, BrushBooleanOp::Intersect, {a, cDisjoint}, {}, BrushBooleanOptions{false, false});
    CHECK_FALSE(resDisjoint.applied);
    CHECK(layerBrushes(map).size() == 3u);
  }
}

TEST_CASE("BrushBooleanOps.EligibilityGuards")
{
  auto fixture = MapFixture{};
  auto& map = fixture.create();

  auto* src = addBox(map, {0, 0, 0}, {64, 64, 64});
  auto* lockedTarget = addBox(map, {32, 0, 0}, {96, 64, 64});
  auto* hiddenTarget = addBox(map, {0, 32, 0}, {64, 96, 64});
  auto* groupedTarget = addBox(map, {0, 0, 32}, {64, 64, 96});

  lockNodes(map, {lockedTarget});
  hideNodes(map, {hiddenTarget});
  selectNodes(map, {groupedTarget});
  REQUIRE(groupSelectedNodes(map, "closed_grp") != nullptr);
  deselectAll(map);

  const auto subRes = executeBrushBoolean(
    map,
    BrushBooleanOp::Subtract,
    {src},
    {lockedTarget, hiddenTarget, groupedTarget},
    BrushBooleanOptions{false, false});
  CHECK_FALSE(subRes.applied);

  const auto unionRes = executeBrushBoolean(
    map,
    BrushBooleanOp::Union,
    {src},
    {lockedTarget, hiddenTarget, groupedTarget},
    BrushBooleanOptions{false, false});
  CHECK_FALSE(unionRes.applied);

  const auto interRes = executeBrushBoolean(
    map,
    BrushBooleanOp::Intersect,
    {src},
    {lockedTarget, hiddenTarget, groupedTarget},
    BrushBooleanOptions{false, false});
  CHECK_FALSE(interRes.applied);

  // All 3 default-layer top-level brushes (src, lockedTarget, hiddenTarget) + group remain untouched
  CHECK(layerBrushes(map).size() == 3u);
}

TEST_CASE("BrushBooleanOps.AuditRegressions")
{
  SECTION("Multi-selection Intersect inside func_detail preserves entity and keyvalues [H2]")
  {
    auto fixture = MapFixture{};
    auto& map = fixture.create();
    const auto builder = BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};

    auto* detailEntity = new EntityNode{
      Entity{{{"classname", "func_detail"}, {"detail_tag", "42"}}}};
    auto* brushA = new BrushNode{
      builder.createCuboid(vm::bbox3d{{0, 0, 0}, {64, 64, 64}}, "stone") | kdl::value()};
    auto* brushB = new BrushNode{
      builder.createCuboid(vm::bbox3d{{32, 0, 0}, {96, 64, 64}}, "brick") | kdl::value()};
    REQUIRE(addNodes(map, {{&parentForNodes(map), {detailEntity}}}).size() == 1u);
    REQUIRE(addNodes(map, {{detailEntity, {brushA, brushB}}}).size() == 2u);

    const auto res = executeBrushBoolean(
      map, BrushBooleanOp::Intersect, {brushA, brushB}, {}, BrushBooleanOptions{false, false});

    REQUIRE(res.applied);
    CHECK(res.createdCount == 1u);
    CHECK(detailEntity->isDescendantOf(map.worldNode()));
    REQUIRE(detailEntity->entity().property("classname") != nullptr);
    CHECK(*detailEntity->entity().property("classname") == "func_detail");
    REQUIRE(detailEntity->entity().property("detail_tag") != nullptr);
    CHECK(*detailEntity->entity().property("detail_tag") == "42");
    REQUIRE(detailEntity->childCount() == 1u);
    auto* interNode = dynamic_cast<BrushNode*>(detailEntity->children().front());
    REQUIRE(interNode != nullptr);
    CHECK(brushVolume(interNode->brush()) == Catch::Approx(32.0 * 64.0 * 64.0).margin(1e-2));
  }

  SECTION("Mixed-parent Union preserves func_detail and worldspawn parents with zero overlap [H3]")
  {
    auto fixture = MapFixture{};
    auto& map = fixture.create();
    const auto builder = BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};

    // Collinear overlapping boxes (would collapse to 1 convex hull if same parent),
    // but one lives in worldspawn and one lives in func_detail.
    auto* worldBrush = addBox(map, {0, 0, 0}, {64, 64, 64}, "stone");
    auto* detailEntity = new EntityNode{Entity{{{"classname", "func_detail"}}}};
    auto* detailBrush = new BrushNode{
      builder.createCuboid(vm::bbox3d{{32, 0, 0}, {96, 64, 64}}, "brick") | kdl::value()};
    REQUIRE(addNodes(map, {{&parentForNodes(map), {detailEntity}}}).size() == 1u);
    REQUIRE(addNodes(map, {{detailEntity, {detailBrush}}}).size() == 1u);

    const auto res = executeBrushBoolean(
      map, BrushBooleanOp::Union, {worldBrush, detailBrush}, {}, BrushBooleanOptions{false, false});

    REQUIRE(res.applied);
    CHECK(detailEntity->isDescendantOf(map.worldNode()));
    CHECK(detailEntity->childCount() >= 1u);

    const auto worldRemaining = layerBrushes(map);
    CHECK(worldRemaining.size() >= 1u);

    auto allBrushes = worldRemaining;
    for (auto* child : detailEntity->children())
    {
      if (auto* b = dynamic_cast<BrushNode*>(child))
      {
        allBrushes.push_back(b);
      }
    }
    CHECK(totalBrushVolume(allBrushes) == Catch::Approx(96.0 * 64.0 * 64.0).margin(1e-2));
    CHECK_FALSE(anyPairOverlaps(allBrushes, map.worldBounds()));
  }

  SECTION("Paraxial Standard map rotated UV uAxis stays synced after Subtract [H4]")
  {
    auto fixture = MapFixture{};
    auto& map = fixture.create(MapFixtureConfig{.mapFormat = MapFormat::Standard});
    const auto builder = BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};

    auto targetBrush =
      builder.createCuboid(vm::bbox3d{{0, 0, 0}, {64, 64, 64}}, "stone") | kdl::value();
    const auto topIdx = targetBrush.findFace(vm::vec3d{0, 0, 1});
    REQUIRE(topIdx.has_value());
    auto topAttribs = targetBrush.face(*topIdx).uvAttributes();
    topAttribs.rotation = 45.0f;
    REQUIRE(targetBrush.face(*topIdx).setUvAttributes(topAttribs).is_success());
    const auto expectedUAxis = targetBrush.face(*topIdx).uAxis();
    const auto expectedVAxis = targetBrush.face(*topIdx).vAxis();

    auto* targetNode = new BrushNode{std::move(targetBrush)};
    REQUIRE(addNodes(map, {{&parentForNodes(map), {targetNode}}}).size() == 1u);
    auto* cutterNode = addBox(map, {32, 0, 0}, {96, 64, 64}, "cut");

    const auto res = executeBrushBoolean(
      map, BrushBooleanOp::Subtract, {cutterNode}, {targetNode}, BrushBooleanOptions{false, false});
    REQUIRE(res.applied);

    const auto remaining = layerBrushes(map);
    REQUIRE(remaining.size() == 1u);
    const auto fragTopIdx = remaining.front()->brush().findFace(vm::vec3d{0, 0, 1});
    REQUIRE(fragTopIdx.has_value());
    const auto& fragTop = remaining.front()->brush().face(*fragTopIdx);
    CHECK(fragTop.uvAttributes().rotation == Catch::Approx(45.0f).margin(1e-3f));
    CHECK(fragTop.uAxis().x() == Catch::Approx(expectedUAxis.x()).margin(1e-4));
    CHECK(fragTop.uAxis().y() == Catch::Approx(expectedUAxis.y()).margin(1e-4));
    CHECK(fragTop.uAxis().z() == Catch::Approx(expectedUAxis.z()).margin(1e-4));
    CHECK(fragTop.vAxis().x() == Catch::Approx(expectedVAxis.x()).margin(1e-4));
    CHECK(fragTop.vAxis().y() == Catch::Approx(expectedVAxis.y()).margin(1e-4));
    CHECK(fragTop.vAxis().z() == Catch::Approx(expectedVAxis.z()).margin(1e-4));
  }

  SECTION("Multi-source click-target Intersect produces zero overlapping output brushes [M2]")
  {
    auto fixture = MapFixture{};
    auto& map = fixture.create();

    auto* src1 = addBox(map, {0, 0, 0}, {48, 64, 64});
    auto* src2 = addBox(map, {16, 0, 0}, {64, 64, 64});
    auto* target = addBox(map, {0, 0, 0}, {64, 32, 64});

    const auto res = executeBrushBoolean(
      map, BrushBooleanOp::Intersect, {src1, src2}, {target}, BrushBooleanOptions{false, false});

    REQUIRE(res.applied);
    const auto remaining = layerBrushes(map);
    CHECK(remaining.size() >= 1u);
    CHECK_FALSE(anyPairOverlaps(remaining, map.worldBounds()));
    // Union of (src1 ∩ target) and (src2 ∩ target) is full target [0,64]x[0,32]x[0,64]
    CHECK(totalBrushVolume(remaining) == Catch::Approx(64.0 * 32.0 * 64.0).margin(1e-2));
  }

  SECTION("0.125-grid micro-brush overlap succeeds [L1]")
  {
    auto fixture = MapFixture{};
    auto& map = fixture.create();
    const auto& wb = map.worldBounds();
    const auto builder = BrushBuilder{map.worldNode().mapFormat(), wb};

    const auto microA =
      builder.createCuboid(vm::bbox3d{{0.0, 0.0, 0.0}, {0.25, 0.25, 0.25}}, "stone")
      | kdl::value();
    const auto microB =
      builder.createCuboid(vm::bbox3d{{0.125, 0.0, 0.0}, {0.375, 0.25, 0.25}}, "stone")
      | kdl::value();

    CHECK(brushesVolumetricallyOverlap(microA, microB, wb));
    const auto overlap = computeBrushOverlap(microA, microB, wb);
    REQUIRE(overlap.has_value());
    CHECK(brushVolume(*overlap) == Catch::Approx(0.125 * 0.25 * 0.25).margin(1e-5));
  }
}

} // namespace tb::mdl
