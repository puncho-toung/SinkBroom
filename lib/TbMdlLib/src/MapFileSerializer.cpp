/*
 Copyright (C) 2010 Kristian Duske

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

#include "mdl/MapFileSerializer.h"

#include "base/Macros.h"
#include "mdl/BezierPatch.h"
#include "mdl/BrushFace.h"
#include "mdl/BrushNode.h"
#include "mdl/EntityNode.h"
#include "mdl/EntityProperties.h"
#include "mdl/GroupNode.h"
#include "mdl/LayerNode.h"
#include "mdl/PatchNode.h"
#include "mdl/WorldNode.h"

#include "kd/contracts.h"
#include "kd/overload.h"
#include "kd/string_format.h"
#include "kd/task_manager.h"

#include <fmt/format.h>

#include <algorithm>
#include <atomic>
#include <fstream>
#include <iterator>
#include <memory>
#include <sstream>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace tb::mdl
{

void SerializedMapSnapshot::appendTransient(const std::string_view text)
{
  if (text.empty())
  {
    return;
  }

  if (m_arenas.empty() || m_arenas.back().size() + text.size() > m_arenas.back().capacity())
  {
    m_arenas.emplace_back();
    m_arenas.back().reserve(std::max(ArenaChunkCapacity, text.size()));
  }

  auto& arena = m_arenas.back();
  const size_t offset = arena.size();
  arena.append(text);
  const std::string_view view{arena.data() + offset, text.size()};

  if (
    !m_slices.empty() && m_slices.back().data() + m_slices.back().size() == view.data())
  {
    m_slices.back() =
      std::string_view{m_slices.back().data(), m_slices.back().size() + view.size()};
  }
  else
  {
    m_slices.push_back(view);
  }
  m_totalBytes += text.size();
}

void SerializedMapSnapshot::appendOwned(std::shared_ptr<const std::string> text)
{
  if (!text || text->empty())
  {
    return;
  }
  const std::string_view view{*text};
  m_ownedBlocks.push_back(std::move(text));
  m_slices.push_back(view);
  m_totalBytes += view.size();
}

std::string SerializedMapSnapshot::toString() const
{
  std::string out;
  out.reserve(m_totalBytes);
  for (const auto slice : m_slices)
  {
    out.append(slice);
  }
  return out;
}

Result<void> SerializedMapSnapshot::writeToFile(const std::filesystem::path& path) const
{
  static std::atomic<uint64_t> tempFileCounter{0u};
  const auto tempSeq = tempFileCounter.fetch_add(1u, std::memory_order_relaxed);
#ifdef _WIN32
  const auto pid = static_cast<uint64_t>(GetCurrentProcessId());
#else
  const auto pid = static_cast<uint64_t>(getpid());
#endif
  auto tmpPath = path;
  tmpPath += fmt::format(".tmp.{}.{}", pid, tempSeq);

  std::ofstream stream{tmpPath, std::ios_base::out};
  if (!stream)
  {
    return Error{fmt::format("Failed to open '{}' for writing", tmpPath.string())};
  }

  constexpr size_t StageCapacity = 1048576u;
  std::string stage;
  stage.reserve(StageCapacity);

  for (const auto slice : m_slices)
  {
    if (slice.size() >= StageCapacity)
    {
      if (!stage.empty())
      {
        stream.write(stage.data(), static_cast<std::streamsize>(stage.size()));
        stage.clear();
      }
      stream.write(slice.data(), static_cast<std::streamsize>(slice.size()));
    }
    else
    {
      if (stage.size() + slice.size() > StageCapacity)
      {
        stream.write(stage.data(), static_cast<std::streamsize>(stage.size()));
        stage.clear();
      }
      stage.append(slice);
    }
    if (!stream)
    {
      stream.close();
      std::error_code ec;
      std::filesystem::remove(tmpPath, ec);
      return Error{fmt::format("Failed to write '{}'", path.string())};
    }
  }

  if (!stage.empty())
  {
    stream.write(stage.data(), static_cast<std::streamsize>(stage.size()));
  }
  stream.flush();
  const bool ok = static_cast<bool>(stream);
  stream.close();
  if (!ok || stream.fail() || stream.bad())
  {
    std::error_code ec;
    std::filesystem::remove(tmpPath, ec);
    return Error{fmt::format("Failed to flush/close '{}'", path.string())};
  }

#ifdef _WIN32
  if (
    MoveFileExW(
      tmpPath.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)
    == 0)
  {
    const auto err = GetLastError();
    std::error_code ec;
    std::filesystem::remove(tmpPath, ec);
    return Error{
      fmt::format("Failed to replace '{}' (Windows error {})", path.string(), err)};
  }
#else
  std::error_code ec;
  std::filesystem::rename(tmpPath, path, ec);
  if (ec)
  {
    std::error_code rmEc;
    std::filesystem::remove(tmpPath, rmEc);
    return Error{fmt::format("Failed to replace '{}': {}", path.string(), ec.message())};
  }
#endif
  return kdl::void_success;
}

class QuakeFileSerializer : public MapFileSerializer
{
public:
  QuakeFileSerializer(const MapFormat format, std::ostream& stream)
    : MapFileSerializer{format, stream}
  {
  }
  QuakeFileSerializer(const MapFormat format, SerializedMapSnapshot& snapshot)
    : MapFileSerializer{format, snapshot}
  {
  }

private:
  void doWriteBrushFace(std::ostream& stream, const BrushFace& face) const override
  {
    writeFacePoints(stream, face);
    writeMaterialInfo(stream, face);
    fmt::format_to(std::ostreambuf_iterator<char>{stream}, "\n");
  }

protected:
  void writeFacePoints(std::ostream& stream, const BrushFace& face) const
  {
    const auto& points = face.points();

    fmt::format_to(
      std::ostreambuf_iterator<char>{stream},
      "( {} {} {} ) ( {} {} {} ) ( {} {} {} )",
      points[0].x(),
      points[0].y(),
      points[0].z(),
      points[1].x(),
      points[1].y(),
      points[1].z(),
      points[2].x(),
      points[2].y(),
      points[2].z());
  }

  static bool shouldQuoteMaterialName(const auto& materialName)
  {
    return materialName.empty()
           || materialName.find_first_of("\"\\ \t") != std::string::npos;
  }

  static std::string quoteMaterialName(const auto& materialName)
  {
    return fmt::format(R"("{}")", kdl::str_escape(materialName, R"(")"));
  }

  void writeMaterialInfo(std::ostream& stream, const BrushFace& face) const
  {
    const auto& materialName =
      face.materialName().empty() ? BrushFace::NoMaterialName : face.materialName();

    const auto& uvAttributes = face.uvAttributes();

    fmt::format_to(
      std::ostreambuf_iterator<char>{stream},
      " {} {} {} {} {} {}",
      shouldQuoteMaterialName(materialName) ? quoteMaterialName(materialName)
                                            : materialName,
      uvAttributes.offset.x(),
      uvAttributes.offset.y(),
      uvAttributes.rotation,
      uvAttributes.scale.x(),
      uvAttributes.scale.y());
  }

  void writeValveMaterialInfo(std::ostream& stream, const BrushFace& face) const
  {
    const auto& materialName =
      face.materialName().empty() ? BrushFace::NoMaterialName : face.materialName();
    const auto uAxis = face.uAxis();
    const auto vAxis = face.vAxis();
    const auto& uvAttributes = face.uvAttributes();

    fmt::format_to(
      std::ostreambuf_iterator<char>{stream},
      " {} [ {} {} {} {} ] [ {} {} {} {} ] {} {} {}",
      shouldQuoteMaterialName(materialName) ? quoteMaterialName(materialName)
                                            : materialName,

      uAxis.x(),
      uAxis.y(),
      uAxis.z(),
      uvAttributes.offset.x(),

      vAxis.x(),
      vAxis.y(),
      vAxis.z(),
      uvAttributes.offset.y(),

      uvAttributes.rotation,
      uvAttributes.scale.x(),
      uvAttributes.scale.y());
  }
};

class Quake2FileSerializer : public QuakeFileSerializer
{
public:
  using QuakeFileSerializer::QuakeFileSerializer;

private:
  void doWriteBrushFace(std::ostream& stream, const BrushFace& face) const override
  {
    writeFacePoints(stream, face);
    writeMaterialInfo(stream, face);

    if (!face.surfaceAttributes().empty())
    {
      writeSurfaceAttributes(stream, face);
    }

    fmt::format_to(std::ostreambuf_iterator<char>{stream}, "\n");
  }

protected:
  void writeSurfaceAttributes(std::ostream& stream, const BrushFace& face) const
  {
    fmt::format_to(
      std::ostreambuf_iterator<char>{stream},
      " {} {} {}",
      face.resolvedSurfaceContents(),
      face.resolvedSurfaceFlags(),
      face.resolvedSurfaceValue());
  }
};

class Quake2ValveFileSerializer : public Quake2FileSerializer
{
public:
  using Quake2FileSerializer::Quake2FileSerializer;

private:
  void doWriteBrushFace(std::ostream& stream, const BrushFace& face) const override
  {
    writeFacePoints(stream, face);
    writeValveMaterialInfo(stream, face);

    if (!face.surfaceAttributes().empty())
    {
      writeSurfaceAttributes(stream, face);
    }

    fmt::format_to(std::ostreambuf_iterator<char>{stream}, "\n");
  }
};

class DaikatanaFileSerializer : public Quake2FileSerializer
{
public:
  using Quake2FileSerializer::Quake2FileSerializer;

private:
  void doWriteBrushFace(std::ostream& stream, const BrushFace& face) const override
  {
    writeFacePoints(stream, face);
    writeMaterialInfo(stream, face);

    if (!face.surfaceAttributes().empty())
    {
      writeSurfaceAttributes(stream, face);
    }
    if (face.surfaceAttributes().color)
    {
      writeSurfaceColor(stream, face);
    }

    fmt::format_to(std::ostreambuf_iterator<char>{stream}, "\n");
  }

protected:
  void writeSurfaceColor(std::ostream& stream, const BrushFace& face) const
  {
    if (const auto color = face.resolvedColor())
    {
      stream << " " << color->to<RgbB>().toString();
    }
  }
};

class Hexen2FileSerializer : public QuakeFileSerializer
{
public:
  using QuakeFileSerializer::QuakeFileSerializer;

private:
  void doWriteBrushFace(std::ostream& stream, const BrushFace& face) const override
  {
    writeFacePoints(stream, face);
    writeMaterialInfo(stream, face);
    fmt::format_to(
      std::ostreambuf_iterator<char>{stream}, " 0\n"); // extra value written here
  }
};

class ValveFileSerializer : public QuakeFileSerializer
{
public:
  using QuakeFileSerializer::QuakeFileSerializer;

private:
  void doWriteBrushFace(std::ostream& stream, const BrushFace& face) const override
  {
    writeFacePoints(stream, face);
    writeValveMaterialInfo(stream, face);
    fmt::format_to(std::ostreambuf_iterator<char>{stream}, "\n");
  }
};

/**
 * Writes the Valve 220 format that RBDOOM-3-BFG reads for maps without a "Version" line.
 *
 * Faces are written without Quake 2 surface attributes because the engine ignores them.
 * Patches are written with quoted material names, as the engine writes them, but without
 * the textures/ prefix, which the engine adds when reading a patch. Patches with explicit
 * subdivisions are written as patchDef3, all others as patchDef2.
 *
 * Patch material names are written between quotes verbatim, without escaping, because the
 * engine reads them without escape sequences: an escaped name would alias another
 * material or break the file. A name containing a quotation mark cannot be written so
 * that the engine can read it.
 */
