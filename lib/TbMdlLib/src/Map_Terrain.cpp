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

#include "mdl/Map_Terrain.h"

#include "base/Logger.h"
#include "mdl/EditorContext.h"
#include "mdl/EntityProperties.h"
#include "mdl/Grid.h"
#include "mdl/GroupNode.h"
#include "mdl/Hit.h"
#include "mdl/HitFilter.h"
#include "mdl/LayerNode.h"
#include "mdl/Map.h"
#include "mdl/Map_Nodes.h"
#include "mdl/ModelUtils.h"
#include "mdl/PickResult.h"
#include "mdl/Terrain.h"
#include "mdl/TerrainNode.h"
#include "mdl/WorldNode.h"
#include "mdl/TerrainStrokeCommand.h"
#include "mdl/TransactionScope.h"

#include "TerrainBudget.h"
#include "TerrainEdit.h"
#include "TerrainField.h"
#include "TerrainFit.h"

#include "kd/task_manager.h"

#include <fmt/format.h>

#include "kd/overload.h"
#include "kd/result.h"
#include "kd/string_compare.h"

#include <array>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <functional>
#include <optional>
#include <ranges>
#include <string>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <unordered_set>

namespace tb::mdl
{
namespace
{

bool isWhole(const double value)
{
  return std::isfinite(value) && std::floor(value) == value;
}

/**
 * The (dtx, dty, dz) of a pure translation by whole tiles in X and Y and whole units in Z,
 * or nothing with the reason.
 */
std::optional<std::array<int32_t, 3>> terrainTranslation(
  const vm::mat4x4d& m, std::string& reason)
{
  for (size_t c = 0; c < 3; ++c)
  {
    for (size_t r = 0; r < 4; ++r)
    {
      if (m[c][r] != (c == r ? 1.0 : 0.0))
      {
        reason = "terrain tiles can only be moved, not rotated, scaled or sheared";
        return std::nullopt;
      }
    }
  }
  if (m[3][3] != 1.0)
  {
    reason = "terrain tiles can only be moved";
    return std::nullopt;
  }

  const auto dx = m[3][0], dy = m[3][1], dz = m[3][2];
  if (
    !isWhole(dx / 1024.0) || !isWhole(dy / 1024.0) || !isWhole(dz)
    || std::abs(dx) > 262144.0 || std::abs(dy) > 262144.0 || std::abs(dz) > 262144.0)
  {
    reason = "terrain tiles move by whole tiles (1024 units) in X and Y and whole units in Z";
    return std::nullopt;
  }
  return std::array<int32_t, 3>{int32_t(dx / 1024.0), int32_t(dy / 1024.0), int32_t(dz)};
}

} // namespace

std::optional<std::string> terrainPropertyRefusal(
  const Entity& entity, const std::string& key, const std::string* value)
{
  const auto& terrain = entity.terrain();
  if (!terrain)
  {
    return std::nullopt;
  }
  if (key == EntityPropertyKeys::Classname)
  {
    if (value && *value == Terrain::Classname)
    {
      return std::nullopt;
    }
    return "classname is fixed on a terrain tile";
  }
  if (key == Terrain::NameKey)
  {
    if (value && *value == terrain->name())
    {
      return std::nullopt;
    }
    return fmt::format("a tile's name is its row name, {}", terrain->name());
  }
  if (kdl::ci::str_is_equal(key, EntityPropertyKeys::Classname))
  {
    return fmt::format(
      "Doom 3 reads keys without case, so {} would replace the tile's classname", key);
  }
  if (kdl::ci::str_is_equal(key, Terrain::NameKey))
  {
    return fmt::format(
      "Doom 3 reads keys without case, so {} would replace the tile's name", key);
  }
  auto index = uint64_t(0);
  const auto rowClass = exact::terrain::detail::RowClass(key.c_str(), &index);
  if (rowClass < 0)
  {
    return fmt::format(
      "the row codec owns the keys that start with terrain_ (in any case) and does not know "
      "{}: the tile would not load after a save",
      key);
  }
  if (rowClass == 8) // terrain_fit
  {
    if (value == nullptr || parseTerrainFit(value) >= 0)
    {
      return std::nullopt;
    }
    return "terrain_fit takes a whole number from 0 to 64";
  }
  if (rowClass >= 1 && rowClass <= 12)
  {
    return fmt::format("{} is one of the tile's rows, which are written from the tile", key);
  }
  return std::nullopt; // not a terrain_ key, or terrain_shade_* (2C-4)
}

std::optional<std::string> terrainEntityRefusal(const Entity& entity)
{
  const auto& terrain = entity.terrain();
  if (!terrain)
  {
    return std::nullopt;
  }
  if (entity.property(EntityPropertyKeys::Classname) == nullptr)
  {
    return "classname is fixed on a terrain tile";
  }
  if (entity.property(Terrain::NameKey) == nullptr)
  {
    return fmt::format("a tile's name is its row name, {}", terrain->name());
  }
  for (const auto& property : entity.properties())
  {
    if (auto refusal = terrainPropertyRefusal(entity, property.key(), &property.value()))
    {
      return refusal;
    }
  }
  return std::nullopt;
}

bool checkTerrainContents(
  Map& map, const std::vector<std::pair<Node*, NodeContents>>& nodesToSwap)
{
  for (const auto& [node, contents] : nodesToSwap)
  {
    const auto* entity = std::get_if<Entity>(&contents.get());
    const auto* terrainNode = entity ? asTerrainNode(node) : nullptr;
    if (!terrainNode)
    {
      continue;
    }
    auto refusal = entity->terrain() ? terrainEntityRefusal(*entity)
                                     : std::optional<std::string>{"its rows would be lost"};
    if (refusal)
    {
      map.logger().error() << "Cannot change " << terrainNode->terrain().name() << ": "
                           << *refusal;
      return false;
    }
  }
  return true;
}

const Hit& terrainSculptHit(const PickResult& pickResult)
{
  const auto& hit = pickResult.first(HitFilters::type(nodeHitType()));
  if (hit.isMatch() && hit.type() == TerrainNode::TerrainHitType)
  {
    if (const auto* node = hit.target<TerrainHit>().node; node && node->editable())
    {
      return hit;
    }
  }
  return Hit::NoHit;
}

Entity makeTerrainEntity(Entity entity, std::shared_ptr<const Terrain> terrain)
{
  entity.addOrUpdateProperty(Terrain::NameKey, terrain->name());
  entity.setTerrain(std::move(terrain));
  return entity;
}

Result<Entity> transformTerrainEntity(
  const TerrainNode& terrainNode, const vm::mat4x4d& transformation)
{
  auto reason = std::string{};
  const auto delta = terrainTranslation(transformation, reason);
  if (!delta)
  {
    return Error{reason};
  }
  return terrainNode.terrain().translated((*delta)[0], (*delta)[1], (*delta)[2])
         | kdl::transform([&](auto terrain) {
             return makeTerrainEntity(terrainNode.entity(), std::move(terrain));
           });
}

std::unordered_map<uint32_t, TerrainNode*> collectTerrainTiles(WorldNode& worldNode)
{
  auto result = std::unordered_map<uint32_t, TerrainNode*>{};
  worldNode.accept(kdl::overload(
    [](auto&& thisLambda, WorldNode& node) { node.visitChildren(thisLambda); },
    [](auto&& thisLambda, LayerNode& node) { node.visitChildren(thisLambda); },
    [](GroupNode&) {},
    [&](EntityNode& node) {
      if (auto* terrainNode = asTerrainNode(&node))
      {
        result.try_emplace(terrainNode->terrain().tileId(), terrainNode);
      }
    },
    [](BrushNode&) {},
    [](PatchNode&) {}));
  return result;
}

std::optional<uint32_t> neighbourTileId(const Terrain& terrain, const int dx, const int dy)
{
  const auto tx = int32_t(terrain.tx()) + dx, ty = int32_t(terrain.ty()) + dy;
  if (tx < -32768 || tx > 32767 || ty < -32768 || ty > 32767)
  {
    return std::nullopt;
  }
  return Terrain::makeTileId(int16_t(tx), int16_t(ty));
}

void TerrainTileIndex::invalidate()
{
  m_valid = false;
  m_tiles.clear();
}

const TerrainNode* TerrainTileIndex::find(WorldNode& worldNode, const uint32_t tileId)
{
  if (!m_valid)
  {
    m_tiles = collectTerrainTiles(worldNode);
    m_valid = true;
  }
  const auto it = m_tiles.find(tileId);
  return it != m_tiles.end() ? it->second : nullptr;
}

TerrainNeighbours TerrainTileIndex::neighbours(WorldNode& worldNode, const Terrain& terrain)
{
  static constexpr int offsets[8][2] = {
    {-1, 0}, {1, 0}, {0, -1}, {0, 1}, {-1, -1}, {1, -1}, {-1, 1}, {1, 1}};
  auto result = TerrainNeighbours{};
  for (size_t i = 0; i < 8; ++i)
  {
    if (const auto id = neighbourTileId(terrain, offsets[i][0], offsets[i][1]))
    {
      if (const auto* node = find(worldNode, *id))
      {
        result[i] = &node->terrain();
      }
    }
  }
  return result;
}

bool checkTerrainAdd(Map& map, const kdl::flat_map<Node*, std::vector<Node*>>& nodes)
{
  auto added = std::vector<const TerrainNode*>{};
  for (const auto& [parent, children] : nodes)
  {
    for (const auto* child : children)
    {
      if (const auto* terrainNode = asTerrainNode(child))
      {
        if (!dynamic_cast<const LayerNode*>(parent))
        {
          map.logger().error() << "Cannot add " << terrainNode->terrain().name()
                               << ": terrain tiles live in a layer only";
          return false;
        }
        if (const auto refusal = terrainEntityRefusal(terrainNode->entity()))
        {
          map.logger().error() << "Cannot add " << terrainNode->terrain().name() << ": "
                               << *refusal;
          return false;
        }
        added.push_back(terrainNode);
      }
    }
  }
  if (added.empty())
  {
    return true;
  }

  auto ids = std::unordered_set<uint32_t>{};
  for (const auto& [id, node] : collectTerrainTiles(map.worldNode()))
  {
    ids.insert(id);
  }
  for (const auto* terrainNode : added)
  {
    if (!ids.insert(terrainNode->terrain().tileId()).second)
    {
      map.logger().error() << "Cannot add " << terrainNode->terrain().name()
                           << ": that tile exists";
      return false;
    }
  }
  return true;
}

size_t dropTerrainTilesThatCannotBeAdded(
  Map& map, kdl::flat_map<Node*, std::vector<Node*>>& nodes, const std::string& operation)
{
  auto ids = std::optional<std::unordered_set<uint32_t>>{};
  auto kept = kdl::flat_map<Node*, std::vector<Node*>>{};
  auto dropped = std::vector<std::string>{};
  for (const auto& [parent, children] : nodes)
  {
    auto keep = std::vector<Node*>{};
    for (auto* child : children)
    {
      const auto* terrainNode = asTerrainNode(child);
      if (!terrainNode)
      {
        keep.push_back(child);
        continue;
      }
      auto reason = std::optional<std::string>{};
      if (!dynamic_cast<const LayerNode*>(parent))
      {
        reason = "a tile lives in a layer only";
      }
      else if (auto refusal = terrainEntityRefusal(terrainNode->entity()))
      {
        reason = std::move(refusal);
      }
      else
      {
        if (!ids)
        {
          ids.emplace();
          for (const auto& [id, node] : collectTerrainTiles(map.worldNode()))
          {
            ids->insert(id);
          }
        }
        if (!ids->insert(terrainNode->terrain().tileId()).second)
        {
          reason = "its tile position is taken";
        }
      }
      if (reason)
      {
        dropped.push_back(terrainNode->terrain().name() + " (" + *reason + ")");
        delete child;
      }
      else
      {
        keep.push_back(child);
      }
    }
    if (!keep.empty())
    {
      kept.insert({parent, std::move(keep)});
    }
  }
  if (dropped.empty())
  {
    return 0;
  }

  auto names = std::string{};
  for (size_t i = 0; i < dropped.size() && i < 4; ++i)
  {
    names += (i == 0 ? "" : ", ") + dropped[i];
  }
  map.logger().warn() << operation << " left out " << dropped.size()
                      << (dropped.size() == 1 ? " terrain tile: " : " terrain tiles: ")
                      << names << (dropped.size() > 4 ? ", ..." : "");
  nodes = std::move(kept);
  return dropped.size();
}

bool selectionHasTerrainTiles(const Map& map)
{
  // a tile at any depth of the selected nodes (Fable w2 F3; tiles live in layers only today)
  const auto holds = [](const auto& self, const Node* node) -> bool {
    return asTerrainNode(node)
           || ((dynamic_cast<const GroupNode*>(node) || dynamic_cast<const LayerNode*>(node))
               && std::ranges::any_of(
                 node->children(), [&](const Node* child) { return self(self, child); }));
  };
  return std::ranges::any_of(
    map.selection().nodes, [&](const Node* node) { return holds(holds, node); });
}

bool terrainDuplicateMayMove(Map& map)
{
  if (!selectionHasTerrainTiles(map))
  {
    return true;
  }
  map.logger().warn() << "Duplicate and move: terrain tiles are never duplicated, so nothing is "
                         "moved (the original tiles stay where they are)";
  return false;
}

vm::vec3d snapTerrainMove(const Grid& grid, const vm::vec3d& delta)
{
  return vm::vec3d{
    std::round(delta.x() / 1024.0) * 1024.0,
    std::round(delta.y() / 1024.0) * 1024.0,
    // a tile moves by whole units in Z (TC1), also on a grid below one unit (review Q5-F2)
    std::round(grid.snap(delta).z())};
}

bool Map::logTerrainRefusal(const std::string& message, const std::string& target)
{
  // keyed by the message (it names the tile) and the move's target (Fable w2 F6)
  auto key = message + '\n' + target;
  if (key == m_terrainRefusal)
  {
    return false;
  }
  m_terrainRefusal = std::move(key);
  logger().error() << message;
  return true;
}

void Map::clearTerrainRefusal()
{
  m_terrainRefusal.clear();
}

bool checkTerrainTransform(
  Map& map, const std::vector<Node*>& nodesToTransform, const vm::mat4x4d& transformation)
{
  auto moved = std::vector<const TerrainNode*>{};
  for (const auto* node : nodesToTransform)
  {
    if (const auto* terrainNode = asTerrainNode(node))
    {
      moved.push_back(terrainNode);
    }
  }
  if (moved.empty())
  {
    return true;
  }

  const auto target = fmt::format(
    "{} {} {} {} {} {} {} {} {} {} {} {}",
    transformation[0][0],
    transformation[0][1],
    transformation[0][2],
    transformation[1][0],
    transformation[1][1],
    transformation[1][2],
    transformation[2][0],
    transformation[2][1],
    transformation[2][2],
    transformation[3][0],
    transformation[3][1],
    transformation[3][2]);
  auto reason = std::string{};
  const auto delta = terrainTranslation(transformation, reason);
  if (!delta)
  {
    map.logTerrainRefusal("Cannot transform the selection: " + reason, target);
    return false;
  }

  auto movedIds = std::unordered_set<uint32_t>{};
  for (const auto* terrainNode : moved)
  {
    movedIds.insert(terrainNode->terrain().tileId());
  }

  const auto existing = collectTerrainTiles(map.worldNode());
  for (const auto* terrainNode : moved)
  {
    const auto& terrain = terrainNode->terrain();
    const auto tx = int32_t(terrain.tx()) + (*delta)[0];
    const auto ty = int32_t(terrain.ty()) + (*delta)[1];
    if (tx < -32768 || tx > 32767 || ty < -32768 || ty > 32767)
    {
      map.logTerrainRefusal(
        "Cannot move " + terrain.name() + ": the tile index leaves int16", target);
      return false;
    }
    const auto newId = Terrain::makeTileId(int16_t(tx), int16_t(ty));
    if (existing.contains(newId) && !movedIds.contains(newId))
    {
      map.logTerrainRefusal(
        "Cannot move " + terrain.name() + " onto " + Terrain::rowName(newId)
          + ": that tile exists",
        target);
      return false;
    }
  }
  map.clearTerrainRefusal();
  return true;
}

// ---- WP3.9: the budget ----------------------------------------------------------------------------------------------

namespace
{
namespace te = terrainedit;
namespace et = exact::terrain;
} // namespace

// P5's eight x8k maps (S1raw S1f8 S2raw S2f8 ARraw ARf8 AR1raw AR1f8; areas from P5/RESULTS.md section 1), F, C and
// T from TerrainAreaFeatures on the same rows; least squares by plans/single-map/2C/T/B/tools/fit_area_model.py.
// Residuals: aas48 -21.0 % .. +20.9 %, six types -26.0 % .. +19.0 % (largest on the authored-roughness maps, where
// the model over-predicts). T is 256 on every calibration map, so gamma is only an intercept: a flat or very small
// document can come out below zero, and the total is clamped at 0.
const TerrainAreaModel TerrainAreaModels[2] = {
  {"aas48", 5.166897, 2.521173, -92.556048},
  {"six types", 23.477554, 9.567800, -281.535869},
};

TerrainAreaFeatures terrainAreaFeatures(const Terrain& terrain)
{
  // the AAS compiler's floor test: minFloorCos 0.6999999881 (base/def/aas.def, both classes)
  constexpr auto minFloorCos = 0.6999999881f;
  const auto& tile = terrain.tile();
  const auto* origin = terrain.origin();
  auto keys = std::vector<std::pair<int64_t, exact::Plane>>{}; // (cell, key)
  auto cells = std::vector<int64_t>{};
  auto floorCaps = uint64_t(0);
  const auto cellOf = [](const int64_t x, const int64_t y) {
    const auto floorDiv = [](const int64_t v) { return v >= 0 ? v / 512 : -((-v + 511) / 512); };
    return (floorDiv(y) << 24) ^ (floorDiv(x) & 0xFFFFFF);
  };
  for (uint32_t c = 0; c < tile.numCols; ++c)
  {
    const auto& column = tile.cols[c];
    if (column.flags & et::COL_HOLE)
    {
      continue;
    }
    for (uint32_t t = 0; t < 2; ++t)
    {
      for (uint32_t s = column.first[t]; s < uint32_t(column.first[t]) + column.count[t]; ++s)
      {
        const auto& span = tile.spans[s];
        exact::Point p[3];
        auto cx = int64_t(0), cy = int64_t(0);
        for (uint32_t k = 0; k < 3; ++k)
        {
          const auto& sample = tile.samples[span.sample[k + 3]];
          p[k] = exact::Point{
            int64_t(origin[0]) + sample.x, int64_t(origin[1]) + sample.y, int64_t(origin[2]) + sample.z};
          cx += p[k].x;
          cy += p[k].y;
        }
        const auto cell = cellOf(cx / 3, cy / 3);
        cells.push_back(cell);
        auto key = exact::Plane{};
        auto orient = 0;
        if (
          exact::PlaneFromPoints(p[0], p[1], p[2], &key, &orient) == exact::OK
          && et::IsFloor(key, orient, minFloorCos))
        {
          keys.emplace_back(cell, key);
          ++floorCaps;
        }
      }
    }
  }
  const auto less = [](const auto& a, const auto& b) {
    return std::tie(a.first, a.second.a, a.second.b, a.second.c, a.second.d)
           < std::tie(b.first, b.second.a, b.second.b, b.second.c, b.second.d);
  };
  const auto same = [](const auto& a, const auto& b) {
    return a.first == b.first && a.second.a == b.second.a && a.second.b == b.second.b
           && a.second.c == b.second.c && a.second.d == b.second.d;
  };
  std::ranges::sort(keys, less);
  keys.erase(std::unique(keys.begin(), keys.end(), same), keys.end());
  std::ranges::sort(cells);
  cells.erase(std::unique(cells.begin(), cells.end()), cells.end());
  return TerrainAreaFeatures{keys.size(), cells.size(), floorCaps};
}

TerrainDocumentBudget::TerrainDocumentBudget()
  // review F6: the live count keeps no key list a tile; it counts a registered tile's keys
  // again from the image this budget holds for it (entry.terrain, replaced only after the live
  // count has read the old one)
  : m_budget{std::make_unique<te::LiveBudget>(
      [this](const uint32_t tileId) -> const et::Tile* {
        const auto it = m_tiles.find(tileId);
        return it != m_tiles.end() && it->second.terrain ? &it->second.terrain->tile()
                                                         : nullptr;
      })}
{
}

TerrainDocumentBudget::~TerrainDocumentBudget() = default;

void TerrainDocumentBudget::sync(WorldNode& worldNode)
{
  // a Remove that fails (allocation; Fable w2 F1) would leave a tile counted that this budget
  // no longer holds: start over from the document instead
  const auto startOver = [&]() {
    m_budget->Clear();
    m_tiles.clear();
    m_total = TerrainAreaFeatures{};
    m_refused = 0;
    sync(worldNode);
  };
  const auto current = collectTerrainTiles(worldNode);
  // many tiles leaving at once (an undo of a large generate): one fresh count of the tiles
  // that stay (the first sync's path: keys on the workers, one AddCounted) is cheaper than a
  // Remove, a recount and a merge into the overlay, for each tile that leaves (measured: 1.1 s
  // for 4,096 tiles leaving, against 0.16 s for counting 4,096 tiles afresh)
  auto leaving = size_t(0);
  for (const auto& [id, entry] : m_tiles)
  {
    leaving += current.contains(id) ? 0 : 1;
  }
  if (leaving >= 32 && leaving * 4 > current.size())
  {
    m_budget->Clear();
    m_tiles.clear();
    m_total = TerrainAreaFeatures{};
    m_refused = 0;
  }
  for (auto it = m_tiles.begin(); it != m_tiles.end();)
  {
    if (!current.contains(it->first))
    {
      // the live count reads the old image through the entry: remove it before erasing
      if (m_budget->Contains(it->first) && !m_budget->Remove(it->first))
      {
        startOver();
        return;
      }
      m_total.floorKeys -= it->second.features.floorKeys;
      m_total.cells -= it->second.features.cells;
      m_total.floorCaps -= it->second.features.floorCaps;
      if (it->second.refused)
      {
        --m_refused;
      }
      it = m_tiles.erase(it);
    }
    else
    {
      ++it;
    }
  }

  // the changed tiles' keys and features, counted on worker threads (immutable terrains)
  struct Change
  {
    uint32_t id = 0;
    std::shared_ptr<const Terrain> terrain;
    te::CountedKeys keys;
    exact::Status status = exact::OK;
    TerrainAreaFeatures features;
  };
  auto changes = std::vector<Change>{};
  for (const auto& [id, node] : current)
  {
    const auto& terrain = node->entity().terrain();
    const auto it = m_tiles.find(id);
    if (it == m_tiles.end() || it->second.terrain != terrain)
    {
      auto change = Change{};
      change.id = id;
      change.terrain = terrain;
      changes.push_back(std::move(change));
    }
  }
  if (changes.empty())
  {
    return;
  }
  const auto count = [](Change& change) {
    change.status = te::TileCountedKeys(change.terrain->tile(), &change.keys);
    change.features = terrainAreaFeatures(*change.terrain);
  };
  const auto workers = std::min<size_t>(
    changes.size(), std::max<size_t>(1, std::thread::hardware_concurrency()));
  if (workers <= 1)
  {
    for (auto& change : changes)
    {
      count(change);
    }
  }
  else
  {
    auto next = std::atomic<size_t>{0};
    auto threads = std::vector<std::thread>{};
    threads.reserve(workers);
    for (size_t w = 0; w < workers; ++w)
    {
      threads.emplace_back([&]() {
        for (auto i = next++; i < changes.size(); i = next++)
        {
          count(changes[i]);
        }
      });
    }
    for (auto& thread : threads)
    {
      thread.join();
    }
  }

  const auto account = [&](Entry& entry, Change& change, const bool refused) {
    m_total.floorKeys += change.features.floorKeys - entry.features.floorKeys;
    m_total.cells += change.features.cells - entry.features.cells;
    m_total.floorCaps += change.features.floorCaps - entry.features.floorCaps;
    entry.features = change.features;
    entry.terrain = std::move(change.terrain);
    // a refused tile stays counted until its terrain changes or it leaves (review Q-F4)
    if (entry.refused)
    {
      --m_refused;
    }
    entry.refused = refused;
    if (refused)
    {
      ++m_refused;
    }
  };

  if (m_tiles.empty() && m_budget->NumTiles() == 0)
  {
    // the first sync of a document: every tile into the live count at once
    auto added = std::vector<std::pair<uint32_t, te::CountedKeys>>{};
    added.reserve(changes.size());
    for (auto& change : changes)
    {
      const auto refused = change.status != exact::OK;
      if (!refused)
      {
        added.emplace_back(change.id, std::move(change.keys));
      }
      account(m_tiles[change.id], change, refused);
    }
    if (m_budget->AddCounted(std::move(added)) != exact::OK)
    {
      // out of memory: nothing is counted, so every tile counts as refused
      m_budget->Clear();
      for (auto& [id, entry] : m_tiles)
      {
        if (!entry.refused)
        {
          entry.refused = true;
          ++m_refused;
        }
      }
    }
    return;
  }

  for (auto& change : changes)
  {
    auto& entry = m_tiles[change.id];
    // the live count reads the tile's old image through the entry: account for it after
    const auto refused =
      change.status != exact::OK
      || m_budget->ReplaceCounted(change.id, std::move(change.keys)) != exact::OK;
    if (refused && m_budget->Contains(change.id) && !m_budget->Remove(change.id))
    {
      startOver();
      return;
    }
    account(entry, change, refused);
  }
}

const terrainedit::LiveBudget& TerrainDocumentBudget::liveBudget() const
{
  return *m_budget;
}

size_t TerrainDocumentBudget::tiles() const
{
  return m_tiles.size();
}

size_t TerrainDocumentBudget::uniquePlanes() const
{
  return m_budget->UniquePlanes();
}

size_t TerrainDocumentBudget::refusedTiles() const
{
  return m_refused;
}

size_t TerrainDocumentBudget::memoryBytes() const
{
  return m_budget->MemoryBytes() + m_tiles.size() * (sizeof(uint32_t) + sizeof(Entry) + 32);
}

const TerrainAreaFeatures& TerrainDocumentBudget::features() const
{
  return m_total;
}

double TerrainDocumentBudget::modelledAreas(const TerrainAreaModel& model) const
{
  return std::max(
    0.0,
    model.alpha * double(m_total.floorKeys) + model.beta * double(m_total.floorCaps)
      + model.gamma * double(m_total.cells));
}

TerrainDocumentBudget& Map::terrainBudget()
{
  if (!m_terrainBudget)
  {
    m_terrainBudget = std::make_unique<TerrainDocumentBudget>();
  }
  return *m_terrainBudget;
}

std::string describeTerrain(Map& map)
{
  auto& budget = map.terrainBudget();
  budget.sync(map.worldNode());
  if (budget.tiles() == 0)
  {
    return {};
  }
  return fmt::format(
    "terrain: {} tiles, {} unique planes, ~{:.0f} aas48 / ~{:.0f} areas over six types (model)",
    budget.tiles(),
    budget.uniquePlanes(),
    budget.modelledAreas(TerrainAreaModels[0]),
    budget.modelledAreas(TerrainAreaModels[1]));
}

size_t reportTerrainAfterSave(Map& map)
{
  const auto tiles = collectTerrainTiles(map.worldNode());
  if (tiles.empty())
  {
    return 0;
  }

  auto views = std::vector<et::Tile>{};
  views.reserve(tiles.size());
  for (const auto& [id, node] : tiles)
  {
    views.push_back(node->terrain().tile());
  }
  const auto n = uint32_t(views.size());
  auto cap = uint32_t(8);
  while (cap < 8 * n)
  {
    cap *= 2;
  }
  auto table = std::vector<uint32_t>(cap);
  auto index = et::TileIndex{};
  auto diagnostics = size_t(0);
  auto first = std::vector<std::string>{};
  if (et::BuildTileIndex(views.data(), n, table.data(), cap, &index) != exact::OK)
  {
    map.logger().warn() << "Terrain: the tile index refused the document's tiles";
    return 1;
  }

  using TileDiags = std::pair<size_t, std::vector<et::Diag>>;
  auto tasks = std::vector<std::function<TileDiags()>>{};
  tasks.reserve(n);
  for (uint32_t i = 0; i < n; ++i)
  {
    tasks.emplace_back([&, i]() {
      auto diags = std::vector<et::Diag>(8);
      const auto count =
        et::ValidateTile(views.data(), n, index, i, diags.data(), uint32_t(diags.size()));
      diags.resize(std::min<size_t>(count, diags.size()));
      return TileDiags{size_t(count), std::move(diags)};
    });
  }
  for (const auto& [count, diags] : map.taskManager().run_tasks_and_wait(std::move(tasks)))
  {
    diagnostics += count;
    for (const auto& d : diags)
    {
      if (first.size() < 8)
      {
        first.push_back(fmt::format(
          "{} {} span {} sample {} stroke {}",
          Terrain::rowName(d.tileId),
          et::DiagWord(d.code),
          d.spanId,
          d.sampleId,
          d.generation));
      }
    }
  }

  map.logger().info() << "Saved " << describeTerrain(map) << ", " << diagnostics
                      << " Validate diagnostics";
  for (const auto& line : first)
  {
    map.logger().warn() << "Terrain: " << line;
  }
  return diagnostics;
}

// ---- WP3.5: strokes -------------------------------------------------------------------------------------------------

uint32_t Map::nextTerrainStrokeId()
{
  if (m_terrainStrokeHighWater == 0)
  {
    auto highWater = uint32_t(0);
    for (const auto& [id, node] : collectTerrainTiles(worldNode()))
    {
      highWater = std::max(highWater, node->terrain().maxGeneration());
    }
    m_terrainStrokeHighWater = highWater;
  }
  return ++m_terrainStrokeHighWater;
}

namespace
{
namespace te = terrainedit;
namespace et = exact::terrain;

TerrainStrokeResult refused(std::string message)
{
  return TerrainStrokeResult{te::REFUSED, std::move(message), 0};
}

std::string firstWord(const te::KOut& k)
{
  return k.diags.empty() ? std::string{} : std::string{te::CodeWord(k.diags.front().code)};
}

/** The tile as the core's edit form, its id counters at the tile's high-water marks (review m6). */
bool unpack(const Terrain& terrain, te::ETile& out)
{
  if (te::Unpack(terrain.tile(), &out) != exact::OK)
  {
    return false;
  }
  out.nextSpanId = std::max(out.nextSpanId, terrain.spanHighWater() + 1);
  out.nextSampleId = std::max(out.nextSampleId, terrain.sampleHighWater() + 1);
  return true;
}

/** Review F5: a tile the user cannot see or edit, which a stroke never changes. */
bool frozenTile(const Map& map, const TerrainNode& node)
{
  return !map.editorContext().visible(node) || !map.editorContext().editable(node);
}

/**
 * Review F5: every sample of a frozen tile's edit copy pinned. The core treats a class with a
 * pinned member as fixed (ZApply keeps its height, AutoFit its point), so the border the tile
 * shares with an edited one stays where it is.
 */
void pinAll(te::ETile& tile)
{
  for (auto& list : tile.vert)
  {
    for (auto& sample : list)
    {
      sample.flags |= et::SAMPLE_PINNED;
    }
  }
}

/** Whether two edit images hold the same records (the id counters aside). */
bool sameRecords(const te::ETile& a, const te::ETile& b)
{
  const auto sameSample = [](const te::ESample& x, const te::ESample& y) {
    return std::tie(x.id, x.gen, x.x, x.y, x.z, x.blend, x.flags)
           == std::tie(y.id, y.gen, y.x, y.y, y.z, y.blend, y.flags);
  };
  const auto sameSpan = [](const te::ESpan& x, const te::ESpan& y) {
    return std::tie(x.id, x.gen, x.flags, x.lotag, x.hitag)
             == std::tie(y.id, y.gen, y.flags, y.lotag, y.hitag)
           && std::ranges::equal(x.smp, y.smp) && std::ranges::equal(x.mat, y.mat);
  };
  return a.tileId == b.tileId && std::ranges::equal(a.origin, b.origin) && a.step == b.step
         && a.N == b.N && a.mats == b.mats && a.diag == b.diag && a.colFlags == b.colFlags
         && a.colGen == b.colGen
         && std::ranges::equal(
           a.tri,
           b.tri,
           [&](const auto& l, const auto& r) { return std::ranges::equal(l, r, sameSpan); })
         && std::ranges::equal(a.vert, b.vert, [&](const auto& l, const auto& r) {
              return std::ranges::equal(l, r, sameSample);
            });
}

/**
 * Seam blends (Fable w2 F6, builder A): no rule makes two tiles' samples at one vertex carry one
 * blend, and a sample T7 makes (a stamp's split) takes its cap's blend or 0. A sample the edit
 * made (an id the tile did not have) in a coincidence class takes the blend of the class's first
 * member the tile had, or, in a class made whole by the edit, of its first member. Only edits
 * that allocate sample ids pay for the class build.
 */
void unifyMadeSampleBlends(const std::vector<te::ETile>& before, std::vector<te::ETile>& after)
{
  if (!std::ranges::any_of(std::views::iota(size_t(0), after.size()), [&](const size_t i) {
        return after[i].nextSampleId > before[i].nextSampleId;
      }))
  {
    return;
  }
  auto set = te::EditSet{};
  for (auto& tile : after)
  {
    set.tiles.push_back(&tile);
  }
  auto classes = te::Classes{};
  te::BuildClasses(set, &classes);
  for (uint32_t k = 0; k < te::NumClasses(classes); ++k)
  {
    const te::ESample* reference = nullptr;
    auto made = std::vector<te::ESample*>{};
    for (auto m = classes.first[k]; m < classes.first[k + 1]; ++m)
    {
      const auto& member = classes.members[m];
      uint32_t vertex = 0, pos = 0;
      if (!te::FindSample(after[member.tile], member.sampleId, &vertex, &pos))
      {
        continue;
      }
      auto& sample = after[member.tile].vert[vertex][pos];
      uint32_t v = 0, p = 0;
      if (te::FindSample(before[member.tile], member.sampleId, &v, &p))
      {
        reference = reference ? reference : &sample;
      }
      else
      {
        made.push_back(&sample);
      }
    }
    if (!reference && !made.empty())
    {
      reference = made.front();
    }
    for (auto* sample : made)
    {
      sample->blend = reference->blend;
    }
  }
}

/**
 * The gate, stamp and pack of one edit: the changed tiles' new terrains, or nothing with the
 * refusal's word.
 */
double msSince(const std::chrono::steady_clock::time_point start)
{
  return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start)
    .count();
}

std::optional<std::vector<std::shared_ptr<const Terrain>>> finishEdit(
  const std::vector<te::ETile>& before,
  std::vector<te::ETile>& after,
  const std::vector<TerrainNode*>& nodes,
  const uint32_t strokeId,
  std::string& message,
  double* gateMs = nullptr,
  double* packMs = nullptr,
  const bool gate = true)
{
  unifyMadeSampleBlends(before, after);
  auto clock = std::chrono::steady_clock::now();
  if (gate)
  {
    // the stroke gate on the changed tiles and their rings (te::FreshDiags, round 1b): exactly
    // the whole set's NewDiags, at the changed region's cost
    auto in = te::EditSet{}, out = te::EditSet{};
    auto changed = std::vector<bool>(before.size());
    for (size_t i = 0; i < before.size(); ++i)
    {
      in.tiles.push_back(const_cast<te::ETile*>(&before[i]));
      out.tiles.push_back(&after[i]);
      changed[i] = !sameRecords(before[i], after[i])
                   || before[i].nextSpanId != after[i].nextSpanId
                   || before[i].nextSampleId != after[i].nextSampleId;
    }
    auto fresh = std::vector<et::Diag>{};
    if (te::FreshDiags(in, out, changed, &fresh) == UINT32_MAX)
    {
      message = "capacity";
      return std::nullopt;
    }
    if (gateMs)
    {
      *gateMs += msSince(clock);
      clock = std::chrono::steady_clock::now();
    }
    if (!fresh.empty())
    {
      message = te::CodeWord(fresh.front().code);
      return std::nullopt;
    }
  }

  auto result = std::vector<std::shared_ptr<const Terrain>>(before.size());
  for (size_t i = 0; i < before.size(); ++i)
  {
    // review F6: a tile the kernel left as it was is neither stamped nor packed (Stamp marks
    // changed records only, and a canonical tile packs to its own arrays)
    if (sameRecords(before[i], after[i]))
    {
      continue;
    }
    te::Stamp(before[i], &after[i], strokeId);
    auto packed = te::Packed{};
    if (te::Pack(after[i], &packed) != exact::OK)
    {
      message = "canonical";
      return std::nullopt;
    }
    const auto& old = nodes[i]->terrain();
    auto terrain = std::make_shared<const Terrain>(
      old.tileId(),
      old.origin(),
      old.step(),
      std::move(packed.cols),
      std::move(packed.spans),
      std::move(packed.samples),
      std::move(packed.mats),
      std::max(old.spanHighWater(), after[i].nextSpanId - 1),
      std::max(old.sampleHighWater(), after[i].nextSampleId - 1));
    if (!terrain->sameContent(old))
    {
      result[i] = std::move(terrain);
    }
  }
  if (packMs)
  {
    *packMs += msSince(clock);
  }
  return result;
}

/** LF3: a path's tiles: those its stamp's columns can touch plus a one-tile ring,
 * ascending tileId. */
struct PathGather
{
  std::vector<TerrainNode*> nodes;
  uint16_t step = 0;
  size_t first = 0; // the tile under the first point, an index into nodes
  te::PathGeometry geometry;
  std::string refused;
};

PathGather gatherPath(
  const std::unordered_map<uint32_t, TerrainNode*>& tiles, const TerrainPathDab& path)
{
  auto result = PathGather{};
  const auto tileOf = [&](const vm::vec3d& p) -> TerrainNode* {
    const auto tx = std::floor(p.x() / 1024.0), ty = std::floor(p.y() / 1024.0);
    if (!(tx >= -32768.0 && tx <= 32767.0 && ty >= -32768.0 && ty <= 32767.0))
    {
      return nullptr;
    }
    const auto it = tiles.find(Terrain::makeTileId(int16_t(tx), int16_t(ty)));
    return it != tiles.end() ? it->second : nullptr;
  };
  // the lattice step: the first point's tile's, else the first tile under a point (I8:
  // tiles that share an edge share a step)
  auto* start = path.points.empty() ? nullptr : tileOf(path.points.front());
  for (size_t i = 1; !start && i < path.points.size(); ++i)
  {
    start = tileOf(path.points[i]);
  }
  if (!start)
  {
    result.refused = "no terrain under the points";
    return result;
  }
  result.step = start->terrain().step();
  auto points = std::vector<te::PathPoint>{};
  for (const auto& p : path.points)
  {
    points.push_back(te::PathPoint{p.x(), p.y(), p.z()});
  }
  if (!te::BuildPathGeometry(points, path.settings, result.step, &result.geometry))
  {
    result.refused = result.geometry.refused;
    return result;
  }
  auto spots = std::vector<std::pair<int32_t, int32_t>>{};
  te::PathTiles(result.geometry, &spots);
  auto ids = std::unordered_set<uint32_t>{};
  for (const auto& [tx, ty] : spots)
  {
    for (auto dy = -1; dy <= 1; ++dy)
    {
      for (auto dx = -1; dx <= 1; ++dx)
      {
        if (tx + dx < -32768 || tx + dx > 32767 || ty + dy < -32768 || ty + dy > 32767)
        {
          continue;
        }
        const auto id = Terrain::makeTileId(int16_t(tx + dx), int16_t(ty + dy));
        if (tiles.contains(id))
        {
          ids.insert(id);
        }
      }
    }
  }
  ids.insert(start->terrain().tileId());
  for (const auto id : ids)
  {
    auto* node = tiles.at(id);
    if (node->terrain().step() != result.step)
    {
      // a stamp is one lattice: its keys would land on wrong vertices of another step's
      // tile
      result.refused = "steps: the path reaches step-"
                       + std::to_string(node->terrain().step()) + " tile "
                       + node->terrain().name();
      return result;
    }
    result.nodes.push_back(node);
  }
  std::ranges::sort(result.nodes, [](const auto* a, const auto* b) {
    return a->terrain().tileId() < b->terrain().tileId();
  });
  if (result.nodes.size() > 65535)
  {
    result.refused = "range";
    return result;
  }
  result.first = size_t(std::ranges::find(result.nodes, start) - result.nodes.begin());
  return result;
}

} // namespace

