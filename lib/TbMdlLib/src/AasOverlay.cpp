/*
 Copyright (C) 2026 TrenchBroom contributors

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

#include "mdl/AasOverlay.h"

// the shared core of K5, vendored byte for byte from planner A's canonical copy (md5 in
// the package record); the only file of the editor that reads an overlay
#include "AasVis.h"

#include "kd/contracts.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <fstream>
#include <iterator>
#include <map>
#include <sstream>

namespace tb::mdl
{
namespace
{

constexpr std::string_view OverlayExtension = ".aasvis";

vm::vec3f toVec(const aasvis::Vec3& v)
{
  return vm::vec3f{v.x, v.y, v.z};
}

AasComponentClass toClass(const int8_t cls)
{
  return cls >= int8_t(AasComponentClass::None) && cls <= int8_t(AasComponentClass::Main)
           ? AasComponentClass(cls)
           : AasComponentClass::None;
}

std::optional<std::string> readFile(const std::filesystem::path& path)
{
  auto stream = std::ifstream{path, std::ios::binary};
  if (!stream)
  {
    return std::nullopt;
  }
  auto text = std::string{};
  stream.seekg(0, std::ios::end);
  const auto size = stream.tellg();
  if (size < 0)
  {
    return std::nullopt;
  }
  text.resize(size_t(size));
  stream.seekg(0, std::ios::beg);
  stream.read(text.data(), std::streamsize(text.size()));
  if (!stream)
  {
    return std::nullopt;
  }
  return text;
}

/** Whether the text ends with the end line, which rbdmap writes last (the core's test).
 */
bool hasEndLine(const std::string_view text)
{
  return aasvis::OverlayLooksComplete(text.data(), text.size());
}

/** Splits a line into its space-separated words. */
std::vector<std::string_view> words(std::string_view line)
{
  auto result = std::vector<std::string_view>{};
  size_t i = 0;
  while (i < line.size())
  {
    while (i < line.size() && (line[i] == ' ' || line[i] == '\r'))
    {
      ++i;
    }
    const auto start = i;
    while (i < line.size() && line[i] != ' ' && line[i] != '\r')
    {
      ++i;
    }
    if (i > start)
    {
      result.push_back(line.substr(start, i - start));
    }
  }
  return result;
}