class Doom3ValveFileSerializer : public ValveFileSerializer
{
public:
  using ValveFileSerializer::ValveFileSerializer;

private:
  PrecomputedString doWritePatch(const BezierPatch& patch) const override
  {
    size_t lineCount = 0u;
    auto stream = std::stringstream{};

    const auto& explicitSubdivisions = patch.explicitSubdivisions();

    fmt::format_to(std::ostreambuf_iterator<char>{stream}, "{{\n");
    ++lineCount;
    fmt::format_to(
      std::ostreambuf_iterator<char>{stream},
      "{}\n",
      explicitSubdivisions ? "patchDef3" : "patchDef2");
    ++lineCount;
    fmt::format_to(std::ostreambuf_iterator<char>{stream}, "{{\n");
    ++lineCount;
    fmt::format_to(
      std::ostreambuf_iterator<char>{stream}, "\"{}\"\n", patch.materialName());
    ++lineCount;
    if (explicitSubdivisions)
    {
      fmt::format_to(
        std::ostreambuf_iterator<char>{stream},
        "( {} {} {} {} 0 0 0 )\n",
        patch.pointRowCount(),
        patch.pointColumnCount(),
        explicitSubdivisions->horizontal,
        explicitSubdivisions->vertical);
    }
    else
    {
      fmt::format_to(
        std::ostreambuf_iterator<char>{stream},
        "( {} {} 0 0 0 )\n",
        patch.pointRowCount(),
        patch.pointColumnCount());
    }
    ++lineCount;
    fmt::format_to(std::ostreambuf_iterator<char>{stream}, "(\n");
    ++lineCount;

    for (size_t row = 0u; row < patch.pointRowCount(); ++row)
    {
      fmt::format_to(std::ostreambuf_iterator<char>{stream}, "( ");
      for (size_t col = 0u; col < patch.pointColumnCount(); ++col)
      {
        const auto& p = patch.controlPoint(row, col);
        fmt::format_to(
          std::ostreambuf_iterator<char>{stream},
          "( {} {} {} {} {} ) ",
          p[0],
          p[1],
          p[2],
          p[3],
          p[4]);
      }
      fmt::format_to(std::ostreambuf_iterator<char>{stream}, ")\n");
      ++lineCount;
    }

    fmt::format_to(std::ostreambuf_iterator<char>{stream}, ")\n");
    ++lineCount;
    fmt::format_to(std::ostreambuf_iterator<char>{stream}, "}}\n");
    ++lineCount;
    fmt::format_to(std::ostreambuf_iterator<char>{stream}, "}}\n");
    ++lineCount;

    return {stream.str(), lineCount};
  }
};