TerrainStroke::TerrainStroke(Map& map, std::string name)
  : m_map{map}
  , m_strokeId{map.nextTerrainStrokeId()}
  , m_tiles{collectTerrainTiles(map.worldNode())}
{
  // the document's count from before the stroke: AutoFit's admission reads the untouched tiles
  // from it (its stale images of touched tiles are overridden by the EditSet's)
  m_map.terrainBudget().sync(m_map.worldNode());
  m_map.startTransaction(std::move(name), TransactionScope::LongRunning);
}

TerrainStroke::~TerrainStroke()
{
  if (m_open)
  {
    cancel();
  }
}

uint32_t TerrainStroke::strokeId() const
{
  return m_strokeId;
}

bool TerrainStroke::open() const
{
  return m_open;
}

TerrainStrokeResult TerrainStroke::dab(const TerrainDab& dab)
{
  m_dabStats = TerrainDabStats{};
  auto clock = std::chrono::steady_clock::now();
  const auto lap = [&](double& slot) {
    slot += msSince(clock);
    clock = std::chrono::steady_clock::now();
  };
  if (!m_open || dab.radius < 1 || dab.radius > 65536 || dab.role > 1)
  {
    return refused("range");
  }
  const auto picked = m_tiles.find(dab.tileId);
  if (picked == m_tiles.end())
  {
    return refused("range");
  }
  if (frozenTile(m_map, *picked->second))
  {
    return refused("locked " + picked->second->terrain().name());
  }

  // the EditSet: the tiles under the dab and a one-tile ring (SC3.4), ascending tileId
  const auto lo = [](const double v) { return int32_t(std::floor(v / 1024.0)) - 1; };
  const auto hi = [](const double v) { return int32_t(std::floor(v / 1024.0)) + 1; };
  const auto r = double(dab.radius);
  auto nodes = std::vector<TerrainNode*>{};
  for (auto ty = lo(dab.center.y() - r); ty <= hi(dab.center.y() + r); ++ty)
  {
    for (auto tx = lo(dab.center.x() - r); tx <= hi(dab.center.x() + r); ++tx)
    {
      if (tx < -32768 || tx > 32767 || ty < -32768 || ty > 32767)
      {
        continue;
      }
      if (const auto it = m_tiles.find(Terrain::makeTileId(int16_t(tx), int16_t(ty)));
          it != m_tiles.end())
      {
        nodes.push_back(it->second);
      }
    }
  }
  if (std::ranges::find(nodes, picked->second) == nodes.end())
  {
    nodes.push_back(picked->second);
  }
  std::ranges::sort(nodes, [](const auto* a, const auto* b) {
    return a->terrain().tileId() < b->terrain().tileId();
  });
  if (nodes.size() > 65535)
  {
    return refused("range");
  }
  m_dabStats.tiles = nodes.size();
  lap(m_dabStats.gather);

  // review F5: locked and hidden tiles are never changed. Such a tile stays in the EditSet, so
  // the core sees the border it shares, with every sample pinned in its edit copy: a class with
  // a member there keeps its height, so that border stays sealed. A kernel that changes the tile
  // anyway (paint, a stamp, the fit brush) is refused.
  auto before = std::vector<te::ETile>(nodes.size());
  auto frozen = std::vector<std::optional<te::ETile>>(nodes.size());
  for (size_t i = 0; i < nodes.size(); ++i)
  {
    if (!unpack(nodes[i]->terrain(), before[i]))
    {
      return refused("canonical");
    }
    if (frozenTile(m_map, *nodes[i]))
    {
      frozen[i] = before[i];
      pinAll(before[i]);
    }
  }
  auto after = before;
  lap(m_dabStats.unpack);
  auto set = te::EditSet{};
  auto pickIndex = uint16_t(0);
  for (size_t i = 0; i < after.size(); ++i)
  {
    set.tiles.push_back(&after[i]);
    if (nodes[i] == picked->second)
    {
      pickIndex = uint16_t(i);
    }
  }

  const auto pick = te::Pick{pickIndex, dab.spanId, uint8_t(dab.role == 1 ? 1 : 0)};
  const auto kernelDab = te::Dab{
    int64_t(std::llround(dab.center.x() * 16.0)),
    int64_t(std::llround(dab.center.y() * 16.0)),
    dab.radius,
    dab.falloff};

  auto k = te::KOut{};
  switch (dab.kind)
  {
  case TerrainDabKind::Raise:
    k = te::RaiseLower(set, pick, kernelDab, dab.amount);
    break;
  case TerrainDabKind::Lower:
    k = te::RaiseLower(set, pick, kernelDab, -dab.amount);
    break;
  case TerrainDabKind::Smooth:
    k = te::Smooth(set, pick, kernelDab, uint32_t(std::max(dab.amount, 0)));
    break;
  case TerrainDabKind::Paint:
    k = te::Paint(
      set,
      pick,
      kernelDab,
      dab.roleMask,
      dab.material.empty() ? nullptr : dab.material.c_str(),
      int16_t(std::clamp(dab.amount, -255, 255)));
    break;
  case TerrainDabKind::Add:
  case TerrainDabKind::Carve: {
    // the stamp's columns on the world lattice (every tile of the EditSet has the picked tile's
    // step, I8): a box or an ellipsoid of the dab's radius and half height around the point
    const auto step = double(picked->second->terrain().step());
    auto cols = std::vector<te::StampCol>{};
    const auto i0 = int32_t(std::floor((dab.center.x() - r) / step));
    const auto i1 = int32_t(std::ceil((dab.center.x() + r) / step));
    const auto j0 = int32_t(std::floor((dab.center.y() - r) / step));
    const auto j1 = int32_t(std::ceil((dab.center.y() + r) / step));
    for (auto j = j0; j <= j1; ++j)
    {
      for (auto i = i0; i <= i1; ++i)
      {
        const auto dx = double(i) * step - dab.center.x(), dy = double(j) * step - dab.center.y();
        const auto q = (dx * dx + dy * dy) / (r * r);
        if (q > 1.0)
        {
          continue;
        }
        const auto half = dab.box ? double(dab.height) : double(dab.height) * std::sqrt(1.0 - q);
        cols.push_back(te::StampCol{
          i,
          j,
          int32_t(std::lround(dab.centerZ - half)),
          int32_t(std::lround(dab.centerZ + half))});
      }
    }
    if (dab.kind == TerrainDabKind::Add)
    {
      const auto& mats = picked->second->terrain().materials();
      const auto& material =
        dab.material.empty() ? (mats.empty() ? std::string{} : mats.front()) : dab.material;
      const char* const names[3] = {material.c_str(), material.c_str(), material.c_str()};
      k = te::Add(set, cols.data(), uint32_t(cols.size()), names, m_strokeId);
    }
    else
    {
      k = te::Carve(set, cols.data(), uint32_t(cols.size()), m_strokeId);
    }
    break;
  }
  case TerrainDabKind::Fit: {
    // the fit brush: AutoFit (M3.4) on the classes under the dab at tau = amount
    auto classes = te::Classes{};
    te::BuildClasses(set, &classes);
    auto dirty = std::vector<uint32_t>{};
    for (uint32_t c = 0; c < te::NumClasses(classes); ++c)
    {
      const auto& member = classes.members[classes.first[c]];
      uint32_t vertex = 0, pos = 0;
      const auto& tile = *set.tiles[member.tile];
      if (te::FindSample(tile, member.sampleId, &vertex, &pos))
      {
        const auto& sample = tile.vert[vertex][pos];
        const auto x16 = 16 * (int64_t(tile.origin[0]) + sample.x);
        const auto y16 = 16 * (int64_t(tile.origin[1]) + sample.y);
        if (te::DabWeight(kernelDab, x16, y16) > 0)
        {
          dirty.push_back(c);
        }
      }
    }
    auto fitOut = te::FitOut{};
    k = te::AutoFit(
      set,
      dirty.data(),
      uint32_t(dirty.size()),
      std::clamp(dab.amount, 0, 255),
      &fitOut,
      &m_map.terrainBudget().liveBudget());
    break;
  }
  }
  lap(m_dabStats.kernel);
  if (k.outcome == te::REFUSED)
  {
    const auto tile = k.diags.empty() ? size_t(UINT16_MAX) : size_t(k.diags.front().tile);
    return refused(
      tile < nodes.size() && frozen[tile] ? "locked " + nodes[tile]->terrain().name()
                                          : firstWord(k));
  }
  for (size_t i = 0; i < nodes.size(); ++i)
  {
    if (frozen[i])
    {
      if (!sameRecords(before[i], after[i]))
      {
        return refused("locked " + nodes[i]->terrain().name());
      }
      before[i] = after[i] = *frozen[i];
    }
  }

  auto message = std::string{};
  clock = std::chrono::steady_clock::now();
  auto terrains = finishEdit(
    before, after, nodes, m_strokeId, message, &m_dabStats.gate, &m_dabStats.pack);
  clock = std::chrono::steady_clock::now();
  if (!terrains)
  {
    return refused(message);
  }

  auto swap = std::vector<std::pair<Node*, NodeContents>>{};
  for (size_t i = 0; i < nodes.size(); ++i)
  {
    if (auto& terrain = (*terrains)[i])
    {
      m_before.try_emplace(nodes[i]->terrain().tileId(), nodes[i]->entity().terrain());
      swap.emplace_back(nodes[i], NodeContents{makeTerrainEntity(nodes[i]->entity(), terrain)});
    }
  }
  if (!m_started)
  {
    m_started = true;
    m_startTile = dab.tileId;
  }

  auto result = TerrainStrokeResult{k.outcome, firstWord(k), swap.size()};
  m_dabStats.changed = swap.size();
  if (!swap.empty()
      && !m_map.executeAndStore(std::make_unique<TerrainStrokeCommand>(
        "Sculpt Terrain", std::move(swap), m_strokeId)))
  {
    return refused("command");
  }
  lap(m_dabStats.command);
  return result;
}