AasOverlay convert(aasvis::Overlay&& source, std::filesystem::path path)
{
  const auto& data = source.data;
  const auto& result = source.result;

  auto overlay = AasOverlay{};
  overlay.path = std::move(path);
  overlay.map = data.map;
  overlay.type = data.type;
  overlay.crc = data.crc;
  overlay.refused = data.refused;
  if (data.refused)
  {
    overlay.refusal = aasvis::RefusalReason(result.summary, data.settings);
  }
  overlay.stepHeight = data.settings.step;
  overlay.barrierHeight = data.settings.barrier;
  overlay.fallHeight = data.settings.fall;

  auto count = size_t(0);
  const auto* keys = aasvis::SummaryKeys(count);
  overlay.summary.reserve(count);
  for (size_t i = 0; i < count; ++i)
  {
    overlay.summary.emplace_back(
      keys[i].name, std::to_string(result.summary.*(keys[i].field)));
  }

  overlay.vertices.reserve(data.vertices.size());
  for (const auto& v : data.vertices)
  {
    overlay.vertices.push_back(toVec(v));
  }
  overlay.floorVertexIndices = data.floorVerts;

  const auto areaCount = std::min(data.areas.size(), result.areas.size());
  overlay.areas.resize(areaCount);
  for (size_t a = 0; a < areaCount; ++a)
  {
    const auto& in = data.areas[a];
    const auto& out = result.areas[a];
    auto& area = overlay.areas[a];
    area.flags = in.flags;
    area.contents = in.contents;
    area.cluster = in.cluster;
    area.out = out.out;
    area.in = out.in;
    area.comp = out.comp;
    area.compAll = out.compAll;
    area.cls = toClass(out.cls);
    area.clsAll = toClass(out.clsAll);
    area.layer = out.layer;
    area.split = out.split;
    area.floor = float(out.floor);
    area.center = toVec(out.c);
    area.zmin = out.zmin;
    area.zmax = out.zmax;
  }

  // the core keeps floors by area (Normalize): each area's floors are one run
  overlay.floors.reserve(data.floors.size());
  auto bounds = std::optional<vm::bbox3f>{};
  for (const auto& floor : data.floors)
  {
    if (floor.area <= 0 || size_t(floor.area) >= areaCount)
    {
      continue;
    }
    auto& area = overlay.areas[size_t(floor.area)];
    if (area.floorCount == 0)
    {
      area.firstFloor = uint32_t(overlay.floors.size());
    }
    ++area.floorCount;
    overlay.floors.push_back(
      AasOverlayFloor{uint32_t(floor.area), floor.first, floor.count});
    for (uint32_t k = 0; k < floor.count; ++k)
    {
      const auto& v = overlay.vertices[overlay.floorVertexIndices[floor.first + k]];
      bounds = bounds ? vm::merge(*bounds, v) : vm::bbox3f{v, v};
    }
  }
  overlay.bounds = bounds.value_or(vm::bbox3f{});

  overlay.boxes.reserve(data.boxes.size());
  for (const auto& box : data.boxes)
  {
    overlay.boxes.emplace_back(
      uint32_t(box.area),
      vm::bbox3f{
        vm::vec3f{box.mins[0], box.mins[1], box.mins[2]},
        vm::vec3f{box.maxs[0], box.maxs[1], box.maxs[2]}});
  }

  // walk reaches as a table by source; the others with their ends
  overlay.walkFirst.assign(areaCount + 1, 0);
  for (const auto& reach : data.reaches)
  {
    if (
      reach.from <= 0 || size_t(reach.from) >= areaCount || reach.to <= 0
      || size_t(reach.to) >= areaCount || reach.type & AasBits::TravelFly)
    {
      continue;
    }
    if (reach.type == AasBits::TravelWalk)
    {
      ++overlay.walkFirst[size_t(reach.from) + 1];
    }
    else
    {
      overlay.reaches.push_back(AasOverlayReach{
        uint32_t(reach.from),
        uint32_t(reach.to),
        reach.type,
        toVec(reach.start),
        toVec(reach.end)});
    }
  }
  for (size_t a = 1; a < overlay.walkFirst.size(); ++a)
  {
    overlay.walkFirst[a] += overlay.walkFirst[a - 1];
  }
  overlay.walkTargets.resize(overlay.walkFirst.back());
  {
    auto next = overlay.walkFirst;
    for (const auto& reach : data.reaches)
    {
      if (
        reach.type == AasBits::TravelWalk && reach.from > 0
        && size_t(reach.from) < areaCount && reach.to > 0 && size_t(reach.to) < areaCount)
      {
        overlay.walkTargets[next[size_t(reach.from)]++] = uint32_t(reach.to);
      }
    }
  }
  overlay.reaches.shrink_to_fit();

  overlay.seeds.reserve(data.seeds.size());
  for (const auto& seed : data.seeds)
  {
    overlay.seeds.push_back(
      AasOverlaySeed{seed.kind, seed.cls, toVec(seed.pos), seed.area});
  }

  overlay.problems.reserve(result.problems.size());
  for (const auto& problem : result.problems)
  {
    overlay.problems.push_back(AasOverlayProblem{
      aasvis::KindName(problem.kind),
      int32_t(problem.level),
      problem.score,
      uint32_t(std::max(problem.area, int32_t(0))),
      toVec(problem.pos),
      problem.count,
      problem.floor,
      problem.other,
      problem.value});
  }

  // the cells of the renderer and the crosshair pick: by floor centroid
  auto cells = std::map<std::pair<int64_t, int64_t>, size_t>{};
  for (uint32_t f = 0; f < uint32_t(overlay.floors.size()); ++f)
  {
    const auto& floor = overlay.floors[f];
    auto centroid = vm::vec3f{};
    auto box = std::optional<vm::bbox3f>{};
    for (uint32_t k = 0; k < floor.count; ++k)
    {
      const auto& v = overlay.vertices[overlay.floorVertexIndices[floor.first + k]];
      centroid = centroid + v;
      box = box ? vm::merge(*box, v) : vm::bbox3f{v, v};
    }
    if (!box)
    {
      continue;
    }
    centroid = centroid / float(floor.count);
    const auto key = std::pair{
      int64_t(std::floor(centroid.x() / AasOverlay::ChunkSize)),
      int64_t(std::floor(centroid.y() / AasOverlay::ChunkSize))};
    auto [it, inserted] = cells.try_emplace(key, overlay.chunks.size());
    if (inserted)
    {
      overlay.chunks.push_back(AasOverlayChunk{*box, {}});
    }
    auto& chunk = overlay.chunks[it->second];
    chunk.bounds = vm::merge(chunk.bounds, *box);
    chunk.floors.push_back(f);
  }
  return overlay;
}