namespace
{

template <typename Sink>
std::unique_ptr<NodeSerializer> createSerializerWithSink(
  const MapFormat format, Sink& sink)
{
  switch (format)
  {
  case MapFormat::Standard:
    return std::make_unique<QuakeFileSerializer>(format, sink);
  case MapFormat::Quake2:
    // TODO 2427: Implement Quake3 serializers and use them
  case MapFormat::Quake3:
  case MapFormat::Quake3_Legacy:
    return std::make_unique<Quake2FileSerializer>(format, sink);
  case MapFormat::Quake2_Valve:
  case MapFormat::Quake3_Valve:
    return std::make_unique<Quake2ValveFileSerializer>(format, sink);
  case MapFormat::Daikatana:
    return std::make_unique<DaikatanaFileSerializer>(format, sink);
  case MapFormat::Valve:
    return std::make_unique<ValveFileSerializer>(format, sink);
  case MapFormat::Doom3_Valve:
    return std::make_unique<Doom3ValveFileSerializer>(format, sink);
  case MapFormat::Hexen2:
    return std::make_unique<Hexen2FileSerializer>(format, sink);
  case MapFormat::Unknown:
    contract_assert(false);
    switchDefault();
  }
}

} // namespace

std::unique_ptr<NodeSerializer> MapFileSerializer::create(
  const MapFormat format, std::ostream& stream)
{
  return createSerializerWithSink(format, stream);
}