TerrainStrokeResult TerrainStroke::path(
  const TerrainPathDab& path, te::PathReadout* readout)
{
  m_dabStats = TerrainDabStats{};
  auto clock = std::chrono::steady_clock::now();
  const auto lap = [&](double& slot) {
    slot += msSince(clock);
    clock = std::chrono::steady_clock::now();
  };
  if (readout)
  {
    *readout = te::PathReadout{};
  }
  if (!m_open)
  {
    if (readout)
    {
      readout->why = "closed"; // fix round 1 (F5): the readout says why, as the result does
    }
    return refused("closed");
  }
  auto gathered = gatherPath(m_tiles, path);
  if (!gathered.refused.empty())
  {
    if (readout)
    {
      readout->why = gathered.refused;
    }
    return refused(gathered.refused);
  }
  const auto& nodes = gathered.nodes;
  m_dabStats.tiles = nodes.size();
  lap(m_dabStats.gather);

  // review F5, as in a dab: a locked or hidden tile stays in the EditSet with every
  // sample pinned, and an apply that would change it anyway is refused
  auto before = std::vector<te::ETile>(nodes.size());
  auto frozen = std::vector<std::optional<te::ETile>>(nodes.size());
  for (size_t i = 0; i < nodes.size(); ++i)
  {
    if (!unpack(nodes[i]->terrain(), before[i]))
    {
      if (readout)
      {
        readout->why = "canonical";
      }
      return refused("canonical");
    }
    if (frozenTile(m_map, *nodes[i]))
    {
      frozen[i] = before[i];
      pinAll(before[i]);
    }
  }
  auto after = before;
  lap(m_dabStats.unpack);
  auto set = te::EditSet{};
  for (auto& tile : after)
  {
    set.tiles.push_back(&tile);
  }

  // the stamp against the set's surface; the readout's refusals (grade, spans, nothing
  // below the ground) stop the apply before any kernel runs
  auto stamp = te::PathStamp{};
  te::BuildPathStamp(
    gathered.geometry, path.settings, te::PathSurface{set, gathered.step}, &stamp);
  if (readout)
  {
    *readout = stamp.readout;
  }
  if (stamp.readout.verdict == te::PATH_REFUSED)
  {
    return refused(stamp.readout.why);
  }
  auto k = te::Carve(set, stamp.cut.data(), uint32_t(stamp.cut.size()), m_strokeId);
  if (k.outcome != te::REFUSED && !stamp.fill.empty())
  {
    // a ramp's fill, on the cut's result
    const auto& mats = nodes[gathered.first]->terrain().materials();
    const auto& material = path.material.empty()
                             ? (mats.empty() ? std::string{} : mats.front())
                             : path.material;
    const char* const names[3] = {material.c_str(), material.c_str(), material.c_str()};
    auto fill =
      te::Add(set, stamp.fill.data(), uint32_t(stamp.fill.size()), names, m_strokeId);
    if (fill.outcome == te::REFUSED)
    {
      k = std::move(fill);
    }
    else
    {
      k.outcome = std::max(k.outcome, fill.outcome);
      k.changed += fill.changed;
      k.diags.insert(k.diags.end(), fill.diags.begin(), fill.diags.end());
    }
  }
  lap(m_dabStats.kernel);
  if (k.outcome == te::REFUSED)
  {
    const auto tile = k.diags.empty() ? size_t(UINT16_MAX) : size_t(k.diags.front().tile);
    return refused(
      tile < nodes.size() && frozen[tile] ? "locked " + nodes[tile]->terrain().name()
                                          : firstWord(k));
  }
  for (size_t i = 0; i < nodes.size(); ++i)
  {
    if (frozen[i])
    {
      if (!sameRecords(before[i], after[i]))
      {
        return refused("locked " + nodes[i]->terrain().name());
      }
      before[i] = after[i] = *frozen[i];
    }
    // the first design's cap: at most three spans a triangle where the path added one
    // (the kernels allow sixteen)
    for (size_t t = 0; t < after[i].tri.size(); ++t)
    {
      if (
        after[i].tri[t].size() > te::PATH_MAX_SPANS
        && after[i].tri[t].size() > before[i].tri[t].size())
      {
        return refused("spans");
      }
    }
  }

  auto message = std::string{};
  clock = std::chrono::steady_clock::now();
  auto terrains = finishEdit(
    before, after, nodes, m_strokeId, message, &m_dabStats.gate, &m_dabStats.pack);
  clock = std::chrono::steady_clock::now();
  if (!terrains)
  {
    return refused(message);
  }

  auto swap = std::vector<std::pair<Node*, NodeContents>>{};
  for (size_t i = 0; i < nodes.size(); ++i)
  {
    if (auto& terrain = (*terrains)[i])
    {
      m_before.try_emplace(nodes[i]->terrain().tileId(), nodes[i]->entity().terrain());
      swap.emplace_back(
        nodes[i], NodeContents{makeTerrainEntity(nodes[i]->entity(), terrain)});
    }
  }
  if (!m_started)
  {
    m_started = true;
    m_startTile = nodes[gathered.first]->terrain().tileId();
  }

  auto result = TerrainStrokeResult{k.outcome, firstWord(k), swap.size()};
  m_dabStats.changed = swap.size();
  if (
    !swap.empty()
    && !m_map.executeAndStore(std::make_unique<TerrainStrokeCommand>(
      "Terrain Path", std::move(swap), m_strokeId)))
  {
    return refused("command");
  }
  lap(m_dabStats.command);
  return result;
}