/** Ray against a convex floor polygon: the distance, or nullopt. */
std::optional<float> intersectFloor(
  const AasOverlay& overlay,
  const AasOverlayFloor& floor,
  const vm::vec3f& origin,
  const vm::vec3f& direction)
{
  if (floor.count < 3)
  {
    return std::nullopt;
  }
  const auto vertex = [&](const uint32_t k) -> const vm::vec3f& {
    return overlay.vertices[overlay.floorVertexIndices[floor.first + k]];
  };
  // a fan of triangles; AAS floors are convex
  const auto& v0 = vertex(0);
  for (uint32_t k = 1; k + 1 < floor.count; ++k)
  {
    const auto& v1 = vertex(k);
    const auto& v2 = vertex(k + 1);
    const auto e1 = v1 - v0;
    const auto e2 = v2 - v0;
    const auto p = vm::cross(direction, e2);
    const auto det = vm::dot(e1, p);
    if (std::abs(det) < 1e-9f)
    {
      continue;
    }
    const auto inv = 1.0f / det;
    const auto t0 = origin - v0;
    const auto u = vm::dot(t0, p) * inv;
    if (u < 0.0f || u > 1.0f)
    {
      continue;
    }
    const auto q = vm::cross(t0, e1);
    const auto v = vm::dot(direction, q) * inv;
    if (v < 0.0f || u + v > 1.0f)
    {
      continue;
    }
    const auto t = vm::dot(e2, q) * inv;
    if (t >= 0.0f)
    {
      return t;
    }
  }
  return std::nullopt;
}

/** The ray's entry distance into the box, or nullopt (slabs). */
std::optional<float> intersectBox(
  const vm::bbox3f& box, const vm::vec3f& origin, const vm::vec3f& direction)
{
  auto tmin = 0.0f;
  auto tmax = std::numeric_limits<float>::max();
  for (size_t i = 0; i < 3; ++i)
  {
    if (std::abs(direction[i]) < 1e-12f)
    {
      if (origin[i] < box.min[i] || origin[i] > box.max[i])
      {
        return std::nullopt;
      }
      continue;
    }
    auto t1 = (box.min[i] - origin[i]) / direction[i];
    auto t2 = (box.max[i] - origin[i]) / direction[i];
    if (t1 > t2)
    {
      std::swap(t1, t2);
    }
    tmin = std::max(tmin, t1);
    tmax = std::min(tmax, t2);
    if (tmin > tmax)
    {
      return std::nullopt;
    }
  }
  return tmin;
}

} // namespace

std::optional<std::string_view> AasOverlay::summaryValue(const std::string_view key) const
{
  for (const auto& [k, v] : summary)
  {
    if (k == key)
    {
      return std::string_view{v};
    }
  }
  return std::nullopt;
}