std::unique_ptr<NodeSerializer> MapFileSerializer::createSnapshot(
  const MapFormat format, SerializedMapSnapshot& snapshot)
{
  return createSerializerWithSink(format, snapshot);
}

MapFileSerializer::MapFileSerializer(const MapFormat format, std::ostream& stream)
  : m_line{1}
  , m_format{format}
  , m_stream{&stream}
  , m_snapshot{nullptr}
{
}

MapFileSerializer::MapFileSerializer(
  const MapFormat format, SerializedMapSnapshot& snapshot)
  : m_line{1}
  , m_format{format}
  , m_stream{nullptr}
  , m_snapshot{&snapshot}
{
}

void MapFileSerializer::emitTransient(const std::string_view text)
{
  if (m_snapshot)
  {
    m_snapshot->appendTransient(text);
  }
  else
  {
    m_stream->write(text.data(), static_cast<std::streamsize>(text.size()));
  }
}

void MapFileSerializer::emitOwned(const std::shared_ptr<const std::string>& text)
{
  if (!text || text->empty())
  {
    return;
  }
  if (m_snapshot)
  {
    m_snapshot->appendOwned(text);
  }
  else
  {
    m_stream->write(text->data(), static_cast<std::streamsize>(text->size()));
  }
}

void MapFileSerializer::doBeginFile(
  const std::vector<const Node*>& rootNodes, kdl::task_manager& taskManager)
{
  // collect only uncached (or wrong-format) nodes
  auto nodesToSerialize = std::vector<std::variant<const BrushNode*, const PatchNode*>>{};
  nodesToSerialize.reserve(rootNodes.size());

  const auto isUncached = [this](const Node& node) {
    const auto& cache = node.serializedCache();
    return !cache || cache->format != m_format;
  };

  Node::visitAll(
    rootNodes,
    kdl::overload(
      [](auto&& thisLambda, const WorldNode& worldNode) {
        worldNode.visitChildren(thisLambda);
      },
      [](auto&& thisLambda, const LayerNode& layerNode) {
        layerNode.visitChildren(thisLambda);
      },
      [](auto&& thisLambda, const GroupNode& groupNode) {
        groupNode.visitChildren(thisLambda);
      },
      [](auto&& thisLambda, const EntityNode& entityNode) {
        entityNode.visitChildren(thisLambda);
      },
      [&](const BrushNode& brushNode) {
        if (isUncached(brushNode))
        {
          nodesToSerialize.emplace_back(&brushNode);
        }
      },
      [&](const PatchNode& patchNode) {
        if (isUncached(patchNode))
        {
          nodesToSerialize.emplace_back(&patchNode);
        }
      }));

  if (nodesToSerialize.empty())
  {
    return;
  }

  // serialize uncached brushes/patches in chunked parallel batches
  using Entry = std::pair<const Node*, std::pair<std::shared_ptr<const std::string>, size_t>>;
  const size_t total = nodesToSerialize.size();
  const size_t maxChunks = std::max<size_t>(
    1u,
    std::min<size_t>(
      64u, static_cast<size_t>(std::thread::hardware_concurrency()) * 2u));
  const size_t chunkCount =
    std::clamp<size_t>((total + 63u) / 64u, 1u, maxChunks);
  const size_t chunkSize = (total + chunkCount - 1u) / chunkCount;

  std::vector<std::pair<size_t, size_t>> ranges;
  ranges.reserve(chunkCount);
  for (size_t begin = 0u; begin < total; begin += chunkSize)
  {
    ranges.emplace_back(begin, std::min(begin + chunkSize, total));
  }

  auto tasks = ranges | std::views::transform([&](const auto range) {
                 return std::function{[&, range]() {
                   std::vector<Entry> chunk;
                   chunk.reserve(range.second - range.first);
                   for (size_t i = range.first; i < range.second; ++i)
                   {
                     std::visit(
                       kdl::overload(
                         [&](const BrushNode* brushNode) {
                           auto pre = writeBrushFaces(brushNode->brush());
                           chunk.emplace_back(
                             brushNode,
                             std::pair{
                               std::make_shared<const std::string>(std::move(pre.string)),
                               pre.lineCount});
                         },
                         [&](const PatchNode* patchNode) {
                           auto pre = doWritePatch(patchNode->patch());
                           chunk.emplace_back(
                             patchNode,
                             std::pair{
                               std::make_shared<const std::string>(std::move(pre.string)),
                               pre.lineCount});
                         }),
                       nodesToSerialize[i]);
                   }
                   return chunk;
                 }};
               });

  for (auto& chunk : taskManager.run_tasks_and_wait(std::move(tasks)))
  {
    for (auto& [node, serialized] : chunk)
    {
      node->setSerializedCache(m_format, std::move(serialized.first), serialized.second);
    }
  }
}

