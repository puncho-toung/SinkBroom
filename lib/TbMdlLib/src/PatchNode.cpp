/*
 Copyright (C) 2021 Kristian Duske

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

#include "mdl/PatchNode.h"

#include "base/Macros.h"
#include "mdl/BrushNode.h"
#include "mdl/EditorContext.h"
#include "mdl/EntityNode.h"
#include "mdl/GroupNode.h"
#include "mdl/Hit.h"
#include "mdl/LayerNode.h"
#include "mdl/ModelUtils.h"
#include "mdl/PickResult.h"
#include "mdl/TagManager.h"
#include "mdl/TagVisitor.h"
#include "mdl/WorldNode.h"

#include "kd/const_overload.h"
#include "kd/contracts.h"
#include "kd/overload.h"
#include "kd/ranges/zip_view.h"
#include "kd/reflection_impl.h"

#include "vm/bbox_io.h" // IWYU pragma: keep
#include "vm/intersection.h"
#include "vm/vec_io.h" // IWYU pragma: keep

#include <algorithm>
#include <cmath>
#include <optional>
#include <ranges>
#include <string>

namespace tb::mdl
{

constexpr static size_t DefaultSubdivisionsPerSurface = 3u;

kdl_reflect_impl(PatchGrid::Point);

const PatchGrid::Point& PatchGrid::point(const size_t row, const size_t col) const
{
  const auto index = row * pointColumnCount + col;
  contract_assert(index < points.size());

  return points[index];
}

size_t PatchGrid::quadRowCount() const
{
  return pointRowCount - 1u;
}

size_t PatchGrid::quadColumnCount() const
{
  return pointColumnCount - 1u;
}

kdl_reflect_impl(PatchGrid);

/**
 * Compute the normals for the given patch grid points.
 *
 * The normals are computed by averaging the normals of the quadrants incident to each
 * point.
 *
 *      *
 *    A | B
 *  *---*---* row
 *    C | D
 *      *
 *     col
 *
 * For a point at row, col, we compute the normals of the incident quadrants A, B, C, D,
 * take their average, and normalize the result. Not every grid point has four incident
 * quadrants (e.g. the corner points have only one). If the grid points of two opposing
 * sides of the grid coincide, we treat them as one grid point and average their normals.
 */