uint32_t AasOverlay::pickFloorArea(
  const vm::vec3f& origin, const vm::vec3f& direction, const float maxDistance) const
{
  // the cells the ray enters, nearest first; a hit in a nearer cell may still lie behind
  // one in a farther cell whose bounds overlap, so every entered cell is tested
  auto best = maxDistance;
  auto bestArea = uint32_t(0);
  for (const auto& chunk : chunks)
  {
    const auto entry = intersectBox(
      vm::bbox3f{
        chunk.bounds.min - vm::vec3f{1, 1, 1}, chunk.bounds.max + vm::vec3f{1, 1, 1}},
      origin,
      direction);
    if (!entry || *entry > best)
    {
      continue;
    }
    for (const auto f : chunk.floors)
    {
      if (const auto t = intersectFloor(*this, floors[f], origin, direction);
          t && *t < best)
      {
        best = *t;
        bestArea = floors[f].area;
      }
    }
  }
  return bestArea;
}

size_t AasOverlay::memoryBytes() const
{
  auto bytes = vertices.capacity() * sizeof(vm::vec3f)
               + floorVertexIndices.capacity() * sizeof(uint32_t)
               + areas.capacity() * sizeof(AasOverlayArea)
               + floors.capacity() * sizeof(AasOverlayFloor)
               + boxes.capacity() * sizeof(std::pair<uint32_t, vm::bbox3f>)
               + reaches.capacity() * sizeof(AasOverlayReach)
               + walkFirst.capacity() * sizeof(uint32_t)
               + walkTargets.capacity() * sizeof(uint32_t)
               + seeds.capacity() * sizeof(AasOverlaySeed)
               + problems.capacity() * sizeof(AasOverlayProblem)
               + chunks.capacity() * sizeof(AasOverlayChunk);
  for (const auto& chunk : chunks)
  {
    bytes += chunk.floors.capacity() * sizeof(uint32_t);
  }
  return bytes;
}

std::vector<std::filesystem::path> findAasOverlays(
  const std::filesystem::path& directory, const std::string_view mapBaseName)
{
  auto result = std::vector<std::filesystem::path>{};
  auto error = std::error_code{};
  const auto prefix = std::string{mapBaseName} + ".";
  for (const auto& entry : std::filesystem::directory_iterator{directory, error})
  {
    // <map>.<type>.aasvis: one word between the map's name and the extension
    const auto name = entry.path().filename().string();
    if (
      entry.is_regular_file(error) && name.starts_with(prefix)
      && name.ends_with(OverlayExtension)
      && name.size() > prefix.size() + OverlayExtension.size()
      && name.find('.', prefix.size()) == name.size() - OverlayExtension.size())
    {
      result.push_back(entry.path());
    }
  }
  std::ranges::sort(result, [](const auto& lhs, const auto& rhs) {
    return aasOverlayType(lhs) < aasOverlayType(rhs);
  });
  return result;
}

std::string aasOverlayType(const std::filesystem::path& path)
{
  // <map>.<type>.aasvis: the type is the last part of the stem
  const auto stem = path.stem();
  const auto type = stem.extension().string();
  return type.size() > 1 ? type.substr(1) : std::string{};
}

AasOverlayLoadResult loadAasOverlay(const std::filesystem::path& path)
{
  auto text = readFile(path);
  if (!text)
  {
    return {AasOverlayLoadStatus::Failed, std::nullopt, "cannot read the file"};
  }
  return loadAasOverlay(*text, path);
}

