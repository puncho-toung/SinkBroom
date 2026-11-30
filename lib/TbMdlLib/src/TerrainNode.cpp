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

#include "mdl/TerrainNode.h"

#include "mdl/EditorContext.h"
#include "mdl/PickResult.h"
#include "mdl/Terrain.h"

#include "kd/contracts.h"

#include "vm/intersection.h"
#include "vm/vec.h"

#include "TerrainEdit.h"
#include "TerrainSweep.h"

#include <algorithm>
#include <atomic>
#include <limits>

namespace tb::mdl
{
namespace
{

namespace et = exact::terrain;
namespace te = terrainedit;

vm::vec3f samplePoint(const Terrain& terrain, const uint16_t index)
{
  const auto& sample = terrain.samples()[index];
  const auto* origin = terrain.origin();
  return vm::vec3f{
    float(origin[0] + sample.x), float(origin[1] + sample.y), float(origin[2] + sample.z)};
}

} // namespace

const HitType::Type TerrainNode::TerrainHitType = HitType::freeType();

TerrainNode::TerrainNode(Entity entity)
  : EntityNode{std::move(entity)}
{
  contract_pre(m_entity.terrain() != nullptr);
}

const Terrain& TerrainNode::terrain() const
{
  return *m_entity.terrain();
}

const vm::bbox3d& TerrainNode::doGetLogicalBounds() const
{
  if (!m_cachedBounds)
  {
    m_cachedBounds = terrain().bounds();
  }
  return *m_cachedBounds;
}

const vm::bbox3d& TerrainNode::doGetPhysicalBounds() const
{
  return doGetLogicalBounds();
}

Node* TerrainNode::doClone(const vm::bbox3d& /* worldBounds */) const
{
  auto result = std::make_unique<TerrainNode>(m_entity);
  cloneLinkId(*result);
  cloneAttributes(*result);
  return result.release();
}

bool TerrainNode::doCanAddChild(const Node& /* child */) const
{
  return false;
}

bool TerrainNode::doRemoveIfEmpty() const
{
  return false;
}

void TerrainNode::doPick(
  const EditorContext& editorContext, const vm::ray3d& ray, PickResult& pickResult)
{
  if (!editorContext.visible(*this))
  {
    return;
  }

  const auto& bounds = logicalBounds();
  if (!bounds.contains(ray.origin) && !vm::intersect_ray_bbox(ray, bounds))
  {
    return;
  }

  // G3-8: from the arrays, no cached mesh. A ray from outside reaches an exposed face before
  // any buried one, so the nearest front face is the visible surface.
  auto bestDistance = std::numeric_limits<double>::max();
  auto bestSpan = uint32_t(0);
  auto bestRole = uint8_t(0);
  forEachTerrainFace(
    terrain(),
    [&](
      const vm::vec3f& a,
      const vm::vec3f& b,
      const vm::vec3f& c,
      const uint32_t spanId,
      const uint16_t,
      const uint8_t role) {
      const auto pa = vm::vec3d{a}, pb = vm::vec3d{b}, pc = vm::vec3d{c};
      if (vm::dot(vm::cross(pb - pa, pc - pa), ray.direction) >= 0.0)
      {
        return;
      }
      if (const auto distance = vm::intersect_ray_triangle(ray, pa, pb, pc);
          distance && *distance < bestDistance)
      {
        bestDistance = *distance;
        bestSpan = spanId;
        bestRole = role;
      }
    });

  if (bestSpan != 0)
  {
    const auto hitPoint = vm::point_at_distance(ray, bestDistance);
    pickResult.addHit(
      Hit{TerrainHitType, bestDistance, hitPoint, TerrainHit{this, bestSpan, bestRole}});
  }
}

void TerrainNode::doPropertiesDidChange(const vm::bbox3d& /* oldBounds */)
{
  m_cachedBounds = std::nullopt;
  nodePhysicalBoundsDidChange();
}

const TerrainNode* asTerrainNode(const Node* node)
{
  return dynamic_cast<const TerrainNode*>(node);
}

TerrainNode* asTerrainNode(Node* node)
{
  return dynamic_cast<TerrainNode*>(node);
}

void forEachTerrainFace(
  const Terrain& terrain,
  const std::function<void(
    const vm::vec3f&, const vm::vec3f&, const vm::vec3f&, uint32_t, uint16_t, uint8_t)>& f)
{
  const auto numSamples = terrain.samples().size();
  const auto emit = [&](
                      const vm::vec3f& a,
                      const vm::vec3f& b,
                      const vm::vec3f& c,
                      const uint32_t spanId,
                      const uint16_t material,
                      const uint8_t role) {
    if (vm::squared_length(vm::cross(b - a, c - a)) > 0.0f)
    {
      f(a, b, c, spanId, material, role);
    }
  };

  for (const auto& span : terrain.spans())
  {
    if (!std::ranges::all_of(span.sample, [&](const auto i) { return i < numSamples; }))
    {
      continue;
    }

    vm::vec3f bottom[3], top[3];
    for (size_t k = 0; k < 3; ++k)
    {
      bottom[k] = samplePoint(terrain, span.sample[k]);
      top[k] = samplePoint(terrain, span.sample[k + 3]);
    }

    // the top cap is counter-clockwise from +Z (TC3), the bottom cap faces down
    emit(top[0], top[1], top[2], span.id, span.material[0], et::ROLE_TOP);
    emit(bottom[0], bottom[2], bottom[1], span.id, span.material[1], et::ROLE_BOTTOM);
    for (size_t k = 0; k < 3; ++k)
    {
      const auto l = (k + 1) % 3;
      const auto role = uint8_t(et::ROLE_SIDE0 + k);
      // side k over edge k -> k + 1, outward: bottom k, bottom k+1, top k+1, top k
      emit(bottom[k], bottom[l], top[l], span.id, span.material[2], role);
      emit(bottom[k], top[l], top[k], span.id, span.material[2], role);
    }
  }
}

namespace
{
std::atomic<uint64_t> previewBuilds{0};
} // namespace

uint64_t terrainPreviewBuilds()
{
  return previewBuilds.load(std::memory_order_relaxed);
}

std::vector<TerrainPreviewTriangle> buildTerrainPreview(
  const Terrain& terrain, const TerrainNeighbours& neighbours)
{
  previewBuilds.fetch_add(1, std::memory_order_relaxed);
  // the edit set: the tile and its neighbours, ascending tileId (BuildPreview's precondition)
  auto members = std::vector<const Terrain*>{&terrain};
  for (const auto* neighbour : neighbours)
  {
    if (neighbour && neighbour->step() == terrain.step())
    {
      members.push_back(neighbour);
    }
  }
  std::ranges::sort(
    members, [](const auto* a, const auto* b) { return a->tileId() < b->tileId(); });

  auto tiles = std::vector<te::ETile>{};
  tiles.reserve(members.size());
  auto index = size_t(0);
  for (const auto* member : members)
  {
    auto tile = te::ETile{};
    if (te::Unpack(member->tile(), &tile) != exact::OK)
    {
      if (member == &terrain)
      {
        return buildSimpleTerrainPreview(terrain);
      }
      continue; // a neighbour the core cannot read: its border counts as open
    }
    if (member == &terrain)
    {
      index = tiles.size();
    }
    tiles.push_back(std::move(tile));
  }

  auto set = te::EditSet{};
  for (auto& tile : tiles)
  {
    set.tiles.push_back(&tile);
  }

  auto mesh = std::vector<te::MeshTri>{};
  auto apertures = std::vector<te::EdgePiece>{};
  if (te::BuildPreview(set, uint16_t(index), &mesh, &apertures) != exact::OK)
  {
    return buildSimpleTerrainPreview(terrain);
  }

  auto result = std::vector<TerrainPreviewTriangle>{};
  result.reserve(mesh.size());
  for (const auto& tri : mesh)
  {
    auto triangle = TerrainPreviewTriangle{};
    for (size_t v = 0; v < 3; ++v)
    {
      triangle.p[v] = vm::vec3f{tri.p[v][0], tri.p[v][1], tri.p[v][2]};
      triangle.n[v] = vm::vec3f{tri.n[v][0], tri.n[v][1], tri.n[v][2]};
    }
    triangle.spanId = tri.spanId;
    triangle.material = tri.mat;
    triangle.role = tri.role;
    result.push_back(triangle);
  }
  return result;
}

std::vector<TerrainPreviewTriangle> buildSimpleTerrainPreview(const Terrain& terrain)
{
  auto result = std::vector<TerrainPreviewTriangle>{};
  result.reserve(terrain.spans().size() * 8);
  forEachTerrainFace(
    terrain,
    [&](
      const vm::vec3f& a,
      const vm::vec3f& b,
      const vm::vec3f& c,
      const uint32_t spanId,
      const uint16_t material,
      const uint8_t role) {
      const auto normal = vm::normalize(vm::cross(b - a, c - a));
      result.push_back(
        TerrainPreviewTriangle{{a, b, c}, {normal, normal, normal}, spanId, material, role});
    });
  return result;
}

} // namespace tb::mdl
