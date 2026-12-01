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

#include "mdl/Map_VisportalCurtains.h"

#include "base/Logger.h"
#include "gl/Material.h"
#include "gl/MaterialManager.h"
#include "mdl/BrushFace.h"
#include "mdl/BrushNode.h"
#include "mdl/Entity.h"
#include "mdl/EntityNode.h"
#include "mdl/EntityProperties.h"
#include "mdl/GameConfig.h"
#include "mdl/GameInfo.h"
#include "mdl/Group.h"
#include "mdl/GroupNode.h"
#include "mdl/Layer.h"
#include "mdl/LayerNode.h"
#include "mdl/LinkedGroupUtils.h"
#include "mdl/Map.h"
#include "mdl/Map_Nodes.h"
#include "mdl/Map_Selection.h"
#include "mdl/MapFormat.h"
#include "mdl/ModelUtils.h"
#include "mdl/PatchNode.h"
#include "mdl/Selection.h"
#include "mdl/Transaction.h"
#include "mdl/TerrainNode.h"
#include "mdl/WorldNode.h"

#include "kd/overload.h"
#include "kd/result_fold.h"

#include "vm/vec.h"

#include <fmt/format.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <limits>
#include <map>
#include <numeric>
#include <memory>
#include <optional>
#include <set>
#include <unordered_map>
#include <unordered_set>
#include <string>
#include <utility>
#include <variant>