te::PathReadout terrainPathReadout(Map& map, const TerrainPathDab& path)
{
  auto result = te::PathReadout{};
  const auto gathered = gatherPath(collectTerrainTiles(map.worldNode()), path);
  if (!gathered.refused.empty())
  {
    result.why = gathered.refused;
    return result;
  }
  auto images = std::vector<te::ETile>(gathered.nodes.size());
  auto set = te::EditSet{};
  for (size_t i = 0; i < gathered.nodes.size(); ++i)
  {
    if (!unpack(gathered.nodes[i]->terrain(), images[i]))
    {
      result.why = "canonical";
      return result;
    }
    set.tiles.push_back(&images[i]);
  }
  auto stamp = te::PathStamp{};
  te::BuildPathStamp(
    gathered.geometry, path.settings, te::PathSurface{set, gathered.step}, &stamp);
  return stamp.readout;
}

TerrainStrokeResult TerrainStroke::commit(const bool fit)
{
  if (!m_open)
  {
    return refused("closed");
  }
  auto result = TerrainStrokeResult{te::EXACT, {}, 0};
  m_commitStats = TerrainCommitStats{};
  auto clock = std::chrono::steady_clock::now();
  const auto lap = [&](double& slot) {
    slot += msSince(clock);
    clock = std::chrono::steady_clock::now();
  };

  // SC3.7: AutoFit on commit, on the classes the stroke moved plus one ring, at the start
  // tile's terrain_fit; Shift on release (fit false) skips it
  const auto start = m_tiles.find(m_startTile);
  const auto tau = start != m_tiles.end()
                     ? parseTerrainFit(start->second->entity().property(Terrain::FitKey))
                     : -1;
  if (fit && m_started && tau >= 0 && !m_before.empty())
  {
    // the fit's EditSet: the tiles holding a sample the stroke moved, plus every tile within
    // three lattice steps of one, not every touched tile with all eight neighbours. AutoFit
    // dissolves the caps touching a dirty sample and one edge ring, which two steps hold; the
    // third step is insurance (Fable's review of wave 1): a kept cap with a dissolved cap's key
    // one step beyond the ring is still in the set
    const auto byTileId = [](const auto* a, const auto* b) {
      return a->terrain().tileId() < b->terrain().tileId();
    };
    auto touched = std::vector<TerrainNode*>{};
    for (const auto& [id, terrain] : m_before)
    {
      if (const auto it = m_tiles.find(id); it != m_tiles.end())
      {
        touched.push_back(it->second);
      }
    }
    std::ranges::sort(touched, byTileId);
    auto touchedStart = std::vector<te::ETile>(touched.size());
    auto touchedNow = std::vector<te::ETile>(touched.size());
    auto nodes = std::vector<TerrainNode*>{};
    auto gathered = touched.size() <= 65535;
    for (size_t i = 0; gathered && i < touched.size(); ++i)
    {
      gathered = unpack(*m_before.at(touched[i]->terrain().tileId()), touchedStart[i])
                 && unpack(touched[i]->terrain(), touchedNow[i]);
    }
    if (gathered)
    {
      auto startSet = te::EditSet{}, nowSet = te::EditSet{};
      for (size_t i = 0; i < touched.size(); ++i)
      {
        startSet.tiles.push_back(&touchedStart[i]);
        nowSet.tiles.push_back(&touchedNow[i]);
      }
      auto classes = te::Classes{};
      te::BuildClasses(nowSet, &classes);
      auto wanted = std::unordered_set<uint32_t>{};
      for (const auto cls : te::DirtyClasses(startSet, nowSet))
      {
        for (auto m = classes.first[cls]; m < classes.first[cls + 1]; ++m)
        {
          const auto& member = classes.members[m];
          const auto& tile = *nowSet.tiles[member.tile];
          uint32_t vertex = 0, pos = 0;
          if (!te::FindSample(tile, member.sampleId, &vertex, &pos))
          {
            continue;
          }
          const auto& sample = tile.vert[vertex][pos];
          const auto x = int64_t(tile.origin[0]) + sample.x;
          const auto y = int64_t(tile.origin[1]) + sample.y;
          const auto margin = 3 * int64_t(tile.step);
          const auto floorTile = [](const int64_t v) {
            return v >= 0 ? v / 1024 : -((-v + 1023) / 1024);
          };
          for (auto ty = floorTile(y - margin); ty <= floorTile(y + margin); ++ty)
          {
            for (auto tx = floorTile(x - margin); tx <= floorTile(x + margin); ++tx)
            {
              if (tx >= -32768 && tx <= 32767 && ty >= -32768 && ty <= 32767)
              {
                wanted.insert(Terrain::makeTileId(int16_t(tx), int16_t(ty)));
              }
            }
          }
        }
      }
      for (const auto id : wanted)
      {
        if (const auto it = m_tiles.find(id); it != m_tiles.end())
        {
          nodes.push_back(it->second);
        }
      }
    }
    std::ranges::sort(nodes, byTileId);
    m_commitStats.tiles = nodes.size();
    lap(m_commitStats.gather);

    auto strokeStart = std::vector<te::ETile>(nodes.size());
    auto current = std::vector<te::ETile>(nodes.size());
    auto frozen = std::vector<std::optional<te::ETile>>(nodes.size());
    auto ok = nodes.size() <= 65535;
    for (size_t i = 0; ok && i < nodes.size(); ++i)
    {
      const auto it = m_before.find(nodes[i]->terrain().tileId());
      ok = unpack(it != m_before.end() ? *it->second : nodes[i]->terrain(), strokeStart[i])
           && unpack(nodes[i]->terrain(), current[i]);
      // review F5: a locked or hidden tile in the fit's reach is pinned as in a dab
      if (ok && frozenTile(m_map, *nodes[i]))
      {
        frozen[i] = current[i];
        pinAll(strokeStart[i]);
        pinAll(current[i]);
      }
    }
    if (ok)
    {
      auto startSet = te::EditSet{}, currentSet = te::EditSet{};
      for (size_t i = 0; i < nodes.size(); ++i)
      {
        startSet.tiles.push_back(&strokeStart[i]);
        currentSet.tiles.push_back(&current[i]);
      }
      lap(m_commitStats.unpack);
      const auto dirty = te::DirtyClasses(startSet, currentSet);
      m_commitStats.dirtyClasses = dirty.size();
      lap(m_commitStats.dirty);
      auto before = current;
      lap(m_commitStats.unpack);
      auto fitOut = te::FitOut{};
      const auto k = te::AutoFit(
        currentSet,
        dirty.data(),
        uint32_t(dirty.size()),
        tau,
        &fitOut,
        &m_map.terrainBudget().liveBudget());
      lap(m_commitStats.fit);
      // review F5: the fit is skipped when it would change a locked or hidden tile
      auto locked = std::string{};
      for (size_t i = 0; i < nodes.size() && locked.empty(); ++i)
      {
        if (frozen[i] && !sameRecords(before[i], current[i]))
        {
          locked = nodes[i]->terrain().name();
        }
      }
      if (!locked.empty())
      {
        result.message = "autofit skipped: it would change locked " + locked;
      }
      else if (k.outcome == te::REFUSED)
      {
        // review F9: the stroke stays as sculpted; say why it was not fitted
        result.message = "autofit refused: " + firstWord(k);
      }
      else if (k.changed > 0)
      {
        for (size_t i = 0; i < nodes.size(); ++i)
        {
          if (frozen[i])
          {
            before[i] = current[i] = *frozen[i];
          }
        }
        auto message = std::string{};
        // AutoFit ends with its own strict ZApply and stroke gate (TerrainFit.h): no second gate
        if (auto terrains = finishEdit(
              before,
              current,
              nodes,
              m_strokeId,
              message,
              &m_commitStats.gate,
              &m_commitStats.pack,
              false))
        {
          clock = std::chrono::steady_clock::now();
          auto swap = std::vector<std::pair<Node*, NodeContents>>{};
          for (size_t i = 0; i < nodes.size(); ++i)
          {
            if (auto& terrain = (*terrains)[i])
            {
              swap.emplace_back(
                nodes[i], NodeContents{makeTerrainEntity(nodes[i]->entity(), terrain)});
            }
          }
          result.tilesChanged = swap.size();
          if (!swap.empty())
          {
            m_map.executeAndStore(std::make_unique<TerrainStrokeCommand>(
              "Fit Terrain", std::move(swap), m_strokeId));
          }
          lap(m_commitStats.command);
        }
        else
        {
          result.message = "autofit " + message;
        }
      }
    }
  }

  m_open = false;
  clock = std::chrono::steady_clock::now();
  const auto committed = m_map.commitTransaction();
  lap(m_commitStats.transaction);
  if (!committed)
  {
    return refused("commit");
  }
  return result;
}

