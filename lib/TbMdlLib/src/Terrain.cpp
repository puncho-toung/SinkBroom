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

#include "TerrainSweep.h"

#include <fmt/format.h>

#include <algorithm>
#include <atomic>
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

std::atomic<uint64_t> nextRevision{1};

/** FNV-1a over 64 bits, then a final avalanche (splitmix64's): the preview's border keys. */
class KeyHash
{
private:
  uint64_t m_value = 14695981039346656037ull;

public:
  void add(const uint64_t value)
  {
    for (size_t i = 0; i < 8; ++i)
    {
      m_value = (m_value ^ ((value >> (8 * i)) & 0xffu)) * 1099511628211ull;
    }
  }

  uint64_t value() const
  {
    auto z = m_value + 0x9e3779b97f4a7c15ull;
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
    return z ^ (z >> 31);
  }
};

void addSample(KeyHash& hash, const et::Sample& sample)
{
  hash.add(sample.id);
  hash.add(uint64_t(uint16_t(sample.x)) | (uint64_t(uint16_t(sample.y)) << 16)
           | (uint64_t(uint16_t(sample.z)) << 32) | (uint64_t(sample.flags) << 48));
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
  m_revision = nextRevision.fetch_add(1, std::memory_order_relaxed);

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

uint64_t Terrain::revision() const
{
  return m_revision;
}

uint64_t Terrain::previewBorderKey(const size_t side) const
{
  std::call_once(m_previewKeysOnce, [&]() { computePreviewKeys(); });
  return side < m_previewKeys.size() ? m_previewKeys[side] : 0;
}

void Terrain::computePreviewKeys() const
{
  // buildTerrainPreview: a neighbour the core cannot unpack is left out (its border open, as
  // with no tile); one it unpacks but BuildPreview's input check refuses fails the whole set
  // (the tile falls back to the simple mesh)
  auto unpacked = terrainedit::ETile{};
  if (terrainedit::Unpack(m_tile, &unpacked) != exact::OK)
  {
    m_previewKeys.fill(0);
    return;
  }
  if (!terrainedit::PreviewTileValid(unpacked))
  {
    m_previewKeys.fill(1);
    return;
  }

  // what BuildPreview reads from a neighbour on a side (TerrainSweep.cpp): its origin (every map
  // frame position: edge traces, cap keys and normals; review Q5-F1), its step and lattice, the
  // spans of the columns touching the shared border or corner (their edge traces, crease bits,
  // and the cap fans and normals around the shared vertices) and the samples at those columns'
  // lattice vertices (the equal-Z ranks the fans compare); the rest of the tile only through
  // the input check above
  static constexpr int offsets[8][2] = {
    {-1, 0}, {1, 0}, {0, -1}, {0, 1}, {-1, -1}, {1, -1}, {-1, 1}, {1, 1}};
  const auto n = m_step > 0 ? uint32_t(1024 / m_step) : uint32_t(0);
  const auto inColumns = [&](const int offset, const uint32_t index) {
    return offset == 0 || (offset < 0 ? index == 0 : index + 1 == n);
  };
  const auto inVertices = [&](const int offset, const uint32_t index) {
    return offset == 0 || (offset < 0 ? index <= 1 : index + 1 >= n);
  };
  for (size_t side = 0; side < 8; ++side)
  {
    const auto dx = offsets[side][0], dy = offsets[side][1];
    auto hash = KeyHash{};
    hash.add(m_step);
    hash.add(side);
    hash.add(m_tileId);
    for (const auto coordinate : m_origin)
    {
      hash.add(uint32_t(coordinate));
    }
    for (uint32_t c = 0; n > 0 && c < m_columns.size(); ++c)
    {
      if (!inColumns(dx, c % n) || !inColumns(dy, c / n))
      {
        continue;
      }
      const auto& column = m_columns[c];
      hash.add(c);
      hash.add(
        uint64_t(column.count[0]) | (uint64_t(column.count[1]) << 8)
        | (uint64_t(column.diagonal) << 16) | (uint64_t(column.flags) << 24));
      for (uint32_t t = 0; t < 2; ++t)
      {
        for (uint32_t s = column.first[t]; s < uint32_t(column.first[t]) + column.count[t]
                                           && s < m_spans.size();
             ++s)
        {
          const auto& span = m_spans[s];
          hash.add(span.id);
          hash.add(span.flags);
          for (const auto sample : span.sample)
          {
            if (sample < m_samples.size())
            {
              addSample(hash, m_samples[sample]);
            }
          }
        }
      }
    }
    for (const auto& sample : m_samples)
    {
      if (
        n > 0 && inVertices(dx, uint32_t(uint16_t(sample.x)) / m_step)
        && inVertices(dy, uint32_t(uint16_t(sample.y)) / m_step))
      {
        addSample(hash, sample);
      }
    }
    // 0 and 1 are the two refusal keys above
    m_previewKeys[side] = hash.value() | 2u;
  }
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