std::vector<vm::vec3d> computeGridNormals(
  const std::vector<BezierPatch::Point>& patchGrid,
  const size_t pointRowCount,
  const size_t pointColumnCount)
{
  /* Returns the index of a grid point with the given coordinates. */
  const auto index = [&](const size_t row, const size_t col) {
    return row * pointColumnCount + col;
  };

  /* Returns the grid point with the given coordinates. */
  const auto gridPoint = [&](const size_t row, const size_t col) {
    return patchGrid[index(row, col)].xyz();
  };

  enum class RowOffset
  {
    Above,
    Below
  };
  enum class ColOffset
  {
    Left,
    Right
  };

  const auto crossForQuadrant =
    [](
      const RowOffset rowOffset,
      const ColOffset colOffset,
      const vm::vec3d& rowVec,
      const vm::vec3d& colVec) {
      switch (rowOffset)
      {
      case RowOffset::Above:
        switch (colOffset)
        {
        case ColOffset::Left:
          return vm::cross(rowVec, colVec);
        case ColOffset::Right:
          return vm::cross(colVec, rowVec);
          switchDefault();
        }
      case RowOffset::Below:
        switch (colOffset)
        {
        case ColOffset::Left:
          return vm::cross(colVec, rowVec);
        case ColOffset::Right:
          return vm::cross(rowVec, colVec);
          switchDefault();
        }
        switchDefault();
      }
    };

  constexpr double EdgeEpsSq = 1e-12;
  constexpr double CrossEpsSq = 1e-18;

  /* Returns the normal of the quadrant next to the grid point with the given coordinates.
   *
   *      *
   *    A | B
   *  *---*---* row
   *    C | D
   *      *
   *     col
   *
   * Quadrant A is above and left of the grid point at row, col, quadrant B is above and
   * right of the grid point, and so on. On non-degenerate quads this computes the exact
   * cross product of adjacent grid edges. When an edge or entire row/column is collapsed
   * (e.g. triangle tiles, cone apexes, sphere poles), it walks outward and falls back to
   * the actual non-degenerate quadrant triangle so normals remain outward and finite.
   */
  const auto normalForQuadrant = [&](
                                   const size_t row,
                                   const size_t col,
                                   const RowOffset rowOffset,
                                   const ColOffset colOffset) {
    const auto dr = rowOffset == RowOffset::Above ? -1 : 1;
    const auto dc = colOffset == ColOffset::Left ? -1 : 1;
    const auto point = gridPoint(row, col);

    auto rFound = std::optional<size_t>{};
    for (auto rCur = static_cast<std::ptrdiff_t>(row) + dr;
         rCur >= 0 && rCur < static_cast<std::ptrdiff_t>(pointRowCount);
         rCur += dr)
    {
      const auto ur = static_cast<size_t>(rCur);
      if (vm::squared_distance(gridPoint(ur, col), point) > EdgeEpsSq)
      {
        rFound = ur;
        break;
      }
    }

    auto cFound = std::optional<size_t>{};
    for (auto cCur = static_cast<std::ptrdiff_t>(col) + dc;
         cCur >= 0 && cCur < static_cast<std::ptrdiff_t>(pointColumnCount);
         cCur += dc)
    {
      const auto uc = static_cast<size_t>(cCur);
      if (vm::squared_distance(gridPoint(row, uc), point) > EdgeEpsSq)
      {
        cFound = uc;
        break;
      }
    }

    if (rFound && cFound)
    {
      const auto rowVec = gridPoint(*rFound, col) - point;
      const auto colVec = gridPoint(row, *cFound) - point;
      const auto n = crossForQuadrant(rowOffset, colOffset, rowVec, colVec);
      if (vm::squared_length(n) > CrossEpsSq)
      {
        return n;
      }
      // Collinear cardinal edges: try diagonal corner of the same quadrant
      const auto diagVec = gridPoint(*rFound, *cFound) - point;
      const auto n1 = crossForQuadrant(rowOffset, colOffset, rowVec, diagVec);
      if (vm::squared_length(n1) > CrossEpsSq)
      {
        return n1;
      }
      const auto n2 = crossForQuadrant(rowOffset, colOffset, diagVec, colVec);
      if (vm::squared_length(n2) > CrossEpsSq)
      {
        return n2;
      }
      return vm::vec3d{0.0, 0.0, 0.0};
    }

    if (rFound && !cFound)
    {
      // Collapsed row (e.g. triangle apex or pole): use diagonal point at *rFound
      const auto rowPt = gridPoint(*rFound, col);
      const auto rowVec = rowPt - point;
      for (auto cCur = static_cast<std::ptrdiff_t>(col) + dc;
           cCur >= 0 && cCur < static_cast<std::ptrdiff_t>(pointColumnCount);
           cCur += dc)
      {
        const auto diagPt = gridPoint(*rFound, static_cast<size_t>(cCur));
        if (vm::squared_distance(diagPt, rowPt) > EdgeEpsSq)
        {
          const auto n = crossForQuadrant(rowOffset, colOffset, rowVec, diagPt - point);
          if (vm::squared_length(n) > CrossEpsSq)
          {
            return n;
          }
        }
      }
      return vm::vec3d{0.0, 0.0, 0.0};
    }

    if (!rFound && cFound)
    {
      // Collapsed column: use diagonal point at *cFound
      const auto colPt = gridPoint(row, *cFound);
      const auto colVec = colPt - point;
      for (auto rCur = static_cast<std::ptrdiff_t>(row) + dr;
           rCur >= 0 && rCur < static_cast<std::ptrdiff_t>(pointRowCount);
           rCur += dr)
      {
        const auto diagPt = gridPoint(static_cast<size_t>(rCur), *cFound);
        if (vm::squared_distance(diagPt, colPt) > EdgeEpsSq)
        {
          const auto n = crossForQuadrant(rowOffset, colOffset, diagPt - point, colVec);
          if (vm::squared_length(n) > CrossEpsSq)
          {
            return n;
          }
        }
      }
      return vm::vec3d{0.0, 0.0, 0.0};
    }

    return vm::vec3d{0.0, 0.0, 0.0};
  };

  const size_t t = 0u;                    // top row
  const size_t b = pointRowCount - 1u;    // bottom row
  const size_t l = 0u;                    // left column
  const size_t r = pointColumnCount - 1u; // right column

  auto normals = std::vector<vm::vec3d>{};
  normals.resize(patchGrid.size());

  // corner normals
  normals[index(t, l)] = normalForQuadrant(t, l, RowOffset::Below, ColOffset::Right);
  normals[index(t, r)] = normalForQuadrant(t, r, RowOffset::Below, ColOffset::Left);
  normals[index(b, l)] = normalForQuadrant(b, l, RowOffset::Above, ColOffset::Right);
  normals[index(b, r)] = normalForQuadrant(b, r, RowOffset::Above, ColOffset::Left);

  // top and bottom row normals, excluding corners
  for (size_t col = 1u; col < r; ++col)
  {
    normals[index(t, col)] =
      (normalForQuadrant(t, col, RowOffset::Below, ColOffset::Left)
       + normalForQuadrant(t, col, RowOffset::Below, ColOffset::Right))
      / static_cast<double>(2);
    normals[index(b, col)] =
      (normalForQuadrant(b, col, RowOffset::Above, ColOffset::Left)
       + normalForQuadrant(b, col, RowOffset::Above, ColOffset::Right))
      / static_cast<double>(2);
  }

  // left and right column normals, excluding corners
  for (size_t row = 1u; row < b; ++row)
  {
    normals[index(row, l)] =
      (normalForQuadrant(row, l, RowOffset::Above, ColOffset::Right)
       + normalForQuadrant(row, l, RowOffset::Below, ColOffset::Right))
      / static_cast<double>(2);
    normals[index(row, r)] =
      (normalForQuadrant(row, r, RowOffset::Above, ColOffset::Left)
       + normalForQuadrant(row, r, RowOffset::Below, ColOffset::Left))
      / static_cast<double>(2);
  }

  // inner point normals
  for (size_t row = 1u; row < b; ++row)
  {
    for (size_t col = 1u; col < r; ++col)
    {
      normals[index(row, col)] =
        (normalForQuadrant(row, col, RowOffset::Above, ColOffset::Left)
         + normalForQuadrant(row, col, RowOffset::Above, ColOffset::Right)
         + normalForQuadrant(row, col, RowOffset::Below, ColOffset::Left)
         + normalForQuadrant(row, col, RowOffset::Below, ColOffset::Right))
        / static_cast<double>(4);
    }
  }

  // Relative seam epsilon capped at Q3 Radiant's 1.0 world unit so tiny patches do not
  // falsely weld open edges while closed seams on normal-sized patches weld cleanly.
  const auto gridBounds = vm::bbox3d::build(
    patchGrid | std::views::transform([](const auto& pt) { return pt.xyz(); }));
  const double diag = gridBounds ? vm::length(gridBounds->size()) : 0.0;
  const double seamEps = std::min(1.0, std::max(1e-4, 1e-3 * diag));
  const double seamEpsSq = seamEps * seamEps;

  constexpr double NormalEpsSq = 1e-24;
  const auto combineSeamNormals = [](vm::vec3d& nA, vm::vec3d& nB) {
    const double lenSqA = vm::squared_length(nA);
    const double lenSqB = vm::squared_length(nB);
    if (lenSqA > NormalEpsSq && lenSqB > NormalEpsSq)
    {
      const auto uA = nA / std::sqrt(lenSqA);
      const auto uB = nB / std::sqrt(lenSqB);
      if (vm::dot(uA, uB) > -0.95)
      {
        const auto combined = (nA + nB) / static_cast<double>(2);
        nA = nB = combined;
      }
    }
    else if (lenSqA > NormalEpsSq)
    {
      nB = nA;
    }
    else if (lenSqB > NormalEpsSq)
    {
      nA = nB;
    }
  };

  // check opposing sides of the grid, if their corresponding points coincide, combine the
  // normals
  for (size_t row = 0u; row < pointRowCount; ++row)
  {
    if (vm::squared_distance(gridPoint(row, l), gridPoint(row, r)) < seamEpsSq)
    {
      combineSeamNormals(normals[index(row, l)], normals[index(row, r)]);
    }
  }
  for (size_t col = 0u; col < pointColumnCount; ++col)
  {
    if (vm::squared_distance(gridPoint(t, col), gridPoint(b, col)) < seamEpsSq)
    {
      combineSeamNormals(normals[index(t, col)], normals[index(b, col)]);
    }
  }

  const auto isFiniteVec = [](const vm::vec3d& v) {
    return std::isfinite(v.x()) && std::isfinite(v.y()) && std::isfinite(v.z());
  };

  // Safe normalize: never divide by zero -> NaN
  auto valid = std::vector<bool>(normals.size(), false);
  bool anyInvalid = false;
  for (size_t i = 0u; i < normals.size(); ++i)
  {
    const double lenSq = vm::squared_length(normals[i]);
    if (lenSq > NormalEpsSq && isFiniteVec(normals[i]))
    {
      normals[i] = normals[i] / std::sqrt(lenSq);
      valid[i] = true;
    }
    else
    {
      normals[i] = vm::vec3d{0.0, 0.0, 0.0};
      anyInvalid = true;
    }
  }

  // Propagate valid normals to any remaining zero/degenerate vertices from 8-neighbors
  if (anyInvalid)
  {
    const size_t maxPasses = std::max(pointRowCount, pointColumnCount);
    for (size_t pass = 0u; pass < maxPasses; ++pass)
    {
      bool progress = false;
      auto nextNormals = normals;
      auto nextValid = valid;
      for (size_t row = 0u; row < pointRowCount; ++row)
      {
        for (size_t col = 0u; col < pointColumnCount; ++col)
        {
          const size_t idx = index(row, col);
          if (valid[idx])
          {
            continue;
          }
          vm::vec3d sum{0.0, 0.0, 0.0};
          for (int dr = -1; dr <= 1; ++dr)
          {
            for (int dc = -1; dc <= 1; ++dc)
            {
              if (dr == 0 && dc == 0)
              {
                continue;
              }
              const auto nr = static_cast<std::ptrdiff_t>(row) + dr;
              const auto nc = static_cast<std::ptrdiff_t>(col) + dc;
              if (
                nr >= 0 && nr < static_cast<std::ptrdiff_t>(pointRowCount) && nc >= 0
                && nc < static_cast<std::ptrdiff_t>(pointColumnCount))
              {
                const size_t nIdx =
                  index(static_cast<size_t>(nr), static_cast<size_t>(nc));
                if (valid[nIdx])
                {
                  sum = sum + normals[nIdx];
                }
              }
            }
          }
          const double lenSq = vm::squared_length(sum);
          if (lenSq > NormalEpsSq)
          {
            nextNormals[idx] = sum / std::sqrt(lenSq);
            nextValid[idx] = true;
            progress = true;
          }
        }
      }
      normals = std::move(nextNormals);
      valid = std::move(nextValid);
      if (!progress)
      {
        break;
      }
    }

    for (size_t i = 0u; i < normals.size(); ++i)
    {
      if (!valid[i] || !isFiniteVec(normals[i]))
      {
        normals[i] = vm::vec3d{0.0, 0.0, 1.0};
      }
    }
  }

  return normals;
}