const TerrainCommitStats& TerrainStroke::commitStats() const
{
  return m_commitStats;
}

const TerrainDabStats& TerrainStroke::dabStats() const
{
  return m_dabStats;
}

void TerrainStroke::cancel()
{
  if (m_open)
  {
    m_open = false;
    m_map.cancelTransaction();
  }
}

// ---- WP3.8: the generator --------------------------------------------------------------------------------------------

namespace
{

bool isLandform(const TerrainGeneratorKind kind)
{
  return kind != TerrainGeneratorKind::Flat && kind != TerrainGeneratorKind::Noise;
}

uint8_t landformPreset(const TerrainGeneratorKind kind)
{
  switch (kind)
  {
  case TerrainGeneratorKind::Plains:
    return te::PRESET_PLAINS;
  case TerrainGeneratorKind::Hills:
    return te::PRESET_HILLS;
  case TerrainGeneratorKind::Dunes:
    return te::PRESET_DUNES;
  case TerrainGeneratorKind::Ridges:
    return te::PRESET_RIDGES;
  case TerrainGeneratorKind::Mesa:
    return te::PRESET_MESA;
  default:
    return te::PRESET_TERRACES;
  }
}

// LF1/LF2: the settings as the core's field (the tile and the materials are the caller's)
te::FieldParams fieldParams(const TerrainGeneratorSettings& settings)
{
  auto p = te::FieldParams{};
  p.originZ = settings.originZ;
  p.step = settings.step;
  p.base = settings.base;
  p.floor = settings.floor;
  p.height = settings.relief;
  p.shape =
    settings.kind == TerrainGeneratorKind::Dunes ? te::FIELD_DUNES : te::FIELD_NOISE;
  p.size = settings.size;
  p.sharpness = settings.sharpness;
  p.erosion = settings.erosion;
  p.detail = settings.detail;
  p.wind = settings.wind;
  p.seed = settings.seed;
  te::SetFieldDetail(uint8_t(settings.finish), &p);
  p.shelf = settings.kind == TerrainGeneratorKind::Mesa       ? te::SHELF_MESA
            : settings.kind == TerrainGeneratorKind::Terraces ? te::SHELF_TERRACES
                                                              : te::SHELF_NONE;
  p.levels = settings.levels;
  p.riser = settings.riser;
  p.ramp = settings.ramp;
  p.breaks = settings.breaks;
  p.cover = settings.cover;
  return p;
}

} // namespace