AasOverlayLoadResult loadAasOverlay(
  const std::string_view text, std::filesystem::path path)
{
  {
    auto header = aasvis::OverlayHeader{};
    auto error = std::string{};
    if (!aasvis::ReadOverlayHeader(text.data(), text.size(), header, &error))
    {
      // a file cut inside its header lines is being written too
      return hasEndLine(text)
               ? AasOverlayLoadResult{AasOverlayLoadStatus::Failed, std::nullopt, error}
               : AasOverlayLoadResult{
                   AasOverlayLoadStatus::Incomplete, std::nullopt, error};
    }
    if (!header.complete)
    {
      return {AasOverlayLoadStatus::Incomplete, std::nullopt, "no end line"};
    }
  }
  auto source = aasvis::Overlay{};
  auto error = std::string{};
  if (!aasvis::ReadOverlay(text.data(), text.size(), source, &error))
  {
    return {AasOverlayLoadStatus::Failed, std::nullopt, error};
  }
  return {
    AasOverlayLoadStatus::Loaded,
    convert(std::move(source), std::move(path)),
    std::string{}};
}

namespace
{

/** The first and the last bytes of a file (both the whole file when it is small). */
std::optional<std::pair<std::string, std::string>> readEnds(
  const std::filesystem::path& path, const size_t headSize, const size_t tailSize)
{
  auto stream = std::ifstream{path, std::ios::binary};
  if (!stream)
  {
    return std::nullopt;
  }
  stream.seekg(0, std::ios::end);
  const auto size = size_t(std::streamoff(stream.tellg()));
  auto head = std::string(std::min(size, headSize), '\0');
  auto tail = std::string(std::min(size, tailSize), '\0');
  stream.seekg(0, std::ios::beg);
  stream.read(head.data(), std::streamsize(head.size()));
  stream.seekg(std::streamoff(size - tail.size()), std::ios::beg);
  stream.read(tail.data(), std::streamsize(tail.size()));
  if (!stream)
  {
    return std::nullopt;
  }
  return std::pair{std::move(head), std::move(tail)};
}

std::filesystem::file_time_type fileTime(const std::filesystem::path& path)
{
  auto error = std::error_code{};
  return std::filesystem::last_write_time(path, error);
}

/** The number after the last "\n<name> " in the text, or nullopt. */
std::optional<uint64_t> lastSectionCount(
  const std::string_view text, const std::string_view name)
{
  const auto key = "\n" + std::string{name} + " ";
  const auto at = text.rfind(key);
  if (at == std::string_view::npos)
  {
    return std::nullopt;
  }
  auto value = uint64_t(0);
  const auto* first = text.data() + at + key.size();
  const auto* last = text.data() + text.size();
  const auto [ptr, ec] = std::from_chars(first, last, value);
  return ec == std::errc{} && ptr != first ? std::optional{value} : std::nullopt;
}

/** The value after "<key> =" in the .aas settings block, or nullopt. */
std::optional<std::string_view> settingValue(
  const std::string_view text, const std::string_view key)
{
  const auto at = text.find(std::string{key} + " = ");
  if (at == std::string_view::npos)
  {
    return std::nullopt;
  }
  const auto begin = at + key.size() + 3;
  const auto stop = text.find('\n', begin);
  auto value =
    text.substr(begin, stop == std::string_view::npos ? text.npos : stop - begin);
  while (!value.empty() && (value.back() == '\r' || value.back() == ' '))
  {
    value.remove_suffix(1);
  }
  return value;
}

bool sameFloat(const std::string_view text, const float expected)
{
  auto value = 0.0f;
  const auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
  return ec == std::errc{} && std::abs(value - expected) <= 0.01f;
}

} // namespace