PatchGrid makePatchGrid(const BezierPatch& patch, const size_t subdivisionsPerSurface)
{
  const size_t gridPointRowCount =
    patch.surfaceRowCount() * (size_t(1) << subdivisionsPerSurface) + 1u;
  const size_t gridPointColumnCount =
    patch.surfaceColumnCount() * (size_t(1) << subdivisionsPerSurface) + 1u;

  const auto patchGrid = patch.evaluate(subdivisionsPerSurface);
  const auto normals =
    computeGridNormals(patchGrid, gridPointRowCount, gridPointColumnCount);
  contract_assert(patchGrid.size() == normals.size());

  auto points = std::vector<PatchGrid::Point>{};
  for (const auto [point, normal] : kdl::views::zip(patchGrid, normals))
  {
    const auto position = vm::slice<3>(point, 0);
    const auto uvCoords = vm::slice<2>(point, 3);
    points.push_back(PatchGrid::Point{position, uvCoords, normal});
  }
  contract_pre(!points.empty());

  const auto bounds =
    *vm::bbox3d::build(points | std::views::transform(&PatchGrid::Point::position));

  return {gridPointRowCount, gridPointColumnCount, std::move(points), bounds};
}

const HitType::Type PatchNode::PatchHitType = HitType::freeType();

PatchNode::PatchNode(BezierPatch patch)
  : m_patch{std::move(patch)}
  , m_grid{makePatchGrid(m_patch, DefaultSubdivisionsPerSurface)}
{
}