void setTerrainGeneratorPreset(
  TerrainGeneratorSettings& settings, const TerrainGeneratorKind kind)
{
  // fix round 1 (F6): a landform's base leaves room under the tops for paths; fix round 2:
  // the base takes the new kind's default only while it holds the old kind's (a typed base
  // stays)
  const auto defaultBase = [](const TerrainGeneratorKind k) {
    return isLandform(k) ? TerrainLandformBase : 0;
  };
  if (settings.base == defaultBase(settings.kind))
  {
    settings.base = defaultBase(kind);
  }
  settings.kind = kind;
  if (!isLandform(kind))
  {
    return;
  }
  auto p = fieldParams(settings);
  te::SetFieldPreset(landformPreset(kind), &p);
  settings.floor = p.floor;
  settings.relief = p.height;
  settings.size = std::max(p.size, te::FieldMinSize(settings.step, p.shape));
  settings.sharpness = p.sharpness;
  settings.erosion = p.erosion;
  settings.detail = p.detail;
  settings.wind = p.wind;
  settings.finish = TerrainGeneratorDetail(te::FieldPresetDetail(landformPreset(kind)));
  settings.levels = p.levels;
  settings.riser = p.riser;
  settings.ramp = p.ramp;
  settings.breaks = p.breaks;
  settings.cover = p.cover;
}

