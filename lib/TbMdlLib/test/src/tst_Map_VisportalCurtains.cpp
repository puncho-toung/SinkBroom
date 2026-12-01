/*
 Copyright (C) 2026 NecroGame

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
#include "mdl/BrushBuilder.h"
#include "mdl/BrushFace.h"
#include "mdl/BrushNode.h"
#include "mdl/CatchConfig.h"
#include "mdl/Entity.h"
#include "mdl/EntityNode.h"
#include "mdl/Layer.h"
#include "mdl/LayerNode.h"
#include "mdl/Map_Layers.h"
#include "mdl/Map.h"
#include "mdl/MapFixture.h"
#include "mdl/MapFormat.h"
#include "mdl/GroupNode.h"
#include "mdl/Map_Groups.h"
#include "mdl/Map_Nodes.h"
#include "mdl/Map_Selection.h"
#include "mdl/Map_VisportalCurtains.h"
#include "mdl/Selection.h"
#include "mdl/WorldNode.h"

#include "kd/result.h"

#include "vm/bbox.h"
#include "vm/vec.h"
#include "vm/vec_io.h" // IWYU pragma: keep

#include <cmath>
#include <string>
#include <variant>
#include <vector>

#include <catch2/catch_test_macros.hpp>

namespace tb::mdl
{
namespace
{

const auto CurtainWorldBounds = vm::bbox3d{131072.0};

// an opaque material of the test fixture's Doom 3 materials (tb_test.mtr)
const auto PostMaterial = std::string{"tb_test/wall"};

Result<VisportalCurtainPlan> plan(const VisportalCurtainSettings& settings)
{
  return planVisportalCurtains(
    settings,
    MapFormat::Doom3_Valve,
    CurtainWorldBounds,
    UvAttributes{},
    SurfaceAttributes{},
    "post");
}

std::string errorText(const Result<VisportalCurtainPlan>& result)
{
  return result.is_error()
           ? std::visit([](const auto& e) { return e.msg; }, result.error())
           : std::string{};
}

size_t countFaces(const Brush& brush, const std::string& material)
{
  auto count = size_t(0);
  for (const auto& face : brush.faces())
  {
    if (face.materialName() == material)
    {
      ++count;
    }
  }
  return count;
}

bool whole(const double v)
{
  return v == std::round(v);
}

// Every vertex and every face's three plane points lie on whole units.
bool onWholeUnits(const Brush& brush)
{
  for (const auto& p : brush.vertexPositions())
  {
    if (!whole(p.x()) || !whole(p.y()) || !whole(p.z()))
    {
      return false;
    }
  }
  for (const auto& face : brush.faces())
  {
    for (const auto& p : face.points())
    {
      if (!whole(p.x()) || !whole(p.y()) || !whole(p.z()))
      {
        return false;
      }
    }
  }
  return true;
}

const BrushFace& portalFace(const Brush& brush)
{
  return brush.face(*brush.findFace(CurtainPortalMaterial));
}

bool insideXY(const vm::vec3d& p, const vm::bbox3d& box)
{
  return p.x() > box.min.x() && p.x() < box.max.x() && p.y() > box.min.y()
         && p.y() < box.max.y();
}

// Two curtains whose visportal faces lie on one plane may meet only inside a post: dmap
// gives touching coplanar visportals one portal between them.
bool coplanarCurtainsMeetInPosts(const VisportalCurtainPlan& p)
{
  for (size_t i = 0; i < p.curtains.size(); ++i)
  {
    for (size_t j = i + 1; j < p.curtains.size(); ++j)
    {
      const auto& a = portalFace(p.curtains[i]).boundary();
      const auto& b = portalFace(p.curtains[j]).boundary();
      if (a.normal != b.normal || a.distance != b.distance)
      {
        continue;
      }
      const auto& ba = p.curtains[i].bounds();
      const auto& bb = p.curtains[j].bounds();
      if (!ba.intersects(bb))
      {
        continue;
      }
      const auto meet = vm::intersect(ba, bb).center();
      auto covered = false;
      for (const auto& post : p.posts)
      {
        covered = covered || insideXY(meet, post.bounds());
      }
      if (!covered)
      {
        return false;
      }
    }
  }
  return true;
}

void checkCurtain(const Brush& curtain, const double bottom, const double top)
{
  CHECK(curtain.faceCount() == 6u);
  CHECK(countFaces(curtain, CurtainPortalMaterial) == 1u);
  CHECK(countFaces(curtain, CurtainOtherMaterial) == 5u);
  CHECK(curtain.bounds().min.z() == bottom);
  CHECK(curtain.bounds().max.z() == top);
  CHECK(onWholeUnits(curtain));
}

void checkPost(const Brush& post, const double bottom, const double top)
{
  CHECK(post.faceCount() == 6u);
  CHECK(countFaces(post, "post") == 6u);
  CHECK(post.bounds().min.z() == bottom);
  CHECK(post.bounds().max.z() == top);
  CHECK(onWholeUnits(post));
}

} // namespace

TEST_CASE("Map_VisportalCurtains")
{
  SECTION("planVisportalCurtains")
  {
    auto settings = VisportalCurtainSettings{};
    settings.region = vm::bbox3d{{-8192, -8192, -512}, {8192, 8192, 3072}};
    settings.spacing = 4096;
    settings.bottomZ = -544;
    settings.topZ = 3104;

    SECTION("A 4096 grid over 16384 units: 16 cells, 24 curtains, 21 posts")
    {
      const auto result = plan(settings);
      REQUIRE(result.is_success());
      const auto& p = result.value();

      // c = 4 cells a side give 2c(c - 1) = 24 curtains, one per pair of neighbours.
      CHECK(p.curtains.size() == 24u);
      CHECK(p.posts.size() == 21u);
      for (const auto& curtain : p.curtains)
      {
        checkCurtain(curtain, -544, 3104);
        const auto& face = portalFace(curtain);
        const auto alongX = face.normal() == vm::vec3d{1, 0, 0};
        CHECK((alongX || face.normal() == vm::vec3d{0, 1, 0}));
        const auto size = curtain.bounds().size();
        CHECK((alongX ? size.x() : size.y()) == CurtainThickness);
        CHECK((alongX ? size.y() : size.x()) == 4096.0);
      }

      auto inner = size_t(0);
      auto edge = size_t(0);
      for (const auto& post : p.posts)
      {
        checkPost(post, -544, 3104);
        const auto size = post.bounds().size();
        if (size.x() == 128.0 && size.y() == 128.0)
        {
          ++inner;
        }
        if ((size.x() == 64.0) != (size.y() == 64.0))
        {
          ++edge;
        }
        CHECK(post.bounds().min.x() >= -8192.0);
        CHECK(post.bounds().max.x() <= 8192.0);
        CHECK(post.bounds().min.y() >= -8192.0);
        CHECK(post.bounds().max.y() <= 8192.0);
      }
      CHECK(inner == 9u);
      CHECK(edge == 12u);
      CHECK(coplanarCurtainsMeetInPosts(p));
    }

    SECTION("Grid lines on the region's edges are left out")
    {
      settings.spacing = 8192;
      const auto result = plan(settings);
      REQUIRE(result.is_success());
      CHECK(result.value().curtains.size() == 4u);
      CHECK(result.value().posts.size() == 5u);
    }

    SECTION("A grid line nearer than two posts to the region's edge is left out")
    {
      // lines at +-16384 lie 16 inside the edges of +-16400: left out, 8 x 8 cells remain
      settings.region = vm::bbox3d{{-16400, -16400, -512}, {16400, 16400, 3072}};
      const auto wide = plan(settings);
      REQUIRE(wide.is_success());
      CHECK(wide.value().curtains.size() == 112u);
      CHECK(wide.value().posts.size() == 77u);

      // the origin 64 puts the first lines 64 from the edges of +-16384
      settings.region = vm::bbox3d{{-16384, -16384, -512}, {16384, 16384, 3072}};
      settings.originX = 64;
      settings.originY = 64;
      const auto shifted = plan(settings);
      REQUIRE(shifted.is_success());
      CHECK(shifted.value().curtains.size() == 112u);
      CHECK(shifted.value().posts.size() == 77u);
      for (const auto& curtain : shifted.value().curtains)
      {
        const auto size = curtain.bounds().size();
        CHECK(std::max(size.x(), size.y()) >= CurtainMinSpacing);
      }
    }

    SECTION("A region inside the span: its lines, each curtain wall to wall")
    {
      settings.region = vm::bbox3d{{-4096, -4096, -512}, {4096, 4096, 3072}};
      settings.span = vm::bbox3d{{-8192, -8192, -512}, {8192, 8192, 3072}};
      const auto result = plan(settings);
      REQUIRE(result.is_success());
      const auto& p = result.value();
      // the lines x = 0 and y = 0, each from wall to wall: 2 + 2 curtains, 5 posts
      CHECK(p.curtains.size() == 4u);
      CHECK(p.posts.size() == 5u);
      for (const auto& curtain : p.curtains)
      {
        const auto& b = curtain.bounds();
        CHECK(
          (b.min.x() == -8192.0 || b.max.x() == 8192.0 || b.min.y() == -8192.0
           || b.max.y() == 8192.0));
      }
      CHECK(coplanarCurtainsMeetInPosts(p));
    }

    SECTION("A grid past the game's PVS portal limit is refused")
    {
      // 119 lines each way: 28,560 curtains, 57,120 PVS portals, 43,197 brushes
      settings.region = vm::bbox3d{{-30720, -30720, -512}, {30720, 30720, 3072}};
      settings.spacing = 512;
      const auto result = plan(settings);
      CHECK(result.is_error());
      CHECK(errorText(result).find("PVS") != std::string::npos);
    }

    SECTION("The origin moves the grid")
    {
      settings.originX = 2048;
      settings.originY = 2048;
      const auto result = plan(settings);
      REQUIRE(result.is_success());
      // lines at -6144, -2048, 2048, 6144 each way: 4 x 5 + 4 x 5 curtains
      CHECK(result.value().curtains.size() == 40u);
      for (const auto& curtain : result.value().curtains)
      {
        const auto& face = portalFace(curtain);
        const auto c = face.normal() == vm::vec3d{1, 0, 0}
                         ? curtain.bounds().center().x()
                         : curtain.bounds().center().y();
        CHECK(std::fmod(std::abs(c - 2048.0), 4096.0) == 0.0);
      }
    }

    SECTION("A line through four points, one segment diagonal")
    {
      settings.layout = CurtainLayout::Polyline;
      settings.points = {{0, 0, 7}, {2048, 0, 7}, {2048, 2048, 7}, {0, 4096, 7}};
      const auto result = plan(settings);
      REQUIRE(result.is_success());
      const auto& p = result.value();
      REQUIRE(p.curtains.size() == 3u);
      CHECK(p.posts.size() == 4u);
      for (size_t i = 0; i < 3; ++i)
      {
        const auto& curtain = p.curtains[i];
        checkCurtain(curtain, -544, 3104);
        const auto d = settings.points[i + 1] - settings.points[i];
        const auto& face = portalFace(curtain);
        // The visportal face runs along the segment, on its left.
        CHECK(std::abs(vm::dot(face.normal(), d)) < 1e-9);
        CHECK(vm::dot(face.normal(), vm::vec3d{-d.y(), d.x(), 0}) > 0.0);
      }
      for (const auto& post : p.posts)
      {
        checkPost(post, -544, 3104);
        CHECK(post.bounds().size() == vm::vec3d{128, 128, 3648});
      }
    }

    SECTION("A closed line: a ring of four curtains and four posts")
    {
      settings.layout = CurtainLayout::Polyline;
      settings.points = {{0, 0, 0}, {4096, 0, 0}, {4096, 4096, 0}, {0, 4096, 0}};
      settings.closed = true;
      const auto result = plan(settings);
      REQUIRE(result.is_success());
      CHECK(result.value().curtains.size() == 4u);
      CHECK(result.value().posts.size() == 4u);
      CHECK(coplanarCurtainsMeetInPosts(result.value()));
    }

    SECTION("Points are rounded to whole units")
    {
      settings.layout = CurtainLayout::Polyline;
      settings.points = {{0.4, 0.2, 0}, {3000.6, 999.5, 0}};
      settings.bottomZ = -544.4;
      settings.topZ = 3103.6;
      const auto result = plan(settings);
      REQUIRE(result.is_success());
      REQUIRE(result.value().curtains.size() == 1u);
      checkCurtain(result.value().curtains.front(), -544, 3104);
    }

    SECTION("Refusals")
    {
      SECTION("Spacing under two posts")
      {
        settings.spacing = 255;
        CHECK(plan(settings).is_error());
      }
      SECTION("Top not above the bottom")
      {
        settings.topZ = settings.bottomZ;
        CHECK(plan(settings).is_error());
      }
      SECTION("No region")
      {
        settings.region = std::nullopt;
        CHECK(plan(settings).is_error());
      }
      SECTION("An empty region")
      {
        settings.region = vm::bbox3d{{4096, -8192, 0}, {4096, 8192, 64}};
        CHECK(plan(settings).is_error());
      }
      SECTION("No grid line inside the region")
      {
        settings.region = vm::bbox3d{{0, 0, 0}, {1000, 1000, 64}};
        CHECK(plan(settings).is_error());
      }
      SECTION("Too many brushes")
      {
        settings.region = vm::bbox3d{{-131072, -131072, 0}, {131072, 131072, 64}};
        settings.spacing = 256;
        CHECK(plan(settings).is_error());
      }
      SECTION("Points closer than two posts")
      {
        settings.layout = CurtainLayout::Polyline;
        settings.points = {{0, 0, 0}, {255, 100, 0}};
        CHECK(plan(settings).is_error());
      }
      SECTION("One point")
      {
        settings.layout = CurtainLayout::Polyline;
        settings.points = {{0, 0, 0}, {0, 0, 0}};
        CHECK(plan(settings).is_error());
      }
      SECTION("A line past the game's PVS portal limit")
      {
        settings.layout = CurtainLayout::Polyline;
        settings.points.clear();
        for (int i = 0; i <= 20481; ++i)
        {
          settings.points.emplace_back(double(i) * 256.0, 0.0, 0.0);
        }
        const auto result = plan(settings);
        CHECK(result.is_error());
        CHECK(errorText(result).find("PVS") != std::string::npos);
      }
      SECTION("A closed line of two points")
      {
        settings.layout = CurtainLayout::Polyline;
        settings.points = {{0, 0, 0}, {4096, 0, 0}};
        settings.closed = true;
        CHECK(plan(settings).is_error());
      }
      SECTION("No post material")
      {
        CHECK(planVisportalCurtains(
                settings,
                MapFormat::Doom3_Valve,
                CurtainWorldBounds,
                UvAttributes{},
                SurfaceAttributes{},
                "")
                .is_error());
      }
    }
  }

  SECTION("On a map")
  {
    auto fixture = MapFixture{};
    auto config = Doom3BFGFixtureConfig;
    config.worldBounds = CurtainWorldBounds;
    auto& map = fixture.create(config);
    const auto builder = BrushBuilder{map.worldNode().mapFormat(), map.worldBounds()};

    // A sealed hull: floor, sky and four walls 64 thick around 16384 x 16384 units.
    auto hull = std::vector<Node*>{};
    for (const auto& box : {
           vm::bbox3d{{-8256, -8256, -576}, {8256, 8256, -512}},
           vm::bbox3d{{-8256, -8256, 3072}, {8256, 8256, 3136}},
           vm::bbox3d{{-8256, -8256, -512}, {-8192, 8256, 3072}},
           vm::bbox3d{{8192, -8256, -512}, {8256, 8256, 3072}},
           vm::bbox3d{{-8192, -8256, -512}, {8192, -8192, 3072}},
           vm::bbox3d{{-8192, 8192, -512}, {8192, 8256, 3072}},
         })
    {
      hull.push_back(new BrushNode{builder.createCuboid(box, "wall") | kdl::value()});
    }
    addNodes(map, {{&parentForNodes(map), hull}});

    SECTION("findCurtainBounds finds the floor, the sky and the space inside the walls")
    {
      const auto bounds = findCurtainBounds(map);
      CHECK(bounds.world == vm::bbox3d{{-8256, -8256, -576}, {8256, 8256, 3136}});
      CHECK(bounds.floorTop == -512.0);
      CHECK(bounds.skyBottom == 3072.0);
      CHECK(bounds.interior == vm::bbox3d{{-8192, -8192, -512}, {8192, 8192, 3072}});
      CHECK(defaultCurtainRegion(map, bounds) == bounds.interior);

      // Selecting the floor gives the space inside the walls, not the floor's bounds.
      selectNodes(map, {hull.front()});
      const auto floorRegion = defaultCurtainRegion(map, bounds);
      REQUIRE(floorRegion.has_value());
      CHECK(floorRegion->min.x() == -8192.0);
      CHECK(floorRegion->max.x() == 8192.0);
      CHECK(floorRegion->min.y() == -8192.0);
      CHECK(floorRegion->max.y() == 8192.0);

      // A brush inside the hull gives its own bounds (it chooses the lines; the curtains run
      // wall to wall).
      auto* rock = new BrushNode{
        builder.createCuboid(vm::bbox3d{{-1000, -2000, -512}, {3000, 1000, 0}}, "rock")
        | kdl::value()};
      addNodes(map, {{&parentForNodes(map), {rock}}});
      deselectAll(map);
      selectNodes(map, {rock});
      CHECK(defaultCurtainRegion(map, bounds) == rock->logicalBounds());
    }

    SECTION("A brush outside the hull does not move a wall")
    {
      auto* stray = new BrushNode{
        builder.createCuboid(vm::bbox3d{{20000, -256, -512}, {20512, 256, 0}}, "rock")
        | kdl::value()};
      addNodes(map, {{&parentForNodes(map), {stray}}});
      const auto bounds = findCurtainBounds(map);
      CHECK(bounds.world == vm::bbox3d{{-8256, -8256, -576}, {20512, 8256, 3136}});
      CHECK(bounds.interior == vm::bbox3d{{-8192, -8192, -512}, {8192, 8192, 3072}});
    }

    SECTION("A room beside the hull is outside it; the curtains reach the lowest top below")
    {
      auto extra = std::vector<Node*>{};
      for (const auto& box : {
             // a pit's bed under the middle
             vm::bbox3d{{-2048, -2048, -1600}, {2048, 2048, -1536}},
             // a sealed room far below
             vm::bbox3d{{4000, 4000, -3000}, {6048, 6048, -2936}},
             vm::bbox3d{{4000, 4000, -2936}, {4064, 6048, -2600}},
             // a room beside the hull, on a slab at the floor's own bottom
             vm::bbox3d{{9000, -1024, -576}, {11048, 1024, -512}},
             vm::bbox3d{{9000, -1024, -512}, {9064, 1024, 1000}},
           })
      {
        extra.push_back(new BrushNode{builder.createCuboid(box, "wall") | kdl::value()});
      }
      addNodes(map, {{&parentForNodes(map), extra}});
      const auto bounds = findCurtainBounds(map);
      // the hull is the sky's footprint: the room beside it is out; under the sky the lowest
      // flat top is the sealed room's floor, which the curtains reach (deeper is always
      // sealed; the mapper can raise the bottom in the dialog)
      CHECK(bounds.floorTop == -2936.0);
      CHECK(bounds.skyBottom == 3072.0);
      CHECK(bounds.interior == vm::bbox3d{{-8192, -8192, -2936}, {8192, 8192, 3072}});
    }

    SECTION("A floor on two levels: the hull is the sky's, the floor top the lowest")
    {
      // the east half's floor 512 lower, a step wall between the levels
      removeNodes(map, {hull[0]});
      auto pieces = std::vector<Node*>{};
      for (const auto& box : {
             vm::bbox3d{{-8256, -8256, -576}, {0, 8256, -512}},
             vm::bbox3d{{0, -8256, -1088}, {8256, 8256, -1024}},
             vm::bbox3d{{-64, -8192, -1024}, {0, 8192, -512}},
             vm::bbox3d{{8192, -8256, -1024}, {8256, 8256, -512}},
             vm::bbox3d{{0, -8256, -1024}, {8192, -8192, -512}},
             vm::bbox3d{{0, 8192, -1024}, {8192, 8256, -512}},
           })
      {
        pieces.push_back(new BrushNode{builder.createCuboid(box, "wall") | kdl::value()});
      }
      addNodes(map, {{&parentForNodes(map), pieces}});
      const auto bounds = findCurtainBounds(map);
      CHECK(bounds.floorTop == -1024.0);
      CHECK(bounds.skyBottom == 3072.0);
      REQUIRE(bounds.interior.has_value());
      CHECK(bounds.interior->min.x() == -8192.0);
      CHECK(bounds.interior->max.x() == 8192.0);
      CHECK(bounds.interior->min.y() == -8192.0);
      CHECK(bounds.interior->max.y() == 8192.0);
    }

    SECTION("A current layer left out of the export is refused")
    {
      auto* layer = new LayerNode{Layer{"hidden from the compiler"}};
      addNodes(map, {{&map.worldNode(), {layer}}});
      setOmitLayerFromExport(map, layer, true);
      setCurrentLayer(map, layer);
      auto settings = VisportalCurtainSettings{};
      settings.bottomZ = -544;
      settings.topZ = 3104;
      settings.postMaterial = PostMaterial;
      const auto report = createVisportalCurtains(map, settings);
      CHECK(!report.committed);
      CHECK(report.error.find("left out of the export") != std::string::npos);
      CHECK(layer->childCount() == 0u);
    }

    SECTION("predictVisportalCurtains gives the counts and the refusals of the plan")
    {
      auto settings = VisportalCurtainSettings{};
      settings.region = vm::bbox3d{{-8192, -8192, -512}, {8192, 8192, 3072}};
      settings.bottomZ = -544;
      settings.topZ = 3104;
      const auto counts = predictVisportalCurtains(settings);
      REQUIRE(counts.is_success());
      CHECK(counts.value().curtains == 24u);
      CHECK(counts.value().posts == 21u);
      CHECK(counts.value().areas == 16u);
      CHECK(counts.value().pvsPortals == 48u);
      settings.spacing = 100;
      CHECK(predictVisportalCurtains(settings).is_error());

      settings.layout = CurtainLayout::Polyline;
      settings.points = {{0, 0, 0}, {2048, 0, 0}, {2048, 2048, 0}};
      const auto line = predictVisportalCurtains(settings);
      REQUIRE(line.is_success());
      CHECK(line.value().curtains == 2u);
      CHECK(line.value().posts == 3u);
      settings.points = {{0, 0, 0}, {100, 0, 0}};
      CHECK(predictVisportalCurtains(settings).is_error());
    }

    SECTION("The helper is for Doom 3 (Valve) maps")
    {
      CHECK(canCreateVisportalCurtains(map));
      auto other = MapFixture{};
      CHECK(!canCreateVisportalCurtains(other.create()));
    }

    SECTION("A floor wider than the walls")
    {
      removeNodes(map, {hull[0]});
      auto* wide = new BrushNode{
        builder.createCuboid(vm::bbox3d{{-9216, -9216, -576}, {9216, 9216, -512}}, "wall")
        | kdl::value()};
      addNodes(map, {{&parentForNodes(map), {wide}}});
      const auto bounds = findCurtainBounds(map);
      CHECK(bounds.interior == vm::bbox3d{{-8192, -8192, -512}, {8192, 8192, 3072}});
    }

    SECTION("A floor cut in tiles beside walls that stand from the world's bottom")
    {
      removeNodes(map, {hull[0], hull[2], hull[3], hull[4], hull[5]});
      auto pieces = std::vector<Node*>{};
      for (const auto& box : {
             vm::bbox3d{{-8256, -8256, -576}, {0, 0, -512}},
             vm::bbox3d{{0, -8256, -576}, {8256, 0, -512}},
             vm::bbox3d{{-8256, 0, -576}, {0, 8256, -512}},
             vm::bbox3d{{0, 0, -576}, {8256, 8256, -512}},
             vm::bbox3d{{-8256, -8256, -576}, {-8192, 8256, 3072}},
             vm::bbox3d{{8192, -8256, -576}, {8256, 8256, 3072}},
             vm::bbox3d{{-8192, -8256, -576}, {8192, -8192, 3072}},
             vm::bbox3d{{-8192, 8192, -576}, {8192, 8256, 3072}},
           })
      {
        pieces.push_back(new BrushNode{builder.createCuboid(box, "wall") | kdl::value()});
      }
      addNodes(map, {{&parentForNodes(map), pieces}});
      const auto bounds = findCurtainBounds(map);
      CHECK(bounds.floorTop == -512.0);
      CHECK(bounds.skyBottom == 3072.0);
      CHECK(bounds.interior == vm::bbox3d{{-8192, -8192, -512}, {8192, 8192, 3072}});
    }

    SECTION("A wall stacked from pieces: the interior reaches its least inward face")
    {
      // The west wall in two pieces, the lower one 128 thick, the upper one 64; the floor's
      // tiles along the west edge and a sky strip stay out of the walls.
      removeNodes(map, {hull[2]});
      auto pieces = std::vector<Node*>{};
      for (const auto& box : {
             vm::bbox3d{{-8256, -8256, -512}, {-8128, 8256, 1024}},
             vm::bbox3d{{-8256, -8256, 1024}, {-8192, 8256, 3072}},
             vm::bbox3d{{-8256, -8256, -576}, {-7744, -7744, -512}},
             vm::bbox3d{{-8256, -8256, 3072}, {-7744, 8256, 3136}},
           })
      {
        pieces.push_back(new BrushNode{builder.createCuboid(box, "wall") | kdl::value()});
      }
      addNodes(map, {{&parentForNodes(map), pieces}});
      const auto bounds = findCurtainBounds(map);
      REQUIRE(bounds.interior.has_value());
      CHECK(bounds.interior->min.x() == -8192.0);
      CHECK(bounds.interior->max.x() == 8192.0);
      CHECK(bounds.interior->min.y() == -8192.0);
      CHECK(bounds.interior->max.y() == 8192.0);
    }

    SECTION("A selection beside the interior is refused, and the selection is kept")
    {
      // the east wall: its bounds cut to the interior leave nothing
      auto* outside = static_cast<BrushNode*>(hull[3]);
      selectNodes(map, {outside});
      auto settings = VisportalCurtainSettings{};
      settings.bottomZ = -544;
      settings.topZ = 3104;
      settings.postMaterial = PostMaterial;
      const auto report = createVisportalCurtains(map, settings);
      CHECK(!report.committed);
      CHECK(!report.error.empty());
      CHECK(map.selection().brushes == std::vector<BrushNode*>{outside});
    }

    SECTION("createVisportalCurtains adds the grid inside the hull as one undo step")
    {
      auto settings = VisportalCurtainSettings{};
      settings.spacing = 4096;
      settings.bottomZ = -544;
      settings.topZ = 3104;
      settings.postMaterial = PostMaterial;

      const auto report = createVisportalCurtains(map, settings);
      CHECK(report.committed);
      CHECK(report.error.empty());
      CHECK(report.curtainCount == 24u);
      CHECK(report.postCount == 21u);
      // one group of their own, selected
      REQUIRE(map.selection().groups.size() == 1u);
      auto* curtains = map.selection().groups.front();
      CHECK(curtains->name() == "Visportal curtains 4096");
      CHECK(curtains->childCount() == 45u);
      CHECK(curtains->parent() == map.worldNode().defaultLayer());
      for (const auto* node : hull)
      {
        CHECK(!node->selected());
      }

      map.undoCommand();
      CHECK(curtains->parent() == nullptr);
      CHECK(map.selection().groups.empty());
      CHECK(map.worldNode().defaultLayer()->childCount() == hull.size());
    }

    SECTION("A selected brush chooses the lines, the curtains run wall to wall")
    {
      auto* rock = new BrushNode{
        builder.createCuboid(vm::bbox3d{{-1000, -2000, -512}, {3000, 1000, 0}}, "rock")
        | kdl::value()};
      addNodes(map, {{&parentForNodes(map), {rock}}});
      selectNodes(map, {rock});
      auto settings = VisportalCurtainSettings{};
      settings.bottomZ = -544;
      settings.topZ = 3104;
      settings.postMaterial = PostMaterial;
      const auto report = createVisportalCurtains(map, settings);
      REQUIRE(report.committed);
      CHECK(report.curtainCount == 4u);
      CHECK(report.postCount == 5u);
      REQUIRE(map.selection().groups.size() == 1u);
      for (const auto* node : map.selection().groups.front()->children())
      {
        const auto& b = node->logicalBounds();
        CHECK(b.min.x() >= -8192.0);
        CHECK(b.max.x() <= 8192.0);
      }
    }

    SECTION("A point entity inside a post is reported")
    {
      auto* light = new EntityNode{Entity{
        {{"classname", "light"}, {"name", "lamp"}, {"origin", "4096 4096 64"}}}};
      addNodes(map, {{&parentForNodes(map), {light}}});
      deselectAll(map);
      auto settings = VisportalCurtainSettings{};
      settings.bottomZ = -544;
      settings.topZ = 3104;
      settings.postMaterial = PostMaterial;
      const auto report = createVisportalCurtains(map, settings);
      CHECK(report.committed);
      CHECK(report.warning.find("lamp") != std::string::npos);
    }

    SECTION("Posts of a material that cannot seal are refused")
    {
      // the empty material, the curtains' own, a blended one, a name no material has
      for (const auto& material :
           {BrushFace::NoMaterialName,
            CurtainPortalMaterial,
            CurtainOtherMaterial,
            std::string{"tb_test/glass"},
            std::string{"tb_test/missing"}})
      {
        auto settings = VisportalCurtainSettings{};
        settings.bottomZ = -544;
        settings.topZ = 3104;
        settings.postMaterial = material;
        const auto report = createVisportalCurtains(map, settings);
        CHECK(!report.committed);
        CHECK(!report.error.empty());
        CHECK(map.worldNode().defaultLayer()->childCount() == hull.size());
      }
    }

    SECTION("The curtains go into an open group, and a linked one is refused")
    {
      auto* rock = new BrushNode{
        builder.createCuboid(vm::bbox3d{{-1000, -1000, -512}, {1000, 1000, 0}}, "rock")
        | kdl::value()};
      addNodes(map, {{&parentForNodes(map), {rock}}});
      selectNodes(map, {rock});
      auto* group = groupSelectedNodes(map, "group");
      REQUIRE(group != nullptr);
      openGroup(map, *group);
      deselectAll(map);

      auto settings = VisportalCurtainSettings{};
      settings.region = vm::bbox3d{{-8192, -8192, -512}, {8192, 8192, 3072}};
      settings.bottomZ = -544;
      settings.topZ = 3104;
      settings.postMaterial = PostMaterial;
      const auto report = createVisportalCurtains(map, settings);
      REQUIRE(report.committed);
      REQUIRE(map.selection().groups.size() == 1u);
      CHECK(map.selection().groups.front()->parent() == group);
      CHECK(map.selection().groups.front()->childCount() == 45u);
      CHECK(group->childCount() == 1u + 1u);
      map.undoCommand();
      CHECK(group->childCount() == 1u);

      // a linked copy of the group: inside the group the command is refused
      closeGroup(map);
      deselectAll(map);
      selectNodes(map, {group});
      REQUIRE(createLinkedDuplicate(map) != nullptr);
      deselectAll(map);
      openGroup(map, *group);
      const auto linked = createVisportalCurtains(map, settings);
      CHECK(!linked.committed);
      CHECK(!linked.error.empty());
      CHECK(group->childCount() == 1u);
    }

    SECTION("createVisportalCurtains reports a refusal and changes nothing")
    {
      const auto undoName = [&]() {
        const auto* name = map.undoCommandName();
        return name ? *name : std::string{};
      };
      const auto before = undoName();
      auto settings = VisportalCurtainSettings{};
      settings.spacing = 100;
      settings.bottomZ = -544;
      settings.topZ = 3104;
      const auto report = createVisportalCurtains(map, settings);
      CHECK(!report.committed);
      CHECK(!report.error.empty());
      CHECK(undoName() == before);
      CHECK(map.worldNode().defaultLayer()->childCount() == hull.size());
    }

    SECTION("curtainPolylineFromSelection")
    {
      const auto entity = [&](
                            const std::string& name,
                            const std::string& target,
                            const std::string& origin) {
        auto properties = std::vector<EntityProperty>{
          {"classname", "info_null"}, {"name", name}, {"origin", origin}};
        if (!target.empty())
        {
          properties.emplace_back("target", target);
        }
        auto* node = new EntityNode{Entity{std::move(properties)}};
        addNodes(map, {{&parentForNodes(map), {node}}});
        return node;
      };

      SECTION("A chain in target order, whatever the selection order")
      {
        auto* a = entity("a", "b", "0 0 0");
        auto* b = entity("b", "c", "2048 0 0");
        auto* c = entity("c", "", "2048 2048 0");
        selectNodes(map, {c, a, b});
        const auto line = curtainPolylineFromSelection(map);
        REQUIRE(line.is_success());
        CHECK(!line.value().closed);
        CHECK(line.value().linked);
        CHECK(
          line.value().points
          == std::vector<vm::vec3d>{{0, 0, 0}, {2048, 0, 0}, {2048, 2048, 0}});
      }

      SECTION("A ring")
      {
        auto* a = entity("a", "b", "0 0 0");
        auto* b = entity("b", "c", "2048 0 0");
        auto* c = entity("c", "a", "2048 2048 0");
        selectNodes(map, {a, b, c});
        const auto line = curtainPolylineFromSelection(map);
        REQUIRE(line.is_success());
        CHECK(line.value().closed);
        // the ring starts at the first selected entity and follows the links
        CHECK(
          line.value().points
          == std::vector<vm::vec3d>{{0, 0, 0}, {2048, 0, 0}, {2048, 2048, 0}});
      }

      SECTION("A line made from its selected points gives no warning about them")
      {
        auto* a = entity("a", "b", "-4096 -4096 0");
        auto* b = entity("b", "c", "4096 -4096 0");
        auto* c = entity("c", "", "4096 4096 0");
        selectNodes(map, {a, b, c});
        const auto line = curtainPolylineFromSelection(map);
        REQUIRE(line.is_success());
        auto settings = VisportalCurtainSettings{};
        settings.layout = CurtainLayout::Polyline;
        settings.points = line.value().points;
        settings.bottomZ = -544;
        settings.topZ = 3104;
        settings.postMaterial = PostMaterial;
        const auto report = createVisportalCurtains(map, settings);
        CHECK(report.committed);
        CHECK(report.curtainCount == 2u);
        CHECK(report.postCount == 3u);
        CHECK(report.warning.empty());
      }

      SECTION("Two unlinked points make one segment")
      {
        auto* a = entity("a", "", "0 0 0");
        auto* b = entity("b", "", "4096 0 0");
        selectNodes(map, {a, b});
        const auto line = curtainPolylineFromSelection(map);
        REQUIRE(line.is_success());
        CHECK(!line.value().closed);
        CHECK(!line.value().linked);
        CHECK(line.value().points == std::vector<vm::vec3d>{{0, 0, 0}, {4096, 0, 0}});
      }

      SECTION("Empty names are not names")
      {
        auto* a = entity("", "", "0 0 0");
        auto* b = entity("", "", "4096 0 0");
        selectNodes(map, {a, b});
        CHECK(curtainPolylineFromSelection(map).is_success());
      }

      SECTION("Refusals")
      {
        SECTION("Two separate chains")
        {
          auto* a = entity("a", "b", "0 0 0");
          auto* b = entity("b", "", "2048 0 0");
          auto* c = entity("c", "d", "0 4096 0");
          auto* d = entity("d", "", "2048 4096 0");
          selectNodes(map, {a, b, c, d});
          CHECK(curtainPolylineFromSelection(map).is_error());
        }
        SECTION("One entity targeted twice")
        {
          auto* a = entity("a", "c", "0 0 0");
          auto* b = entity("b", "c", "2048 0 0");
          auto* c = entity("c", "", "2048 2048 0");
          selectNodes(map, {a, b, c});
          CHECK(curtainPolylineFromSelection(map).is_error());
        }
        SECTION("Three unlinked points")
        {
          auto* a = entity("a", "", "0 0 0");
          auto* b = entity("b", "", "2048 0 0");
          auto* c = entity("c", "", "2048 2048 0");
          selectNodes(map, {a, b, c});
          CHECK(curtainPolylineFromSelection(map).is_error());
        }
        SECTION("One point entity")
        {
          selectNodes(map, {entity("a", "", "0 0 0")});
          CHECK(curtainPolylineFromSelection(map).is_error());
        }
        SECTION("Two entities with one name")
        {
          auto* a = entity("a", "", "0 0 0");
          auto* b = entity("a", "", "2048 0 0");
          selectNodes(map, {a, b});
          CHECK(curtainPolylineFromSelection(map).is_error());
        }
        SECTION("A link to itself")
        {
          auto* a = entity("a", "a", "0 0 0");
          auto* b = entity("b", "", "2048 0 0");
          selectNodes(map, {a, b});
          CHECK(curtainPolylineFromSelection(map).is_error());
        }
        SECTION("A link through an entity left out of the selection")
        {
          auto* a = entity("a", "x", "0 0 0");
          entity("x", "b", "1024 1024 0");
          auto* b = entity("b", "", "2048 0 0");
          selectNodes(map, {a, b});
          CHECK(curtainPolylineFromSelection(map).is_error());
        }
      }
    }
  }
}

} // namespace tb::mdl