Result<AasOverlayHeader> readAasOverlayHeader(const std::filesystem::path& path)
{
  // the header lines are the first few hundred bytes; the end line is the last one
  const auto ends = readEnds(path, 64 * 1024, 256);
  if (!ends)
  {
    return Error{"cannot read " + path.string()};
  }
  auto core = aasvis::OverlayHeader{};
  auto error = std::string{};
  if (!aasvis::ReadOverlayHeader(ends->first.data(), ends->first.size(), core, &error))
  {
    return Error{path.filename().string() + ": " + error};
  }

  auto header = AasOverlayHeader{};
  header.path = path;
  header.map = core.map;
  header.type = core.type.empty() ? aasOverlayType(path) : core.type;
  header.crc = core.crc;
  header.refused = core.refused;
  if (core.refused)
  {
    header.refusal = aasvis::RefusalReason(core.summary, core.settings);
  }
  const auto& st = core.settings;
  header.box = vm::bbox3f{
    vm::vec3f{st.boxMin[0], st.boxMin[1], st.boxMin[2]},
    vm::vec3f{st.boxMax[0], st.boxMax[1], st.boxMax[2]}};
  header.stepHeight = st.step;
  header.barrierHeight = st.barrier;
  header.fallHeight = st.fall;
  header.areas = uint64_t(std::max(core.summary.areas, int64_t(0)));
  header.clusters = uint64_t(std::max(core.summary.clusters, int64_t(0)));
  header.portals = uint64_t(std::max(core.summary.portals, int64_t(0)));
  header.aasBytes = core.aasBytes;
  // a small file was read whole, and the core counted its lines; a large one by its tail
  header.complete =
    core.complete
    || aasvis::OverlayLooksComplete(ends->second.data(), ends->second.size());
  return header;
}

std::string aasOverlayMismatch(const AasOverlayHeader& header)
{
  // <map>.<type>.aasvis lies beside <map>.<type>
  const auto aasPath = header.path.parent_path() / header.path.stem();
  auto error = std::error_code{};
  const auto exists = std::filesystem::is_regular_file(aasPath, error);
  if (header.refused)
  {
    // rbdmap deletes the type's .aas when it refuses it
    return exists ? aasPath.filename().string()
                      + " lies beside a refused overlay: it is another compile's"
                  : std::string{};
  }
  if (!exists)
  {
    return aasPath.filename().string() + " is missing beside the overlay";
  }

  // rbdmap writes the overlay right after the .aas
  // the overlay names the size of the .aas it was written beside (core issue 5)
  if (header.aasBytes >= 0)
  {
    const auto size = std::filesystem::file_size(aasPath, error);
    if (error || uint64_t(header.aasBytes) != size)
    {
      return aasPath.filename().string() + " is " + std::to_string(error ? 0 : size)
             + " B, the overlay was written beside " + std::to_string(header.aasBytes)
             + " B: another compile's";
    }
  }

  if (fileTime(aasPath) > fileTime(header.path) + std::chrono::seconds{2})
  {
    return aasPath.filename().string() + " is newer than the overlay";
  }

  const auto ends = readEnds(aasPath, 4096, 1024 * 1024);
  if (!ends)
  {
    return "cannot read " + aasPath.filename().string();
  }
  const auto& head = ends->first;

  // DewmAAS "1.07", then the map's geometry crc
  auto crc = uint64_t(0);
  {
    const auto line = head.find('\n');
    auto at = line == std::string::npos ? head.size() : line;
    while (at < head.size() && (head[at] == '\n' || head[at] == '\r' || head[at] == ' '))
    {
      ++at;
    }
    const auto [ptr, ec] =
      std::from_chars(head.data() + at, head.data() + head.size(), crc);
    if (!head.starts_with("DewmAAS") || ec != std::errc{})
    {
      return aasPath.filename().string() + " has no AAS header";
    }
  }
  if (crc != header.crc)
  {
    return aasPath.filename().string() + " is of another map geometry (crc)";
  }
  if (const auto ext = settingValue(head, "fileExtension");
      !ext || *ext != "\"" + header.type + "\"")
  {
    return aasPath.filename().string() + " is of another type";
  }
  {
    // the first bounding box: (minx miny minz)-(maxx maxy maxz)
    const auto at = head.find("bboxes");
    auto box = std::array<float, 6>{};
    auto ok = at != std::string::npos;
    auto p = at;
    for (size_t i = 0; ok && i < 6; ++i)
    {
      if (i % 3 == 0)
      {
        p = head.find('(', p);
        ok = p != std::string::npos;
        p += ok ? 1 : 0;
      }
      while (ok && p < head.size() && head[p] == ' ')
      {
        ++p;
      }
      if (ok)
      {
        const auto [ptr, ec] =
          std::from_chars(head.data() + p, head.data() + head.size(), box[i]);
        ok = ec == std::errc{};
        p = size_t(ptr - head.data());
      }
    }
    const auto expected = std::array<float, 6>{
      header.box.min.x(),
      header.box.min.y(),
      header.box.min.z(),
      header.box.max.x(),
      header.box.max.y(),
      header.box.max.z()};
    for (size_t i = 0; ok && i < 6; ++i)
    {
      ok = std::abs(box[i] - expected[i]) <= 0.01f;
    }
    if (!ok)
    {
      return aasPath.filename().string() + " has another bounding box";
    }
  }
  for (const auto& [key, value] :
       {std::pair{"maxStepHeight", header.stepHeight},
        std::pair{"maxBarrierHeight", header.barrierHeight},
        std::pair{"maxFallHeight", header.fallHeight}})
  {
    if (const auto text = settingValue(head, key); !text || !sameFloat(*text, value))
    {
      return aasPath.filename().string() + " has another " + key;
    }
  }

  // the last sections: portals and clusters, each with its dummy entry 0
  const auto& tail = ends->second;
  if (const auto clusters = lastSectionCount(tail, "clusters");
      clusters && *clusters != header.clusters + 1)
  {
    return aasPath.filename().string() + " has another cluster count";
  }
  if (const auto portals = lastSectionCount(tail, "portals");
      portals && *portals != header.portals + 1)
  {
    return aasPath.filename().string() + " has another portal count";
  }
  return {};
}

