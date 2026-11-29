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

#include "mdl/Terrain.h"

#include "mdl/EntityProperties.h"

#include <fmt/format.h>

#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

namespace tb::mdl
{
namespace
{

namespace et = exact::terrain;

// TC1: |X|, |Y| <= 131072 - 1024 for a tile origin, |Z| <= 131072 (MAX_WORLD_COORD).
constexpr int64_t MaxTileOriginXY = 131072 - 1024;
constexpr int64_t MaxTileOriginZ = 131072;

bool sameRecords(const void* a, const void* b, const size_t bytes)
{
  return bytes == 0 || std::memcmp(a, b, bytes) == 0;
}

} // namespace

Terrain::Terrain(
  const uint32_t tileId,
  const int32_t origin[3],
  const uint16_t step,
  std::vector<exact::terrain::Column> columns,
  std::vector<exact::terrain::Span> spans,
  std::vector<exact::terrain::Sample> samples,
  std::vector<std::string> materials,
  const uint32_t spanHighWater,
  const uint32_t sampleHighWater)
  : m_tileId{tileId}
  , m_step{step}
  , m_columns{std::move(columns)}
  , m_spans{std::move(spans)}
  , m_samples{std::move(samples)}
  , m_materials{std::move(materials)}
  , m_name{rowName(tileId)}
{
  m_origin[0] = origin[0];
  m_origin[1] = origin[1];
  m_origin[2] = origin[2];

  auto maxSpanId = uint32_t(0);
  auto maxSampleId = uint32_t(0);
  for (const auto& column : m_columns)
  {
    m_maxGeneration = std::max(m_maxGeneration, column.generation);
  }
  for (const auto& span : m_spans)
  {
    m_maxGeneration = std::max(m_maxGeneration, span.generation);
    maxSpanId = std::max(maxSpanId, span.id);
  }
  for (const auto& sample : m_samples)
  {
    m_maxGeneration = std::max(m_maxGeneration, sample.generation);
    maxSampleId = std::max(maxSampleId, sample.id);
  }
  m_spanHighWater = std::max(spanHighWater, maxSpanId);
  m_sampleHighWater = std::max(sampleHighWater, maxSampleId);

  rebuildView();
}

void Terrain::rebuildView()
{
  m_materialPointers.clear();
  m_materialPointers.reserve(m_materials.size());
  for (const auto& material : m_materials)
  {
    m_materialPointers.push_back(material.c_str());
  }

  m_tile = et::Tile{};
  m_tile.tileId = m_tileId;
  m_tile.origin[0] = m_origin[0];
  m_tile.origin[1] = m_origin[1];
  m_tile.origin[2] = m_origin[2];
  m_tile.step = m_step;
  m_tile.numMaterials = uint16_t(m_materials.size());
  m_tile.numCols = uint32_t(m_columns.size());
  m_tile.numSpans = uint32_t(m_spans.size());
  m_tile.numSamples = uint32_t(m_samples.size());
  m_tile.cols = m_columns.data();
  m_tile.spans = m_spans.data();
  m_tile.samples = m_samples.data();
  m_tile.materials = m_materialPointers.data();
  m_tile.name = m_name.c_str();

  int32_t mins[3], maxs[3];
  et::TileBounds(m_tile, et::FoldParams{}, mins, maxs);
  m_bounds = vm::bbox3d{
    vm::vec3d{double(mins[0]), double(mins[1]), double(mins[2])},
    vm::vec3d{double(maxs[0]), double(maxs[1]), double(maxs[2])}};
}

std::shared_ptr<const Terrain> Terrain::decode(
  const std::vector<EntityProperty>& properties, std::string* error)
{
  auto kv = std::vector<et::KeyValue>{};
  kv.reserve(properties.size());
  for (const auto& property : properties)
  {
    kv.push_back(et::KeyValue{property.key().c_str(), property.value().c_str()});
  }
  const auto n = uint32_t(kv.size());

  auto failure = [&](const et::Diag& diag) -> std::shared_ptr<const Terrain> {
    if (error)
    {
      *error = fmt::format(
        "func_terrain rows refused: {} (a {}, b {})",
        et::DiagWord(diag.code),
        diag.a,
        diag.b);
    }
    return nullptr;
  };

  auto numCols = uint32_t(0), numSpans = uint32_t(0), numSamples = uint32_t(0),
       numMaterials = uint32_t(0);
  auto diag = et::Diag{};
  if (
    et::RowCounts(kv.data(), n, &numCols, &numSpans, &numSamples, &numMaterials)
    != exact::OK)
  {
    // RowCounts carries no diagnostic: the decoder's row check fails at the same key and
    // names the TC4 word (it runs before any buffer is used)
    auto tile = et::Tile{};
    const char* noMaterial = nullptr;
    et::DecodeRowsDiag(
      kv.data(), n, &tile, nullptr, nullptr, nullptr, &noMaterial, &diag);
    if (diag.code == 0)
    {
      diag.code = et::DIAG_DECODE;
    }
    return failure(diag);
  }

  auto columns = std::vector<et::Column>(numCols);
  auto spans = std::vector<et::Span>(numSpans);
  auto samples = std::vector<et::Sample>(numSamples);
  auto materialTokens = std::vector<const char*>(std::max(numMaterials, uint32_t(1)));
  auto tile = et::Tile{};
  if (
    et::DecodeRowsDiag(
      kv.data(),
      n,
      &tile,
      columns.data(),
      spans.data(),
      samples.data(),
      materialTokens.data(),
      &diag)
    != exact::OK)
  {
    return failure(diag);
  }

  auto materials = std::vector<std::string>{};
  materials.reserve(tile.numMaterials);
  for (uint32_t i = 0; i < tile.numMaterials; ++i)
  {
    const auto* token = materialTokens[i];
    materials.emplace_back(token, et::detail::MaterialTokenLength(token));
  }

  return std::make_shared<const Terrain>(
    tile.tileId,
    tile.origin,
    tile.step,
    std::move(columns),
    std::move(spans),
    std::move(samples),
    std::move(materials));
}

bool Terrain::isRowKey(const std::string_view key)
{
  return key == "terrain_version" || key == "terrain_tile" || key == "terrain_origin"
         || key == "terrain_step" || key == "terrain_counts" || key == "terrain_mat"
         || key.starts_with("terrain_cols_") || key.starts_with("terrain_spans_")
         || key.starts_with("terrain_samples_");
}

std::string Terrain::rowName(const uint32_t tileId)
{
  char name[40];
  et::detail::RowName(tileId, name);
  return name;
}

uint32_t Terrain::makeTileId(const int16_t tx, const int16_t ty)
{
  return (uint32_t(uint16_t(ty)) << 16) | uint32_t(uint16_t(tx));
}

const exact::terrain::Tile& Terrain::tile() const
{
  return m_tile;
}

uint32_t Terrain::tileId() const
{
  return m_tileId;
}

int16_t Terrain::tx() const
{
  return int16_t(uint16_t(m_tileId & 0xFFFFu));
}

int16_t Terrain::ty() const
{
  return int16_t(uint16_t(m_tileId >> 16));
}

const int32_t* Terrain::origin() const
{
  return m_origin;
}

uint16_t Terrain::step() const
{
  return m_step;
}

const std::string& Terrain::name() const
{
  return m_name;
}

const std::vector<exact::terrain::Column>& Terrain::columns() const
{
  return m_columns;
}

const std::vector<exact::terrain::Span>& Terrain::spans() const
{
  return m_spans;
}

const std::vector<exact::terrain::Sample>& Terrain::samples() const
{
  return m_samples;
}

const std::vector<std::string>& Terrain::materials() const
{
  return m_materials;
}

uint32_t Terrain::maxGeneration() const
{
  return m_maxGeneration;
}

uint32_t Terrain::spanHighWater() const
{
  return m_spanHighWater;
}

uint32_t Terrain::sampleHighWater() const
{
  return m_sampleHighWater;
}

const vm::bbox3d& Terrain::bounds() const
{
  return m_bounds;
}

Result<std::vector<EntityProperty>> Terrain::encodeRows(const int32_t fit) const
{
  auto result = std::vector<EntityProperty>{};
  result.reserve(
    12 + (m_columns.size() * 16 + m_spans.size() * 32 + m_samples.size() * 16) / 750);

  auto writer = et::Writer{
    &result, [](void* user, const char* key, const char* value) {
      static_cast<std::vector<EntityProperty>*>(user)->emplace_back(key, value);
    }};
  if (et::EncodeRowsEx(m_tile, fit, writer) != exact::OK)
  {
    return Error{fmt::format("{}: the row codec refused the tile", m_name)};
  }
  return result;
}

uint32_t Terrain::rowsCrc() const
{
  auto rows = encodeRows(-1);
  if (!rows)
  {
    return 0;
  }
  const auto& properties = rows.value();
  auto kv = std::vector<et::KeyValue>{};
  kv.reserve(properties.size());
  for (const auto& property : properties)
  {
    kv.push_back(et::KeyValue{property.key().c_str(), property.value().c_str()});
  }
  return et::RowsCrc(kv.data(), uint32_t(kv.size()));
}

Result<std::shared_ptr<const Terrain>> Terrain::translated(
  const int32_t dtx, const int32_t dty, const int32_t dz) const
{
  const auto tx = int64_t(this->tx()) + dtx;
  const auto ty = int64_t(this->ty()) + dty;
  const auto ox = int64_t(m_origin[0]) + int64_t(dtx) * 1024;
  const auto oy = int64_t(m_origin[1]) + int64_t(dty) * 1024;
  const auto oz = int64_t(m_origin[2]) + dz;
  if (
    tx < -32768 || tx > 32767 || ty < -32768 || ty > 32767 || ox < -MaxTileOriginXY
    || ox > MaxTileOriginXY || oy < -MaxTileOriginXY || oy > MaxTileOriginXY
    || oz < -MaxTileOriginZ || oz > MaxTileOriginZ)
  {
    return Error{fmt::format("{}: the move leaves TC1's bounds", m_name)};
  }

  const int32_t origin[3] = {int32_t(ox), int32_t(oy), int32_t(oz)};
  return std::make_shared<const Terrain>(
    makeTileId(int16_t(tx), int16_t(ty)),
    origin,
    m_step,
    m_columns,
    m_spans,
    m_samples,
    m_materials,
    m_spanHighWater,
    m_sampleHighWater);
}

bool Terrain::sameContent(const Terrain& other) const
{
  return m_tileId == other.m_tileId && m_origin[0] == other.m_origin[0]
         && m_origin[1] == other.m_origin[1] && m_origin[2] == other.m_origin[2]
         && m_step == other.m_step && m_materials == other.m_materials
         && m_columns.size() == other.m_columns.size()
         && m_spans.size() == other.m_spans.size()
         && m_samples.size() == other.m_samples.size()
         && sameRecords(
           m_columns.data(),
           other.m_columns.data(),
           m_columns.size() * sizeof(et::Column))
         && sameRecords(
           m_spans.data(), other.m_spans.data(), m_spans.size() * sizeof(et::Span))
         && sameRecords(
           m_samples.data(),
           other.m_samples.data(),
           m_samples.size() * sizeof(et::Sample));
}

int32_t parseTerrainFit(const std::string* value)
{
  if (value == nullptr || value->empty() || value->size() > 2)
  {
    return -1;
  }
  auto result = int32_t(0);
  for (const auto c : *value)
  {
    if (c < '0' || c > '9')
    {
      return -1;
    }
    result = result * 10 + (c - '0');
  }
  if ((value->size() == 2 && (*value)[0] == '0') || result > 64)
  {
    return -1;
  }
  return result;
}

} // namespace tb::mdl