namespace tb::mdl
{
namespace
{

struct FaceContext
{
  MapFormat mapFormat;
  const vm::bbox3d& worldBounds;
  const UvAttributes& uvAttributes;
  const SurfaceAttributes& surfaceAttributes;
};

// A face through three points whose normal points along `outward`: a face's normal is
// cross(p2 - p0, p1 - p0) (vm::plane_normal), so the last two points swap when it does not.
Result<BrushFace> outwardFace(
  const vm::vec3d& p0,
  const vm::vec3d& p1,
  const vm::vec3d& p2,
  const vm::vec3d& outward,
  const std::string& material,
  const FaceContext& context)
{
  const auto normal = vm::cross(p2 - p0, p1 - p0);
  const auto& q1 = vm::dot(normal, outward) >= 0.0 ? p1 : p2;
  const auto& q2 = vm::dot(normal, outward) >= 0.0 ? p2 : p1;
  return BrushFace::create(
    p0,
    q1,
    q2,
    material,
    context.uvAttributes,
    context.surfaceAttributes,
    context.mapFormat);
}

// A vertical prism over the convex quad q from z0 to z1. Side i runs from q[i] to q[i + 1]
// and takes sideMaterials[i]; the top and the bottom take capMaterial. Every plane passes
// through three of the given vertices.
Result<Brush> makePrism(
  const std::array<vm::vec3d, 4>& q,
  const double z0,
  const double z1,
  const std::array<std::string, 4>& sideMaterials,
  const std::string& capMaterial,
  const FaceContext& context)
{
  const auto at = [](const vm::vec3d& p, const double z) {
    return vm::vec3d{p.x(), p.y(), z};
  };
  const auto centre = (q[0] + q[1] + q[2] + q[3]) / 4.0;

  auto faces = std::vector<Result<BrushFace>>{};
  faces.reserve(6);
  faces.push_back(outwardFace(
    at(q[0], z0), at(q[1], z0), at(q[2], z0), {0, 0, -1}, capMaterial, context));
  faces.push_back(outwardFace(
    at(q[0], z1), at(q[1], z1), at(q[2], z1), {0, 0, 1}, capMaterial, context));
  for (size_t i = 0; i < 4; ++i)
  {
    const auto& a = q[i];
    const auto& b = q[(i + 1) % 4];
    const auto mid = (a + b) / 2.0;
    const auto outward = vm::vec3d{mid.x() - centre.x(), mid.y() - centre.y(), 0.0};
    faces.push_back(
      outwardFace(at(a, z0), at(b, z0), at(a, z1), outward, sideMaterials[i], context));
  }
  return std::move(faces) | kdl::fold | kdl::and_then([&](auto f) {
           return Brush::create(context.worldBounds, std::move(f));
         });
}

std::array<vm::vec3d, 4> rectangle(
  const double x0, const double y0, const double x1, const double y1)
{
  return {vm::vec3d{x0, y0, 0}, vm::vec3d{x1, y0, 0}, vm::vec3d{x1, y1, 0}, vm::vec3d{x0, y1, 0}};
}

// A curtain whose quad's side portalSide is the visportal face.
Result<Brush> makeCurtain(
  const std::array<vm::vec3d, 4>& q,
  const double z0,
  const double z1,
  const size_t portalSide,
  const FaceContext& context)
{
  auto materials = std::array<std::string, 4>{
    CurtainOtherMaterial, CurtainOtherMaterial, CurtainOtherMaterial, CurtainOtherMaterial};
  materials[portalSide] = CurtainPortalMaterial;
  return makePrism(q, z0, z1, materials, CurtainOtherMaterial, context);
}

std::string describe(const vm::vec3d& p)
{
  return fmt::format("( {} {} )", p.x(), p.y());
}

template <typename T>
std::string errorMessage(const Result<T>& result)
{
  return std::visit([](const auto& e) { return e.msg; }, result.error());
}

// Appends the brush to the list, or gives its error with `what` in front.
std::optional<Error> append(
  std::vector<Brush>& list, Result<Brush> brush, const std::string& what)
{
  if (brush.is_error())
  {
    return Error{fmt::format("{}: {}", what, errorMessage(brush))};
  }
  list.push_back(std::move(brush).value());
  return std::nullopt;
}

// Grid lines origin + k * spacing strictly between lo and hi.
std::vector<double> gridLines(
  const double lo, const double hi, const double origin, const double spacing)
{
  auto lines = std::vector<double>{};
  auto line = origin + std::ceil((lo - origin) / spacing) * spacing;
  if (line <= lo)
  {
    line += spacing;
  }
  for (; line < hi; line += spacing)
  {
    lines.push_back(line);
  }
  return lines;
}

struct GridLayout
{
  std::vector<double> xs;
  std::vector<double> ys;
  double x0 = 0.0;
  double y0 = 0.0;
  double x1 = 0.0;
  double y1 = 0.0;
  size_t curtains = 0;
  size_t posts = 0;
};

// The grid's lines and span, or what is wrong with the settings: the one place the grid is
// checked, for planning and for the dialog's counts alike.
Result<GridLayout> gridLayout(const VisportalCurtainSettings& settings)
{
  if (!settings.region)
  {
    return Error{"The grid needs a region: select brushes, or add world brushes"};
  }
  const auto spacing = std::round(settings.spacing);
  if (!(spacing >= CurtainMinSpacing))
  {
    return Error{fmt::format(
      "The grid spacing must be at least {} units (two posts)", CurtainMinSpacing)};
  }
  // The region chooses the lines; the curtains run across the span (wall to wall, the open
  // space inside the hull), so that each one seals.
  const auto rx0 = std::floor(settings.region->min.x());
  const auto ry0 = std::floor(settings.region->min.y());
  const auto rx1 = std::ceil(settings.region->max.x());
  const auto ry1 = std::ceil(settings.region->max.y());
  if (!(rx1 - rx0 >= 1.0 && ry1 - ry0 >= 1.0))
  {
    return Error{fmt::format(
      "The grid's region x {} to {}, y {} to {} is empty: select brushes inside the hull",
      rx0,
      rx1,
      ry0,
      ry1)};
  }
  const auto& span = settings.span ? *settings.span : *settings.region;
  auto layout = GridLayout{};
  layout.x0 = std::floor(span.min.x());
  layout.y0 = std::floor(span.min.y());
  layout.x1 = std::ceil(span.max.x());
  layout.y1 = std::ceil(span.max.y());
  const auto x0 = layout.x0;
  const auto y0 = layout.y0;
  const auto x1 = layout.x1;
  const auto y1 = layout.y1;
  if (!(x1 - x0 >= 1.0 && y1 - y0 >= 1.0))
  {
    return Error{fmt::format(
      "The grid's span x {} to {}, y {} to {} is empty", x0, x1, y0, y1)};
  }
  const auto originX = std::round(settings.originX);
  const auto originY = std::round(settings.originY);

  // A line nearer than CurtainMinSpacing to the span's edge (or outside it) is left out: the
  // curtains between it and the edge would lie inside their posts, and its visportal face
  // could lie in the wall; dmap would make no portal for either.
  layout.xs = gridLines(rx0, rx1, originX, spacing);
  layout.ys = gridLines(ry0, ry1, originY, spacing);
  std::erase_if(layout.xs, [&](const double line) {
    return line - x0 < CurtainMinSpacing || x1 - line < CurtainMinSpacing;
  });
  std::erase_if(layout.ys, [&](const double line) {
    return line - y0 < CurtainMinSpacing || y1 - line < CurtainMinSpacing;
  });
  if (layout.xs.empty() && layout.ys.empty())
  {
    return Error{fmt::format(
      "No grid line lies inside the region x {} to {}, y {} to {} at spacing {}, at least {} "
      "from the walls",
      rx0,
      rx1,
      ry0,
      ry1,
      spacing,
      CurtainMinSpacing)};
  }
  const auto nx = layout.xs.size();
  const auto ny = layout.ys.size();
  layout.curtains = nx * (ny + 1) + ny * (nx + 1);
  if (2 * layout.curtains > CurtainMaxPvsPortals)
  {
    return Error{fmt::format(
      "The grid would make {} curtains, {} portals for the game's PVS (at most {}; past it every "
      "area sees every other): use a larger spacing or a smaller region",
      layout.curtains,
      2 * layout.curtains,
      CurtainMaxPvsPortals)};
  }
  // posts at every crossing and curtain end; none is thinner than 64 units, since every line
  // lies at least CurtainMinSpacing inside the span
  layout.posts = nx * (ny + 2) + 2 * ny;
  if (layout.curtains + layout.posts > CurtainMaxBrushes)
  {
    return Error{fmt::format(
      "The grid would make {} brushes (at most {}): use a larger spacing or a smaller region",
      layout.curtains + layout.posts,
      CurtainMaxBrushes)};
  }
  return layout;
}

Result<VisportalCurtainPlan> planGrid(
  const VisportalCurtainSettings& settings,
  const double z0,
  const double z1,
  const std::string& postMaterial,
  const FaceContext& context)
{
  auto checked = gridLayout(settings);
  if (checked.is_error())
  {
    return Error{errorMessage(checked)};
  }
  const auto layout = std::move(checked).value();
  const auto& xs = layout.xs;
  const auto& ys = layout.ys;
  const auto x0 = layout.x0;
  const auto y0 = layout.y0;
  const auto x1 = layout.x1;
  const auto y1 = layout.y1;

  // The stations along a line: the span's edges and every crossing line.
  auto xStations = std::vector<double>{x0};
  xStations.insert(xStations.end(), xs.begin(), xs.end());
  xStations.push_back(x1);
  auto yStations = std::vector<double>{y0};
  yStations.insert(yStations.end(), ys.begin(), ys.end());
  yStations.push_back(y1);

  const auto half = CurtainThickness / 2.0;
  auto plan = VisportalCurtainPlan{};

  // A curtain on x = c has its visportal face on +x (quad side 1); one on y = c on +y (2).
  for (const auto c : xs)
  {
    for (size_t s = 0; s + 1 < yStations.size(); ++s)
    {
      const auto q = rectangle(c - half, yStations[s], c + half, yStations[s + 1]);
      if (auto e = append(
            plan.curtains,
            makeCurtain(q, z0, z1, 1, context),
            fmt::format("Curtain at x {}", c)))
      {
        return *e;
      }
    }
  }
  for (const auto c : ys)
  {
    for (size_t s = 0; s + 1 < xStations.size(); ++s)
    {
      const auto q = rectangle(xStations[s], c - half, xStations[s + 1], c + half);
      if (auto e = append(
            plan.curtains,
            makeCurtain(q, z0, z1, 2, context),
            fmt::format("Curtain at y {}", c)))
      {
        return *e;
      }
    }
  }

  // Posts at every crossing and curtain end, cut to the span.
  const auto postHalf = CurtainPostSize / 2.0;
  auto postCentres = std::set<std::pair<double, double>>{};
  for (const auto x : xs)
  {
    for (const auto y : yStations)
    {
      postCentres.emplace(x, y);
    }
  }
  for (const auto y : ys)
  {
    postCentres.emplace(x0, y);
    postCentres.emplace(x1, y);
  }
  const auto postMaterials =
    std::array<std::string, 4>{postMaterial, postMaterial, postMaterial, postMaterial};
  for (const auto& [x, y] : postCentres)
  {
    const auto px0 = std::max(x - postHalf, x0);
    const auto px1 = std::min(x + postHalf, x1);
    const auto py0 = std::max(y - postHalf, y0);
    const auto py1 = std::min(y + postHalf, y1);
    if (px1 - px0 < 1.0 || py1 - py0 < 1.0)
    {
      continue;
    }
    if (auto e = append(
          plan.posts,
          makePrism(
            rectangle(px0, py0, px1, py1), z0, z1, postMaterials, postMaterial, context),
          fmt::format("Post at ( {} {} )", x, y)))
    {
      return *e;
    }
  }
  return plan;
}

struct LineLayout
{
  std::vector<vm::vec3d> points;
  bool closed = false;
  size_t segments = 0;
  size_t posts = 0;
};

// The line's points (whole units, repeats dropped) and counts, or what is wrong with the
// settings: the one place the line is checked, for planning and for the dialog's counts.
Result<LineLayout> lineLayout(const VisportalCurtainSettings& settings)
{
  auto layout = LineLayout{};
  auto& points = layout.points;
  for (const auto& p : settings.points)
  {
    const auto r = vm::vec3d{std::round(p.x()), std::round(p.y()), 0.0};
    if (points.empty() || points.back() != r)
    {
      points.push_back(r);
    }
  }
  layout.closed = settings.closed;
  if (layout.closed && points.size() > 1 && points.back() == points.front())
  {
    points.pop_back();
  }
  if (points.size() < 2 || (layout.closed && points.size() < 3))
  {
    return Error{layout.closed ? "A closed curtain line needs at least three points"
                               : "A curtain line needs at least two points"};
  }
  if (2 * points.size() > CurtainMaxBrushes)
  {
    return Error{fmt::format(
      "A curtain line has at most {} points", CurtainMaxBrushes / 2)};
  }

  layout.segments = layout.closed ? points.size() : points.size() - 1;
  if (2 * layout.segments > CurtainMaxPvsPortals)
  {
    return Error{fmt::format(
      "The line would make {} curtains, {} portals for the game's PVS (at most {})",
      layout.segments,
      2 * layout.segments,
      CurtainMaxPvsPortals)};
  }
  for (size_t i = 0; i < layout.segments; ++i)
  {
    const auto& a = points[i];
    const auto& b = points[(i + 1) % points.size()];
    const auto d = b - a;
    const auto length = std::max(std::abs(d.x()), std::abs(d.y()));
    if (length < CurtainMinSpacing)
    {
      return Error{fmt::format(
        "Points {} and {} are {} units apart along the curtain; they must be at least {} "
        "apart (two posts)",
        describe(a),
        describe(b),
        length,
        CurtainMinSpacing)};
    }
  }
  auto distinct = std::set<std::pair<double, double>>{};
  for (const auto& p : points)
  {
    distinct.emplace(p.x(), p.y());
  }
  layout.posts = distinct.size();
  return layout;
}

Result<VisportalCurtainPlan> planPolyline(
  const VisportalCurtainSettings& settings,
  const double z0,
  const double z1,
  const std::string& postMaterial,
  const FaceContext& context)
{
  auto checked = lineLayout(settings);
  if (checked.is_error())
  {
    return Error{errorMessage(checked)};
  }
  const auto layout = std::move(checked).value();
  const auto& points = layout.points;

  const auto half = CurtainThickness / 2.0;
  auto plan = VisportalCurtainPlan{};
  for (size_t i = 0; i < layout.segments; ++i)
  {
    const auto& a = points[i];
    const auto& b = points[(i + 1) % points.size()];
    const auto d = b - a;
    // The curtain is sheared along its main axis: its end faces are the axial planes through
    // a and b, inside their posts, and every vertex stays on whole units.
    const auto alongX = std::abs(d.x()) >= std::abs(d.y());
    const auto o = alongX ? vm::vec3d{0, half, 0} : vm::vec3d{half, 0, 0};
    const auto q = std::array<vm::vec3d, 4>{a - o, b - o, b + o, a + o};
    // The visportal face is the long side on the left of a -> b.
    const auto left = vm::vec3d{-d.y(), d.x(), 0.0};
    const auto portalSide = vm::dot(o, left) > 0.0 ? size_t(2) : size_t(0);
    if (auto e = append(
          plan.curtains,
          makeCurtain(q, z0, z1, portalSide, context),
          fmt::format("Curtain from {} to {}", describe(a), describe(b))))
    {
      return *e;
    }
  }

  const auto postHalf = CurtainPostSize / 2.0;
  const auto postMaterials =
    std::array<std::string, 4>{postMaterial, postMaterial, postMaterial, postMaterial};
  auto done = std::set<std::pair<double, double>>{};
  for (const auto& p : points)
  {
    if (!done.emplace(p.x(), p.y()).second)
    {
      continue;
    }
    if (auto e = append(
          plan.posts,
          makePrism(
            rectangle(
              p.x() - postHalf, p.y() - postHalf, p.x() + postHalf, p.y() + postHalf),
            z0,
            z1,
            postMaterials,
            postMaterial,
            context),
          fmt::format("Post at {}", describe(p))))
    {
      return *e;
    }
  }
  return plan;
}

std::string entityLabel(const EntityNode& node)
{
  const auto* name = node.entity().property("name");
  return name ? fmt::format("{} '{}'", node.entity().classname(), *name)
              : node.entity().classname();
}

// The point entities whose origin lies inside a post: a light buried in solid, or a start the
// compiler cannot flood from (the selected ones, such as a line's own points, left out).
// Empty when there is none.
std::string entitiesInPosts(const Map& map, const std::vector<Brush>& posts)
{
  auto selected = std::unordered_set<const Node*>{};
  for (const auto* node : map.selection().entities)
  {
    selected.insert(node);
  }
  // the posts by the 128-unit cells they touch
  const auto cell = [](const double v) { return int64_t(std::floor(v / CurtainPostSize)); };
  const auto key = [](const int64_t x, const int64_t y) {
    return (uint64_t(x) << 32) ^ uint64_t(uint32_t(y));
  };
  auto cells = std::unordered_map<uint64_t, std::vector<size_t>>{};
  for (size_t i = 0; i < posts.size(); ++i)
  {
    const auto& b = posts[i].bounds();
    for (auto x = cell(b.min.x()); x <= cell(b.max.x()); ++x)
    {
      for (auto y = cell(b.min.y()); y <= cell(b.max.y()); ++y)
      {
        cells[key(x, y)].push_back(i);
      }
    }
  }

  auto count = size_t(0);
  auto names = std::vector<std::string>{};
  const auto check = [&](const EntityNode& node) {
    if (!node.entity().pointEntity() || asTerrainNode(&node) || selected.contains(&node))
    {
      return;
    }
    const auto& o = node.entity().origin();
    const auto found = cells.find(key(cell(o.x()), cell(o.y())));
    if (found == cells.end())
    {
      return;
    }
    for (const auto i : found->second)
    {
      const auto& b = posts[i].bounds();
      if (
        o.x() > b.min.x() && o.x() < b.max.x() && o.y() > b.min.y() && o.y() < b.max.y()
        && o.z() > b.min.z() && o.z() < b.max.z())
      {
        if (++count <= 3)
        {
          names.push_back(fmt::format("{} at {}", entityLabel(node), describe(o)));
        }
        return;
      }
    }
  };
  map.worldNode().accept(kdl::overload(
    [](auto&& thisLambda, const WorldNode& node) { node.visitChildren(thisLambda); },
    [](auto&& thisLambda, const LayerNode& node) {
      if (!node.layer().omitFromExport())
      {
        node.visitChildren(thisLambda);
      }
    },
    [](auto&& thisLambda, const GroupNode& node) { node.visitChildren(thisLambda); },
    [&](const EntityNode& node) { check(node); },
    [](const BrushNode&) {},
    [](const PatchNode&) {}));
  if (count == 0)
  {
    return {};
  }
  auto text = fmt::format(
    "{} point {} inside posts: ", count, count == 1 ? "entity stands" : "entities stand");
  for (size_t i = 0; i < names.size(); ++i)
  {
    text += (i > 0 ? "; " : "") + names[i];
  }
  return text + (count > names.size() ? "; ..." : "") + ": move them out of the posts";
}



// The pieces of the given boxes: boxes that touch in x and y (within a unit) with their keys
// within a unit, found through 1024-unit cells and a union-find. Returns the members of the
// lowest-keyed piece (highest when highest is set; ties by the larger area, then the first
// member) whose x-y bounds cover at least half the area of the largest piece's; empty when
// there is no box.
std::vector<size_t> widestPiece(
  const std::vector<vm::bbox3d>& boxes,
  const std::vector<size_t>& members,
  const std::function<double(const vm::bbox3d&)>& key,
  const bool highest)
{
  auto parent = std::vector<size_t>(members.size());
  std::iota(parent.begin(), parent.end(), size_t(0));
  const auto find = [&](size_t i) {
    while (parent[i] != i)
    {
      parent[i] = parent[parent[i]];
      i = parent[i];
    }
    return i;
  };
  const auto touch = [&](const vm::bbox3d& a, const vm::bbox3d& b) {
    return a.min.x() <= b.max.x() + 1.0 && b.min.x() <= a.max.x() + 1.0
           && a.min.y() <= b.max.y() + 1.0 && b.min.y() <= a.max.y() + 1.0
           && std::abs(key(a) - key(b)) <= 1.0;
  };
  constexpr auto cellSize = 1024.0;
  const auto cell = [](const double v) { return int64_t(std::floor(v / cellSize)); };
  auto cells = std::unordered_map<uint64_t, std::vector<size_t>>{};
  for (size_t k = 0; k < members.size(); ++k)
  {
    const auto& b = boxes[members[k]];
    for (auto x = cell(b.min.x() - 1.0); x <= cell(b.max.x() + 1.0); ++x)
    {
      for (auto y = cell(b.min.y() - 1.0); y <= cell(b.max.y() + 1.0); ++y)
      {
        auto& list = cells[(uint64_t(x) << 32) ^ uint64_t(uint32_t(y))];
        for (const auto other : list)
        {
          if (find(other) != find(k) && touch(b, boxes[members[other]]))
          {
            parent[find(other)] = find(k);
          }
        }
        list.push_back(k);
      }
    }
  }

  struct Piece
  {
    std::vector<size_t> members;
    double key = 0.0;
    vm::bbox3d bounds;
  };
  auto byRoot = std::unordered_map<size_t, size_t>{};
  auto pieces = std::vector<Piece>{};
  for (size_t k = 0; k < members.size(); ++k)
  {
    const auto& b = boxes[members[k]];
    const auto [it, fresh] = byRoot.try_emplace(find(k), pieces.size());
    if (fresh)
    {
      pieces.push_back(Piece{{}, key(b), b});
    }
    auto& piece = pieces[it->second];
    piece.bounds = vm::merge(piece.bounds, b);
    piece.key = highest ? std::max(piece.key, key(b)) : std::min(piece.key, key(b));
    piece.members.push_back(members[k]);
  }
  const auto area = [](const vm::bbox3d& b) {
    return (b.max.x() - b.min.x()) * (b.max.y() - b.min.y());
  };
  auto largest = 0.0;
  for (const auto& piece : pieces)
  {
    largest = std::max(largest, area(piece.bounds));
  }
  // a fixed order, whatever the hash tables did: by key, then by area, then by first member
  std::ranges::sort(pieces, [&](const Piece& l, const Piece& r) {
    if (l.key != r.key)
    {
      return highest ? l.key > r.key : l.key < r.key;
    }
    if (area(l.bounds) != area(r.bounds))
    {
      return area(l.bounds) > area(r.bounds);
    }
    return l.members.front() < r.members.front();
  });
  for (const auto& piece : pieces)
  {
    if (area(piece.bounds) >= largest / 2.0)
    {
      return piece.members;
    }
  }
  return {};
}

} // namespace

std::optional<std::string> curtainPostMaterialProblem(const Map& map, const std::string& name)
{
  if (name.empty() || name == BrushFace::NoMaterialName)
  {
    return "The posts need a material: pick an opaque one";
  }
  if (name == CurtainPortalMaterial || name == CurtainOtherMaterial)
  {
    return fmt::format("The posts cannot be {}: pick an opaque material", name);
  }
  const auto& manager = map.materialManager();
  if (const auto* material = manager.material(name))
  {
    // the compiler counts a brush opaque only when each of its materials is (coverage opaque,
    // as the editor's parser derives it from the engine's rules); an area portal never seals
    const auto& parms = material->surfaceParms();
    if (!parms.contains("coverage_opaque") || parms.contains("areaportal"))
    {
      return fmt::format(
        "The post material {} is not opaque to the compiler (no stages, blended, or an area "
        "portal): pick an opaque material such as {}",
        name,
        CurtainFallbackPostMaterial);
    }
  }
  else if (!manager.materials().empty())
  {
    // the compiler makes an undeclared name a blended default material: not opaque
    return fmt::format(
      "No material is named {}: pick an opaque material such as {}",
      name,
      CurtainFallbackPostMaterial);
  }
  return std::nullopt;
}

Result<VisportalCurtainPlan> planVisportalCurtains(
  const VisportalCurtainSettings& settings,
  const MapFormat mapFormat,
  const vm::bbox3d& worldBounds,
  const UvAttributes& uvAttributes,
  const SurfaceAttributes& surfaceAttributes,
  const std::string& postMaterial)
{
  const auto z0 = std::round(settings.bottomZ);
  const auto z1 = std::round(settings.topZ);
  if (!(z1 - z0 >= 1.0))
  {
    return Error{fmt::format(
      "The curtains' top ({}) must lie above their bottom ({})", z1, z0)};
  }
  if (postMaterial.empty())
  {
    return Error{"The posts need a material"};
  }
  const auto context = FaceContext{mapFormat, worldBounds, uvAttributes, surfaceAttributes};
  return settings.layout == CurtainLayout::Grid
           ? planGrid(settings, z0, z1, postMaterial, context)
           : planPolyline(settings, z0, z1, postMaterial, context);
}

Result<CurtainCounts> predictVisportalCurtains(const VisportalCurtainSettings& settings)
{
  if (!(std::round(settings.topZ) - std::round(settings.bottomZ) >= 1.0))
  {
    return Error{fmt::format(
      "The curtains' top ({}) must lie above their bottom ({})",
      std::round(settings.topZ),
      std::round(settings.bottomZ))};
  }
  auto counts = CurtainCounts{};
  if (settings.layout == CurtainLayout::Grid)
  {
    auto layout = gridLayout(settings);
    if (layout.is_error())
    {
      return Error{errorMessage(layout)};
    }
    counts.curtains = layout.value().curtains;
    counts.posts = layout.value().posts;
    counts.areas = (layout.value().xs.size() + 1) * (layout.value().ys.size() + 1);
  }
  else
  {
    auto layout = lineLayout(settings);
    if (layout.is_error())
    {
      return Error{errorMessage(layout)};
    }
    counts.curtains = layout.value().segments;
    counts.posts = layout.value().posts;
  }
  counts.pvsPortals = 2 * counts.curtains;
  return counts;
}

bool canCreateVisportalCurtains(const Map& map)
{
  return map.worldNode().mapFormat() == MapFormat::Doom3_Valve;
}

CurtainBounds findCurtainBounds(const Map& map)
{
  // The world's brushes in its layers and groups; a layer left out of the export is not part
  // of the compiled map.
  auto boxes = std::vector<vm::bbox3d>{};
  map.worldNode().accept(kdl::overload(
    [](auto&& thisLambda, const WorldNode& node) { node.visitChildren(thisLambda); },
    [](auto&& thisLambda, const LayerNode& node) {
      if (!node.layer().omitFromExport())
      {
        node.visitChildren(thisLambda);
      }
    },
    [](auto&& thisLambda, const GroupNode& node) { node.visitChildren(thisLambda); },
    [](const EntityNode&) {},
    [&](const BrushNode& node) { boxes.push_back(node.brush().bounds()); },
    [](const PatchNode&) {}));

  auto bounds = CurtainBounds{};
  if (boxes.empty())
  {
    return bounds;
  }
  auto world = boxes.front();
  for (const auto& box : boxes)
  {
    world = vm::merge(world, box);
  }
  bounds.world = world;

  // The sky is made of flat brushes (lower than they are wide; a wall never is) joined into
  // pieces: brushes that touch in x and y with their tops within a unit; it is the highest
  // piece that covers at least half the area of the largest one. It roofs the hull: its
  // footprint is the hull's, so a brush beside the hull or a floor on several levels does not
  // change it. The floor's top is the lowest top of the other flat brushes under the sky, so
  // that the curtains reach into the floor everywhere (a lower level, a pit's bed). Curtains
  // reach into every brush of the sky: skyBottom is its highest bottom.
  const auto inf = std::numeric_limits<double>::infinity();
  auto flats = std::vector<size_t>{};
  for (size_t i = 0; i < boxes.size(); ++i)
  {
    const auto size = boxes[i].size();
    if (size.z() < std::min(size.x(), size.y()))
    {
      flats.push_back(i);
    }
  }
  const auto skyPiece = widestPiece(
    boxes, flats, [](const vm::bbox3d& b) { return b.max.z(); }, true);
  if (skyPiece.empty())
  {
    return bounds;
  }
  auto skyBottom = -inf;
  auto fx0 = inf;
  auto fy0 = inf;
  auto fx1 = -inf;
  auto fy1 = -inf;
  auto inSky = std::vector<bool>(boxes.size(), false);
  for (const auto i : skyPiece)
  {
    inSky[i] = true;
    skyBottom = std::max(skyBottom, boxes[i].min.z());
    fx0 = std::min(fx0, boxes[i].min.x());
    fy0 = std::min(fy0, boxes[i].min.y());
    fx1 = std::max(fx1, boxes[i].max.x());
    fy1 = std::max(fy1, boxes[i].max.y());
  }
  auto floorTop = inf;
  for (const auto i : flats)
  {
    const auto& b = boxes[i];
    if (
      !inSky[i] && b.max.z() < skyBottom && b.max.x() > fx0 && b.min.x() < fx1
      && b.max.y() > fy0 && b.min.y() < fy1)
    {
      floorTop = std::min(floorTop, b.max.z());
    }
  }
  if (!(floorTop < skyBottom))
  {
    return bounds;
  }
  bounds.floorTop = floorTop;
  bounds.skyBottom = skyBottom;

  // The walls: brushes on the hull's footprint (brushes beside it are outside the hull) that
  // stand in its outer quarter on a side, are thinner than half of it, and stand in the open
  // column between the floor's top and the sky's bottom (a wall may be stacked from pieces;
  // the sky may reach past it). On each side the interior starts at the wall
  // pieces' least inward face, so that a curtain reaches every piece (anything else there,
  // such as terrain, lies further in); a side without one ends at the footprint's edge.
  auto wx0 = inf;
  auto wy0 = inf;
  auto wx1 = -inf;
  auto wy1 = -inf;
  const auto halfX = (fx1 - fx0) / 2.0;
  const auto halfY = (fy1 - fy0) / 2.0;
  const auto quarterX = halfX / 2.0;
  const auto quarterY = halfY / 2.0;
  for (const auto& box : boxes)
  {
    if (!(box.min.z() < skyBottom - 1.0 && box.max.z() > floorTop + 1.0))
    {
      continue;
    }
    if (
      box.max.x() < fx0 - 1.0 || box.min.x() > fx1 + 1.0 || box.max.y() < fy0 - 1.0
      || box.min.y() > fy1 + 1.0)
    {
      continue;
    }
    const auto sizeX = box.max.x() - box.min.x();
    const auto sizeY = box.max.y() - box.min.y();
    if (sizeX < halfX && box.min.x() < fx0 + quarterX)
    {
      wx0 = std::min(wx0, box.max.x());
    }
    if (sizeX < halfX && box.max.x() > fx1 - quarterX)
    {
      wx1 = std::max(wx1, box.min.x());
    }
    if (sizeY < halfY && box.min.y() < fy0 + quarterY)
    {
      wy0 = std::min(wy0, box.max.y());
    }
    if (sizeY < halfY && box.max.y() > fy1 - quarterY)
    {
      wy1 = std::max(wy1, box.min.y());
    }
  }
  const auto x0 = wx0 < inf ? wx0 : fx0;
  const auto y0 = wy0 < inf ? wy0 : fy0;
  const auto x1 = wx1 > -inf ? wx1 : fx1;
  const auto y1 = wy1 > -inf ? wy1 : fy1;
  if (x1 - x0 >= 1.0 && y1 - y0 >= 1.0)
  {
    bounds.interior = vm::bbox3d{{x0, y0, floorTop}, {x1, y1, skyBottom}};
  }
  return bounds;
}

std::optional<vm::bbox3d> defaultCurtainRegion(const Map& map, const CurtainBounds& bounds)
{
  if (!map.selection().brushes.empty() && map.selectionBounds())
  {
    // The selection cut to the space inside the walls (in x and y), so that selecting the
    // floor puts no grid line inside a wall; a selection beside the interior gives an empty
    // region, which the grid refuses.
    const auto& selected = *map.selectionBounds();
    if (bounds.interior)
    {
      const auto x0 = std::max(selected.min.x(), bounds.interior->min.x());
      const auto y0 = std::max(selected.min.y(), bounds.interior->min.y());
      const auto x1 = std::max(x0, std::min(selected.max.x(), bounds.interior->max.x()));
      const auto y1 = std::max(y0, std::min(selected.max.y(), bounds.interior->max.y()));
      return vm::bbox3d{{x0, y0, selected.min.z()}, {x1, y1, selected.max.z()}};
    }
    return selected;
  }
  return bounds.interior ? bounds.interior : bounds.world;
}

Result<CurtainPolyline> curtainPolylineFromSelection(const Map& map)
{
  auto nodes = std::vector<const EntityNode*>{};
  for (const auto* node : map.selection().entities)
  {
    // a terrain tile is an entity without children too, but not a point
    if (node->entity().pointEntity() && !asTerrainNode(node))
    {
      nodes.push_back(node);
    }
  }
  if (nodes.size() < 2)
  {
    return Error{
      "Select two or more point entities, linked in order by their target keys"};
  }
  if (2 * nodes.size() > CurtainMaxBrushes)
  {
    return Error{fmt::format(
      "A curtain line has at most {} points", CurtainMaxBrushes / 2)};
  }

  auto byName = std::map<std::string, size_t>{};
  for (size_t i = 0; i < nodes.size(); ++i)
  {
    if (const auto* name = nodes[i]->entity().property("name"); name && !name->empty())
    {
      if (!byName.emplace(*name, i).second)
      {
        return Error{fmt::format("Two selected entities are named '{}'", *name)};
      }
    }
  }

  // Every target key of a selected point entity must name another one of them: a line that
  // runs through an entity left out of the selection, or a link to itself, is refused.
  const auto none = nodes.size();
  auto next = std::vector<size_t>(nodes.size(), none);
  auto targeted = std::vector<size_t>(nodes.size(), 0);
  auto links = size_t(0);
  for (size_t i = 0; i < nodes.size(); ++i)
  {
    for (const auto& property : nodes[i]->entity().properties())
    {
      if (
        !property.hasNumberedPrefix(EntityPropertyKeys::Target) || property.value().empty())
      {
        continue;
      }
      const auto found = byName.find(property.value());
      if (found == byName.end())
      {
        return Error{fmt::format(
          "{} targets '{}', which is not a selected point entity: select every point of "
          "the line, or remove the key",
          entityLabel(*nodes[i]),
          property.value())};
      }
      const auto j = found->second;
      if (j == i)
      {
        return Error{fmt::format("{} targets itself", entityLabel(*nodes[i]))};
      }
      if (next[i] == j)
      {
        continue;
      }
      if (next[i] != none)
      {
        return Error{fmt::format(
          "{} targets more than one selected entity", entityLabel(*nodes[i]))};
      }
      if (++targeted[j] > 1)
      {
        return Error{fmt::format(
          "{} is targeted by more than one selected entity", entityLabel(*nodes[j]))};
      }
      next[i] = j;
      ++links;
    }
  }

  auto polyline = CurtainPolyline{};
  polyline.linked = links > 0;
  if (links == 0 && nodes.size() == 2)
  {
    polyline.points = {nodes[0]->entity().origin(), nodes[1]->entity().origin()};
    return polyline;
  }

  auto start = none;
  auto starts = size_t(0);
  for (size_t i = 0; i < nodes.size(); ++i)
  {
    if (targeted[i] == 0)
    {
      ++starts;
      start = i;
    }
  }
  if (starts > 1)
  {
    return Error{fmt::format(
      "The selected point entities make {} separate lines; link them into one with target "
      "keys",
      starts)};
  }
  polyline.closed = starts == 0;
  if (polyline.closed)
  {
    start = 0;
  }

  auto visited = std::vector<bool>(nodes.size(), false);
  for (auto i = start; i != none && !visited[i]; i = next[i])
  {
    visited[i] = true;
    polyline.points.push_back(nodes[i]->entity().origin());
  }
  if (polyline.points.size() != nodes.size())
  {
    return Error{
      "The selected point entities' target links do not make one line; link each to the "
      "next"};
  }
  return polyline;
}

VisportalCurtainReport createVisportalCurtains(
  Map& map, const VisportalCurtainSettings& settings)
{
  auto report = VisportalCurtainReport{};

  auto resolved = settings;
  if (resolved.layout == CurtainLayout::Grid && (!resolved.region || !resolved.span))
  {
    const auto bounds = findCurtainBounds(map);
    if (!resolved.region)
    {
      resolved.region = defaultCurtainRegion(map, bounds);
    }
    if (!resolved.span)
    {
      resolved.span = bounds.interior;
    }
  }
  const auto& postMaterial =
    resolved.postMaterial.empty() ? map.currentMaterialName() : resolved.postMaterial;
  if (const auto problem = curtainPostMaterialProblem(map, postMaterial))
  {
    report.error = *problem;
    map.logger().warn() << "Create visportal curtains: " << report.error;
    return report;
  }

  // The curtains go to the open group or the current layer, in a group of their own; never
  // into a linked group, which would copy them into every linked copy of it, nor into a layer
  // left out of the export, which the compiler would never see.
  auto& parent = parentForNodes(map);
  const auto* layer = dynamic_cast<const LayerNode*>(&parent);
  if (!layer)
  {
    layer = findContainingLayer(&parent);
  }
  if (layer && layer->layer().omitFromExport())
  {
    report.error = fmt::format(
      "The layer {} is left out of the export: the compiler would never see the curtains; "
      "make another layer current",
      layer->name());
    map.logger().warn() << "Create visportal curtains: " << report.error;
    return report;
  }
  for (const auto& linkId : collectParentLinkedGroupIds(parent))
  {
    if (collectGroupsWithLinkId({&map.worldNode()}, linkId).size() > 1)
    {
      report.error =
        "The open group is linked: its copies would get the curtains too; close it first";
      map.logger().warn() << "Create visportal curtains: " << report.error;
      return report;
    }
  }
  const auto& faceConfig = map.gameInfo().gameConfig.faceAttribsConfig;

  auto plan = planVisportalCurtains(
    resolved,
    map.worldNode().mapFormat(),
    map.worldBounds(),
    faceConfig.defaultUvAttributes,
    faceConfig.defaultSurfaceAttributes,
    postMaterial);
  if (plan.is_error())
  {
    report.error = errorMessage(plan);
    map.logger().warn() << "Create visportal curtains: " << report.error;
    return report;
  }

  auto planned = std::move(plan).value();
  report.curtainCount = planned.curtains.size();
  report.postCount = planned.posts.size();

  report.warning = entitiesInPosts(map, planned.posts);
  if (!report.warning.empty())
  {
    map.logger().warn() << "Create visportal curtains: " << report.warning;
  }

  auto owned = std::vector<std::unique_ptr<BrushNode>>{};
  owned.reserve(planned.curtains.size() + planned.posts.size());
  for (auto& brush : planned.curtains)
  {
    owned.push_back(std::make_unique<BrushNode>(std::move(brush)));
  }
  for (auto& brush : planned.posts)
  {
    owned.push_back(std::make_unique<BrushNode>(std::move(brush)));
  }
  // The group is added first and the brushes straight into it (no reparenting, which scans a
  // large layer's children for every brush). Each add command owns what it is given and
  // deletes it if it fails; the brushes stay owned here until the group is in.
  auto* group = new GroupNode{Group{
    resolved.layout == CurtainLayout::Grid
      ? fmt::format("Visportal curtains {}", std::round(resolved.spacing))
      : std::string{"Visportal curtain line"}}};

  auto transaction = Transaction{map, "Create Visportal Curtains"};
  deselectAll(map);
  const auto groupAdded = !addNodes(map, {{&parent, {group}}}).empty();
  auto nodes = std::vector<Node*>{};
  if (groupAdded)
  {
    nodes.reserve(owned.size());
    for (auto& node : owned)
    {
      nodes.push_back(node.release());
    }
  }
  if (!groupAdded || addNodes(map, {{group, std::move(nodes)}}).empty())
  {
    transaction.cancel();
    report.error = "The brushes could not be added";
    map.logger().warn() << "Create visportal curtains: " << report.error;
    return report;
  }
  selectNodes(map, {group});
  report.committed = transaction.commit();
  if (!report.committed)
  {
    report.error = "The editor refused the change";
    map.logger().warn() << "Create visportal curtains: " << report.error;
  }
  else
  {
    map.logger().info() << fmt::format(
      "Created {} visportal curtains and {} posts from z {} to z {}",
      report.curtainCount,
      report.postCount,
      std::round(resolved.bottomZ),
      std::round(resolved.topZ));
  }
  return report;
}

} // namespace tb::mdl