int32_t terrainGeneratorMinSize(const TerrainGeneratorSettings& settings)
{
  return te::FieldMinSize(
    settings.step,
    settings.kind == TerrainGeneratorKind::Dunes ? te::FIELD_DUNES : te::FIELD_NOISE);
}

std::unordered_map<uint32_t, uint16_t> terrainTileSteps(WorldNode& worldNode)
{
  auto result = std::unordered_map<uint32_t, uint16_t>{};
  for (const auto& [id, node] : collectTerrainTiles(worldNode))
  {
    result.emplace(id, node->terrain().step());
  }
  return result;
}

uint64_t terrainBorderKey(const int64_t x, const int64_t y)
{
  return (uint64_t(uint32_t(int32_t(x))) << 32) | uint32_t(int32_t(y));
}

namespace
{

// fix round 1 (F4): the highest sample at each of the tile's border vertices, map frame;
// fix round 2: on the given sides only (bit 0 west, 1 east, 2 south, 3 north)
void addBorderTops(const et::Tile& tile, TerrainBorderTops& tops, const uint32_t sides = 15)
{
  for (uint32_t i = 0; i < tile.numSamples; ++i)
  {
    const auto& sample = tile.samples[i];
    if (
      !((sides & 1u) && sample.x == 0) && !((sides & 2u) && sample.x == 1024)
      && !((sides & 4u) && sample.y == 0) && !((sides & 8u) && sample.y == 1024))
    {
      continue;
    }
    const auto key = terrainBorderKey(
      int64_t(tile.origin[0]) + sample.x, int64_t(tile.origin[1]) + sample.y);
    const auto z = int32_t(tile.origin[2] + sample.z);
    if (const auto [it, added] = tops.try_emplace(key, z); !added)
    {
      it->second = std::max(it->second, z);
    }
  }
}

} // namespace