std::vector<AasTypeRam> aasPostBakeCounter(
  const std::vector<AasOverlayHeader>& headers, const std::vector<std::string>& mismatch)
{
  // the core counts the types the game loads; a refused or stale type keeps its own row
  auto types = std::vector<aasvis::TypeCount>{};
  types.reserve(headers.size());
  auto rows = std::vector<AasTypeRam>{};
  for (size_t i = 0; i < headers.size(); ++i)
  {
    const auto& header = headers[i];
    auto row = AasTypeRam{header.type, header.areas, aasvis::EstimateRamBytes(header.areas), {}};
    if (header.refused)
    {
      // K5 fix2: with the core's reason when the summary names one
      row.excluded = "refused"
                     + (header.refusal.empty() ? std::string{} : " (" + header.refusal + ")")
                     + ": no .aas, the game loads nothing";
    }
    else if (i < mismatch.size() && !mismatch[i].empty())
    {
      row.excluded = "stale: " + mismatch[i];
    }
    else
    {
      auto count = aasvis::TypeCount{};
      count.type = header.type;
      count.areas = header.areas;
      types.push_back(std::move(count));
    }
    rows.push_back(std::move(row));
  }
  const auto counted = aasvis::PostBakeCounter(types);
  const auto& total = counted.back();
  rows.push_back(AasTypeRam{total.type, total.areas, total.bytes, {}});
  return rows;
}

uint64_t estimateAasRamBytes(const uint64_t areas)
{
  return aasvis::EstimateRamBytes(areas);
}

uint64_t aasRamBudgetBytes()
{
  return aasvis::RAM_BUDGET_BYTES;
}

uint64_t aasBudgetPermille(const uint64_t bytes)
{
  return aasvis::BudgetPermille(bytes);
}

std::string_view aasProblemFix(const std::string_view kind)
{
  return aasvis::KindFix(aasvis::KindFromName(std::string{kind}));
}

float aasProblemShowDistance(const AasOverlayProblem& problem)
{
  return float(aasvis::ShowDistance(aasvis::KindFromName(problem.kind), problem.floor));
}

} // namespace tb::mdl