void MapFileSerializer::doEndFile() {}

void MapFileSerializer::doBeginEntity(const Node& /* node */)
{
  fmt::memory_buffer buf;
  fmt::format_to(std::back_inserter(buf), "// entity {}\n", entityNo());
  ++m_line;
  m_startLineStack.push_back(m_line);
  fmt::format_to(std::back_inserter(buf), "{{\n");
  ++m_line;
  emitTransient(std::string_view{buf.data(), buf.size()});
}

void MapFileSerializer::doEndEntity(const Node& node)
{
  emitTransient("}\n");
  ++m_line;
  setFilePosition(node);
}

void MapFileSerializer::doEntityProperty(const EntityProperty& attribute)
{
  fmt::memory_buffer buf;
  fmt::format_to(
    std::back_inserter(buf),
    "\"{}\" \"{}\"\n",
    escapeEntityProperties(attribute.key()),
    escapeEntityProperties(attribute.value()));
  emitTransient(std::string_view{buf.data(), buf.size()});
  ++m_line;
}

void MapFileSerializer::doEntityPropertiesBlock(
  const Node& node, const std::vector<EntityProperty>& properties)
{
  if (stripTbProperties() || dynamic_cast<const WorldNode*>(&node) != nullptr)
  {
    entityProperties(properties);
    return;
  }

  if (const auto& cache = node.serializedCache(); cache && cache->format == m_format)
  {
    emitOwned(cache->text);
    m_line += cache->lineCount;
    return;
  }

  std::string block;
  for (const auto& attribute : properties)
  {
    fmt::format_to(
      std::back_inserter(block),
      "\"{}\" \"{}\"\n",
      escapeEntityProperties(attribute.key()),
      escapeEntityProperties(attribute.value()));
  }

  const size_t lines = properties.size();
  auto shared = std::make_shared<const std::string>(std::move(block));
  node.setSerializedCache(m_format, shared, lines);
  emitOwned(shared);
  m_line += lines;
}