const EntityNodeBase* PatchNode::entity() const
{
  return visitParent(
           kdl::overload(
             [](const WorldNode& worldNode) -> const EntityNodeBase* {
               return &worldNode;
             },
             [](const EntityNode& entityNode) -> const EntityNodeBase* {
               return &entityNode;
             },
             [](auto&& thisLambda, const LayerNode& layerNode) -> const EntityNodeBase* {
               return layerNode.visitParent(thisLambda).value_or(nullptr);
             },
             [](auto&& thisLambda, const GroupNode& groupNode) -> const EntityNodeBase* {
               return groupNode.visitParent(thisLambda).value_or(nullptr);
             },
             [](auto&& thisLambda, const BrushNode& brushNode) -> const EntityNodeBase* {
               return brushNode.visitParent(thisLambda).value_or(nullptr);
             },
             [](auto&& thisLambda, const PatchNode& patchNode) -> const EntityNodeBase* {
               return patchNode.visitParent(thisLambda).value_or(nullptr);
             }))
    .value_or(nullptr);
}

EntityNodeBase* PatchNode::entity()
{
  return KDL_CONST_OVERLOAD(entity());
}

const BezierPatch& PatchNode::patch() const
{
  return m_patch;
}

BezierPatch PatchNode::setPatch(BezierPatch patch)
{
  const auto nodeChange = NotifyNodeChange{*this};
  const auto boundsChange = NotifyPhysicalBoundsChange{*this};

  if (
    !patch.material() && m_patch.material()
    && patch.materialName() == m_patch.materialName())
  {
    patch.setMaterial(const_cast<gl::Material*>(m_patch.material()));
  }

  auto previousPatch = std::exchange(m_patch, std::move(patch));
  m_grid = makePatchGrid(m_patch, DefaultSubdivisionsPerSurface);
  invalidateSerializedCache();
  return previousPatch;
}