TerrainBorderTops terrainBorderTops(WorldNode& worldNode)
{
  auto result = TerrainBorderTops{};
  for (const auto& [id, node] : collectTerrainTiles(worldNode))
  {
    addBorderTops(node->terrain().tile(), result);
  }
  return result;
}

TerrainGeneration generateTerrain(
  const std::unordered_map<uint32_t, uint16_t>& existing,
  const TerrainGeneratorSettings& settings,
  const std::atomic<bool>* cancel,
  const TerrainBorderTops* borders)
{
  auto result = TerrainGeneration{};
  const auto tx0 = int32_t(std::min(settings.tx0, settings.tx1));
  const auto tx1 = int32_t(std::max(settings.tx0, settings.tx1));
  const auto ty0 = int32_t(std::min(settings.ty0, settings.ty1));
  const auto ty1 = int32_t(std::max(settings.ty0, settings.ty1));
  const auto count = size_t(tx1 - tx0 + 1) * size_t(ty1 - ty0 + 1);
  if (count > TerrainGeneratorMaxTiles)
  {
    result.refusal = fmt::format(
      "{} x {} tiles: a generate takes at most {}",
      tx1 - tx0 + 1,
      ty1 - ty0 + 1,
      TerrainGeneratorMaxTiles);
    return result;
  }

  // LF1 item 4: tiles sharing an edge must have one step (DIAG_STEP); refused before
  // anything is built
  for (auto ty = ty0; ty <= ty1; ++ty)
  {
    for (auto tx = tx0; tx <= tx1; ++tx)
    {
      if (existing.contains(Terrain::makeTileId(int16_t(tx), int16_t(ty))))
      {
        ++result.skipped;
        continue;
      }
      static constexpr int32_t sides[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
      for (const auto& side : sides)
      {
        const auto nx = tx + side[0], ny = ty + side[1];
        if (nx < INT16_MIN || nx > INT16_MAX || ny < INT16_MIN || ny > INT16_MAX)
        {
          continue;
        }
        const auto neighbour = Terrain::makeTileId(int16_t(nx), int16_t(ny));
        if (const auto it = existing.find(neighbour);
            it != existing.end() && it->second != settings.step)
        {
          result.refusal = fmt::format(
            "Cannot generate {} at step {}: it would share an edge with {}, a step-{} "
            "tile, and tiles that share an edge need one step: choose step {} or leave a "
            "tile's gap",
            Terrain::rowName(Terrain::makeTileId(int16_t(tx), int16_t(ty))),
            settings.step,
            Terrain::rowName(neighbour),
            it->second,
            it->second);
          return result;
        }
      }
    }
  }

  const auto& cliff =
    settings.cliffMaterial.empty() ? settings.material : settings.cliffMaterial;
  const char* const mats[3] = {
    settings.material.c_str(), settings.material.c_str(), cliff.c_str()};
  const auto landform = isLandform(settings.kind);
  const auto cancelled = [cancel]() {
    return cancel && cancel->load(std::memory_order_relaxed);
  };
  // the empty positions, row by row; each tile is a pure function of its position and the
  // settings, so the workers fill their own slots in any order and the bytes are the same
  auto positions = std::vector<std::pair<int32_t, int32_t>>{};
  for (auto ty = ty0; ty <= ty1; ++ty)
  {
    for (auto tx = tx0; tx <= tx1; ++tx)
    {
      if (!existing.contains(Terrain::makeTileId(int16_t(tx), int16_t(ty))))
      {
        positions.emplace_back(tx, ty);
      }
    }
  }
  auto tiles = std::vector<std::shared_ptr<const Terrain>>(positions.size());
  auto refusals = std::vector<std::string>(positions.size());
  auto next = std::atomic<size_t>{0};
  const auto build = [&]() {
    auto field = fieldParams(settings);
    std::copy(std::begin(mats), std::end(mats), std::begin(field.mats));
    for (auto i = next++; i < positions.size() && !cancelled(); i = next++)
    {
      const auto [tx, ty] = positions[i];
      const auto id = Terrain::makeTileId(int16_t(tx), int16_t(ty));
      auto tile = te::ETile{};
      auto k = te::KOut{};
      if (landform)
      {
        field.tx = int16_t(tx);
        field.ty = int16_t(ty);
        k = te::GenerateField(field, &tile);
      }
      else
      {
        auto params = te::GenParams{};
        params.tx = int16_t(tx);
        params.ty = int16_t(ty);
        params.originZ = settings.originZ;
        params.step = settings.step;
        params.kind =
          settings.kind == TerrainGeneratorKind::Noise ? te::GEN_NOISE : te::GEN_FLAT;
        params.base = settings.base;
        params.height = settings.height;
        params.amplitude = settings.amplitude;
        params.frequency = settings.frequency;
        params.roughness = settings.roughness;
        params.seed = settings.seed;
        params.mats[0] = mats[0];
        params.mats[1] = mats[1];
        params.mats[2] = mats[1]; // the old kinds keep one material
        k = te::Generate(params, &tile);
      }
      auto packed = te::Packed{};
      if (k.outcome == te::REFUSED || te::Pack(tile, &packed) != exact::OK)
      {
        refusals[i] = fmt::format(
          "Cannot generate {}: {}",
          Terrain::rowName(id),
          k.diags.empty() ? "canonical" : te::CodeWord(k.diags.front().code));
        continue;
      }
      const int32_t origin[3] = {tx * 1024, ty * 1024, settings.originZ};
      tiles[i] = std::make_shared<const Terrain>(
        id,
        origin,
        settings.step,
        std::move(packed.cols),
        std::move(packed.spans),
        std::move(packed.samples),
        std::move(packed.mats));
    }
  };
  // one core stays free for the UI and the rest of the PC (fix round 1)
  const auto cores = size_t(std::thread::hardware_concurrency());
  const auto workers =
    std::min<size_t>(cores > 1 ? cores - 1 : 1, (positions.size() + 15) / 16);
  if (workers <= 1)
  {
    build();
  }
  else
  {
    auto threads = std::vector<std::thread>{};
    threads.reserve(workers);
    for (size_t w = 0; w < workers; ++w)
    {
      threads.emplace_back(build);
    }
    for (auto& thread : threads)
    {
      thread.join();
    }
  }
  if (cancelled())
  {
    result.cancelled = true;
    return result;
  }
  // the first refusal in row order, as one thread would have met it
  for (const auto& refusal : refusals)
  {
    if (!refusal.empty())
    {
      result.refusal = refusal;
      return result;
    }
  }
  result.tiles = std::move(tiles);

  // LF1 item 6 and LF2 item 4: the readout of what OK would add
  auto views = std::vector<const et::Tile*>{};
  views.reserve(result.tiles.size());
  for (const auto& terrain : result.tiles)
  {
    views.push_back(&terrain->tile());
  }
  auto readout = te::ReadFields(
    views,
    settings.kind == TerrainGeneratorKind::Mesa
      || settings.kind == TerrainGeneratorKind::Terraces,
    cancel);
  if (cancelled())
  {
    result.cancelled = true;
    result.tiles.clear();
    return result;
  }
  result.planes = readout.planes;
  result.zmin = readout.zmin;
  result.zmax = readout.zmax;
  result.islands = std::move(readout.islands);

  // fix round 1 (F4): the seam the new tiles leave against the existing terrain, on the
  // lattice vertices they share with it (no tile changes: a readout only)
  if (borders && !borders->empty())
  {
    auto tops = TerrainBorderTops{};
    for (const auto& terrain : result.tiles)
    {
      // fix round 2: only the sides a new tile shares with an existing tile (a corner contact
      // is no border a walker crosses)
      static constexpr int32_t across[4][2] = {{-1, 0}, {1, 0}, {0, -1}, {0, 1}};
      auto sides = uint32_t(0);
      for (uint32_t k = 0; k < 4; ++k)
      {
        const auto nx = int32_t(terrain->tx()) + across[k][0];
        const auto ny = int32_t(terrain->ty()) + across[k][1];
        if (
          nx >= INT16_MIN && nx <= INT16_MAX && ny >= INT16_MIN && ny <= INT16_MAX
          && existing.contains(Terrain::makeTileId(int16_t(nx), int16_t(ny))))
        {
          sides |= 1u << k;
        }
      }
      if (sides)
      {
        addBorderTops(terrain->tile(), tops, sides);
      }
    }
    for (const auto& [key, z] : tops)
    {
      if (const auto it = borders->find(key); it != borders->end())
      {
        const auto diff = z > it->second ? int64_t(z) - it->second : int64_t(it->second) - z;
        ++result.seamVertices;
        result.seamSteps += diff > te::PATH_STEP_HEIGHT ? 1 : 0;
        result.seamWorst = std::max(result.seamWorst, int32_t(diff));
      }
    }
  }
  return result;
}

size_t addGeneratedTerrain(Map& map, TerrainGeneration generation)
{
  if (!generation.refusal.empty())
  {
    map.logger().error() << generation.refusal;
    return 0;
  }
  auto nodes = std::vector<Node*>{};
  for (auto& terrain : generation.tiles)
  {
    auto entity = Entity{{{EntityPropertyKeys::Classname, Terrain::Classname}}};
    nodes.push_back(
      new TerrainNode{makeTerrainEntity(std::move(entity), std::move(terrain))});
  }
  if (nodes.empty())
  {
    return 0;
  }
  // addNodes owns the nodes, and deletes them when it refuses them (review F4)
  return addNodes(map, {{&parentForNodes(map), nodes}}).size();
}

size_t generateTerrainTiles(Map& map, const TerrainGeneratorSettings& settings)
{
  return addGeneratedTerrain(
    map, generateTerrain(terrainTileSteps(map.worldNode()), settings));
}

} // namespace tb::mdl