void MapFileSerializer::doBrush(const BrushNode& brushNode)
{
  fmt::memory_buffer header;
  fmt::format_to(std::back_inserter(header), "// brush {}\n", brushNo());
  ++m_line;
  m_startLineStack.push_back(m_line);
  fmt::format_to(std::back_inserter(header), "{{\n");
  ++m_line;
  emitTransient(std::string_view{header.data(), header.size()});

  const auto& cache = brushNode.serializedCache();
  contract_assert(cache.has_value() && cache->format == m_format);

  emitOwned(cache->text);
  m_line += cache->lineCount;

  emitTransient("}\n");
  ++m_line;
  setFilePosition(brushNode);
}

void MapFileSerializer::doBrushFace(const BrushFace& face)
{
  const size_t lines = 1u;
  if (m_snapshot)
  {
    std::stringstream ss;
    doWriteBrushFace(ss, face);
    emitTransient(ss.str());
  }
  else
  {
    doWriteBrushFace(*m_stream, face);
  }
  face.setFilePosition(m_line, lines);
  m_line += lines;
}

void MapFileSerializer::doPatch(const PatchNode& patchNode)
{
  fmt::memory_buffer header;
  fmt::format_to(std::back_inserter(header), "// brush {}\n", brushNo());
  ++m_line;
  m_startLineStack.push_back(m_line);
  emitTransient(std::string_view{header.data(), header.size()});

  const auto& cache = patchNode.serializedCache();
  contract_assert(cache.has_value() && cache->format == m_format);

  emitOwned(cache->text);
  m_line += cache->lineCount;

  setFilePosition(patchNode);
}

void MapFileSerializer::setFilePosition(const Node& node)
{
  const auto start = startLine();
  node.setFilePosition(start, m_line - start);
}

size_t MapFileSerializer::startLine()
{
  contract_pre(!m_startLineStack.empty());

  const auto result = m_startLineStack.back();
  m_startLineStack.pop_back();
  return result;
}

/**
 * Threadsafe
 */
MapFileSerializer::PrecomputedString MapFileSerializer::writeBrushFaces(
  const Brush& brush) const
{
  auto stream = std::stringstream{};
  for (const auto& face : brush.faces())
  {
    doWriteBrushFace(stream, face);
  }
  return {stream.str(), brush.faces().size()};
}

MapFileSerializer::PrecomputedString MapFileSerializer::doWritePatch(
  const BezierPatch& patch) const
{
  size_t lineCount = 0u;
  auto stream = std::stringstream{};

  fmt::format_to(std::ostreambuf_iterator<char>{stream}, "{{\n");
  ++lineCount;
  fmt::format_to(std::ostreambuf_iterator<char>{stream}, "patchDef2\n");
  ++lineCount;
  fmt::format_to(std::ostreambuf_iterator<char>{stream}, "{{\n");
  ++lineCount;
  fmt::format_to(std::ostreambuf_iterator<char>{stream}, "{}\n", patch.materialName());
  ++lineCount;
  fmt::format_to(
    std::ostreambuf_iterator<char>{stream},
    "( {} {} 0 0 0 )\n",
    patch.pointRowCount(),
    patch.pointColumnCount());
  ++lineCount;
  fmt::format_to(std::ostreambuf_iterator<char>{stream}, "(\n");
  ++lineCount;

  for (size_t row = 0u; row < patch.pointRowCount(); ++row)
  {
    fmt::format_to(std::ostreambuf_iterator<char>{stream}, "( ");
    for (size_t col = 0u; col < patch.pointColumnCount(); ++col)
    {
      const auto& p = patch.controlPoint(row, col);
      fmt::format_to(
        std::ostreambuf_iterator<char>{stream},
        "( {} {} {} {} {} ) ",
        p[0],
        p[1],
        p[2],
        p[3],
        p[4]);
    }
    fmt::format_to(std::ostreambuf_iterator<char>{stream}, ")\n");
    ++lineCount;
  }

  fmt::format_to(std::ostreambuf_iterator<char>{stream}, ")\n");
  ++lineCount;
  fmt::format_to(std::ostreambuf_iterator<char>{stream}, "}}\n");
  ++lineCount;
  fmt::format_to(std::ostreambuf_iterator<char>{stream}, "}}\n");
  ++lineCount;

  return {stream.str(), lineCount};
}

} // namespace tb::mdl