void PatchNode::setMaterial(gl::Material* material)
{
  m_patch.setMaterial(material);
  invalidateSerializedCache();
}

const PatchGrid& PatchNode::grid() const
{
  return m_grid;
}

bool PatchNode::faceSelected() const
{
  return m_faceSelected;
}

void PatchNode::selectFace()
{
  m_faceSelected = true;
}

void PatchNode::deselectFace()
{
  m_faceSelected = false;
}

const std::string& PatchNode::doGetName() const
{
  static const auto name = std::string{"patch"};
  return name;
}

const vm::bbox3d& PatchNode::doGetLogicalBounds() const
{
  return m_patch.bounds();
}

const vm::bbox3d& PatchNode::doGetPhysicalBounds() const
{
  return m_grid.bounds;
}

double PatchNode::doGetProjectedArea(const vm::axis::type axis) const
{
  // computing the projected area of a patch is expensive, so we just use the bounds
  const vm::vec3d size = physicalBounds().size();
  switch (axis)
  {
  case vm::axis::x:
    return size.y() * size.z();
  case vm::axis::y:
    return size.x() * size.z();
  case vm::axis::z:
    return size.x() * size.y();
  default:
    return 0.0;
  }
}

Node* PatchNode::doClone(const vm::bbox3d&) const
{
  auto result = std::make_unique<PatchNode>(m_patch);
  cloneLinkId(*result);
  return result.release();
}

bool PatchNode::doCanAddChild(const Node&) const
{
  return false;
}

bool PatchNode::doCanRemoveChild(const Node&) const
{
  return false;
}

bool PatchNode::doRemoveIfEmpty() const
{
  return false;
}

bool PatchNode::doShouldAddToSpacialIndex() const
{
  return true;
}

bool PatchNode::doSelectable() const
{
  return true;
}

void PatchNode::doPick(
  const EditorContext& editorContext, const vm::ray3d& pickRay, PickResult& pickResult)
{
  if (!editorContext.visible(*this))
  {
    return;
  }

  const auto paddedBounds = vm::bbox3d{
    m_grid.bounds.min - vm::vec3d::fill(1e-4), m_grid.bounds.max + vm::vec3d::fill(1e-4)};
  if (!vm::intersect_ray_bbox(pickRay, paddedBounds))
  {
    return;
  }

  auto closestDist = std::optional<double>{};
  auto closestHitPoint = vm::vec3d{};

  const auto testTriangle = [&](const auto& p0, const auto& p1, const auto& p2) {
    if (vm::squared_length(vm::cross(p1 - p0, p2 - p0)) <= 1e-12)
    {
      return;
    }
    if (const auto distance = vm::intersect_ray_triangle(pickRay, p0, p1, p2))
    {
      if (!closestDist || *distance < *closestDist)
      {
        closestDist = *distance;
        closestHitPoint = vm::point_at_distance(pickRay, *distance);
      }
    }
  };

  for (size_t row = 0u; row < m_grid.pointRowCount - 1u; ++row)
  {
    for (size_t col = 0u; col < m_grid.pointColumnCount - 1u; ++col)
    {
      const auto v0 = m_grid.point(row, col).position;
      const auto v1 = m_grid.point(row, col + 1u).position;
      const auto v2 = m_grid.point(row + 1u, col + 1u).position;
      const auto v3 = m_grid.point(row + 1u, col).position;

      testTriangle(v0, v1, v2);
      testTriangle(v2, v3, v0);
    }
  }

  if (closestDist)
  {
    pickResult.addHit(Hit(PatchHitType, *closestDist, closestHitPoint, this));
  }
}

void PatchNode::doFindNodesContaining(const vm::vec3d&, std::vector<Node*>&) {}

void PatchNode::doAccept(NodeVisitor& visitor)
{
  visitor.visit(*this);
}

void PatchNode::doAccept(ConstNodeVisitor& visitor) const
{
  visitor.visit(*this);
}

Node* PatchNode::doGetContainer()
{
  return parent();
}

LayerNode* PatchNode::doGetContainingLayer()
{
  return findContainingLayer(this);
}

GroupNode* PatchNode::doGetContainingGroup()
{
  return findContainingGroup(this);
}

void PatchNode::initializeTags(TagManager& tagManager)
{
  tagManager.updateTags(*this, true);
}

void PatchNode::updateTags(TagManager& tagManager)
{
  tagManager.updateTags(*this, false);
}

void PatchNode::doAcceptTagVisitor(TagVisitor& visitor)
{
  visitor.visit(*this);
}

void PatchNode::doAcceptTagVisitor(ConstTagVisitor& visitor) const
{
  visitor.visit(*this);
}

} // namespace tb::mdl
