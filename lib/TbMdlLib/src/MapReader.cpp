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

#include "mdl/MapReader.h"

#include "base/Error.h" // IWYU pragma: keep
#include "base/FileLocation.h"
#include "base/Logger.h"
#include "base/ParserStatus.h"
#include "base/Uuid.h"
#include "mdl/BrushFace.h"
#include "mdl/BrushNode.h"
#include "mdl/Entity.h"
#include "mdl/EntityNode.h"
#include "mdl/EntityProperties.h"
#include "mdl/GroupNode.h"
#include "mdl/LayerNode.h"
#include "mdl/LockState.h"
#include "mdl/MapFormat.h"
#include "mdl/PatchNode.h"
#include "mdl/VisibilityState.h"
#include "mdl/WorldNode.h"

#include "kd/contracts.h"
#include "kd/result.h"
#include "kd/string_format.h"
#include "kd/string_utils.h"
#include "kd/task_manager.h"

#include "vm/mat_io.h"

#include <fmt/format.h>
#include <fmt/ostream.h>

#include <algorithm>
#include <atomic>
#include <limits>
#include <optional>
#include <ostream>
#include <ranges>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace tb::mdl
{

namespace
{

template <typename T>
auto getFilePosition(const T& info)
{
  const auto startLine = info.startLocation.line;
  const auto lineCount = info.endLocation->line - startLine + 1;
  return std::tuple{startLine, lineCount};
}

constexpr size_t ParallelParseMinBytes = 65536u;

struct ScannedEntitySpan
{
  size_t startOffset = 0u;
  size_t headerEndOffset = 0u; // offset of first child '{' or entity's closing '}'
  size_t startLine = 1u;
  size_t startColumn = 1u;
  FileLocation endLocation{};
  size_t objectInfoIndex = 0u;
};

struct ScannedObjectSpan
{
  size_t startOffset = 0u;
  size_t endOffset = 0u; // 1 past closing '}'
  size_t startLine = 1u;
  size_t startColumn = 1u;
  std::optional<size_t> entityInfoIndex;
  size_t objectInfoIndex = 0u;
};

struct StructuralScanResult
{
  bool valid = false;
  bool cancelled = false;
  std::vector<ScannedEntitySpan> entities;
  std::vector<ScannedObjectSpan> objects;
  size_t totalObjectInfos = 0u;
};

inline void advanceScannerChar(
  const std::string_view src, size_t& pos, size_t& line, size_t& column)
{
  const char ch = src[pos];
  if (ch == '\r')
  {
    if (pos + 1u < src.size() && src[pos + 1u] == '\n')
    {
      ++column;
    }
    else
    {
      ++line;
      column = 1u;
    }
  }
  else if (ch == '\n')
  {
    ++line;
    column = 1u;
  }
  else
  {
    ++column;
  }
  ++pos;
}

inline void skipScannerComment(
  const std::string_view src, size_t& pos, size_t& line, size_t& column)
{
  while (pos < src.size())
  {
    const char ch = src[pos];
    if (ch == '\n' || ch == '\r')
    {
      break;
    }
    advanceScannerChar(src, pos, line, column);
  }
}

StructuralScanResult scanMapStructure(
  const std::string_view src,
  const bool topLevelEntities,
  const std::atomic<bool>* cancelFlag)
{
  StructuralScanResult result;
  size_t pos = 0u;
  size_t line = 1u;
  size_t column = 1u;
  int depth = 0;
  bool seenChildInEntity = false;
  size_t currentEntityIdx = 0u;
  size_t currentEntityObjInfoIdx = 0u;
  ScannedObjectSpan currentObject{};
  size_t nextProgressCheck = 65536u;

  const size_t n = src.size();
  while (pos < n)
  {
    if (pos >= nextProgressCheck)
    {
      if (cancelFlag && cancelFlag->load(std::memory_order_relaxed))
      {
        result.cancelled = true;
        return result;
      }
      nextProgressCheck = pos + 65536u;
    }

    const char ch = src[pos];
    if (ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r')
    {
      advanceScannerChar(src, pos, line, column);
      continue;
    }

    if (ch == '/')
    {
      if (pos + 1u < n && src[pos + 1u] == '/')
      {
        if (pos + 3u < n && src[pos + 2u] == '/' && src[pos + 3u] == ' ')
        {
          return result; // invalid -> falls back to serial StandardMapParser
        }
        advanceScannerChar(src, pos, line, column);
        advanceScannerChar(src, pos, line, column);
        skipScannerComment(src, pos, line, column);
        continue;
      }
      if (depth < (topLevelEntities ? 2 : 1))
      {
        return result;
      }
      advanceScannerChar(src, pos, line, column);
      continue;
    }

    if (ch == ';')
    {
      advanceScannerChar(src, pos, line, column);
      skipScannerComment(src, pos, line, column);
      continue;
    }

    if (ch == '"')
    {
      if (topLevelEntities && depth == 1 && seenChildInEntity)
      {
        return result;
      }
      if (depth == 0)
      {
        return result;
      }
      advanceScannerChar(src, pos, line, column);
      bool escaped = false;
      bool closed = false;
      while (pos < n)
      {
        const char qc = src[pos];
        if (qc == '\n' || qc == '\r')
        {
          return result;
        }
        if (qc == '"' && !escaped)
        {
          advanceScannerChar(src, pos, line, column);
          closed = true;
          break;
        }
        escaped = (qc == '\\') ? !escaped : false;
        advanceScannerChar(src, pos, line, column);
      }
      if (!closed)
      {
        return result;
      }
      continue;
    }

    if (ch == '{')
    {
      if (topLevelEntities)
      {
        if (depth == 0)
        {
          currentEntityIdx = result.entities.size();
          currentEntityObjInfoIdx = result.totalObjectInfos++;
          result.entities.push_back(
            ScannedEntitySpan{pos, pos, line, column, FileLocation{}, currentEntityObjInfoIdx});
          seenChildInEntity = false;
          depth = 1;
        }
        else if (depth == 1)
        {
          if (!seenChildInEntity)
          {
            result.entities[currentEntityIdx].headerEndOffset = pos;
            seenChildInEntity = true;
          }
          currentObject = ScannedObjectSpan{
            pos, 0u, line, column, currentEntityObjInfoIdx, result.totalObjectInfos++};
          depth = 2;
        }
        else if (depth == 2)
        {
          depth = 3;
        }
        else
        {
          return result;
        }
      }
      else
      {
        if (depth == 0)
        {
          currentObject = ScannedObjectSpan{
            pos, 0u, line, column, std::nullopt, result.totalObjectInfos++};
          depth = 1;
        }
        else if (depth == 1)
        {
          depth = 2;
        }
        else
        {
          return result;
        }
      }
      advanceScannerChar(src, pos, line, column);
      continue;
    }

    if (ch == '}')
    {
      if (topLevelEntities)
      {
        if (depth == 1)
        {
          if (!seenChildInEntity)
          {
            result.entities[currentEntityIdx].headerEndOffset = pos;
          }
          result.entities[currentEntityIdx].endLocation = FileLocation{line, column};
          depth = 0;
        }
        else if (depth == 2)
        {
          advanceScannerChar(src, pos, line, column);
          currentObject.endOffset = pos;
          result.objects.push_back(currentObject);
          depth = 1;
          continue;
        }
        else if (depth == 3)
        {
          depth = 2;
        }
        else
        {
          return result;
        }
      }
      else
      {
        if (depth == 1)
        {
          advanceScannerChar(src, pos, line, column);
          currentObject.endOffset = pos;
          result.objects.push_back(currentObject);
          depth = 0;
          continue;
        }
        else if (depth == 2)
        {
          depth = 1;
        }
        else
        {
          return result;
        }
      }
      advanceScannerChar(src, pos, line, column);
      continue;
    }

    if (depth < (topLevelEntities ? 2 : 1))
    {
      return result;
    }
    advanceScannerChar(src, pos, line, column);
  }

  if (depth != 0)
  {
    return result;
  }

  result.valid = true;
  return result;
}

class BufferedParserStatus : public ParserStatus
{
public:
  struct Message
  {
    LogLevel level;
    std::string text;
  };

  std::vector<Message> messages;

  explicit BufferedParserStatus(Logger& nullLogger)
    : ParserStatus{nullLogger, ""}
  {
  }

private:
  void doProgress(double) override {}
  void doLog(const LogLevel level, const std::string& str) override
  {
    messages.push_back(Message{level, str});
  }
};

class ChunkObjectParser : public StandardMapParser
{
private:
  std::optional<MapReader::BrushInfo> m_currentBrush;
  std::optional<MapReader::PatchInfo> m_currentPatch;
  std::optional<size_t> m_entityInfoIndex;

public:
  ChunkObjectParser(const MapFormat sourceFormat, const MapFormat targetFormat)
    : StandardMapParser{"", sourceFormat, targetFormat}
  {
  }

  void parseSpan(
    const std::string_view slice,
    const ScannedObjectSpan& span,
    ParserStatus& status,
    std::optional<MapReader::ObjectInfo>& out)
  {
    m_currentBrush.reset();
    m_currentPatch.reset();
    m_entityInfoIndex = span.entityInfoIndex;

    resetSource(slice, span.startLine, span.startColumn);
    parseSingleObject(status);

    if (m_currentBrush)
    {
      out.emplace(MapReader::BrushInfo{std::move(*m_currentBrush)});
    }
    else if (m_currentPatch)
    {
      out.emplace(MapReader::PatchInfo{std::move(*m_currentPatch)});
    }
  }

private:
  void onBeginEntity(
    const FileLocation&, std::vector<EntityProperty>, ParserStatus&) override
  {
    contract_assert(false);
  }

  void onEndEntity(const FileLocation&, ParserStatus&) override { contract_assert(false); }

  void onBeginBrush(const FileLocation& location, ParserStatus&) override
  {
    m_currentBrush.emplace(
      MapReader::BrushInfo{{}, location, std::nullopt, m_entityInfoIndex});
  }

  void onEndBrush(const FileLocation& endLocation, ParserStatus&) override
  {
    contract_pre(m_currentBrush.has_value());
    m_currentBrush->endLocation = endLocation;
  }

  void onStandardBrushFace(
    const FileLocation& location,
    const MapFormat targetMapFormat,
    const vm::vec3d& point1,
    const vm::vec3d& point2,
    const vm::vec3d& point3,
    std::string materialName,
    const UvAttributes& uvAttributes,
    const SurfaceAttributes& surfaceAttributes,
    ParserStatus& status) override
  {
    BrushFace::createFromStandard(
      point1,
      point2,
      point3,
      std::move(materialName),
      uvAttributes,
      surfaceAttributes,
      targetMapFormat)
      | kdl::transform([&](auto face) {
          face.setFilePosition(location.line, location.column.value_or(1));
          contract_pre(m_currentBrush.has_value());
          m_currentBrush->faces.push_back(std::move(face));
        })
      | kdl::transform_error(
        [&](auto e) { status.error(location, fmt::format("Skipping face: {}", e.msg)); });
  }

  void onValveBrushFace(
    const FileLocation& location,
    const MapFormat targetMapFormat,
    const vm::vec3d& point1,
    const vm::vec3d& point2,
    const vm::vec3d& point3,
    std::string materialName,
    const UvAttributes& uvAttributes,
    const SurfaceAttributes& surfaceAttributes,
    const vm::vec3d& uAxis,
    const vm::vec3d& vAxis,
    ParserStatus& status) override
  {
    BrushFace::createFromValve(
      point1,
      point2,
      point3,
      std::move(materialName),
      uvAttributes,
      surfaceAttributes,
      uAxis,
      vAxis,
      targetMapFormat)
      | kdl::transform([&](BrushFace&& face) {
          face.setFilePosition(location.line, location.column.value_or(1));
          contract_pre(m_currentBrush.has_value());
          m_currentBrush->faces.push_back(std::move(face));
        })
      | kdl::transform_error(
        [&](auto e) { status.error(location, fmt::format("Skipping face: {}", e.msg)); });
  }

  void onPatch(
    const FileLocation& startLocation,
    const FileLocation& endLocation,
    MapFormat,
    const size_t rowCount,
    const size_t columnCount,
    std::vector<vm::vec<double, 5>> controlPoints,
    std::string materialName,
    std::optional<PatchSubdivisions> explicitSubdivisions,
    ParserStatus&) override
  {
    m_currentPatch.emplace(MapReader::PatchInfo{
      rowCount,
      columnCount,
      std::move(controlPoints),
      std::move(materialName),
      std::move(explicitSubdivisions),
      startLocation,
      endLocation,
      m_entityInfoIndex});
  }
};

struct ChunkParseOutput
{
  bool cancelled = false;
  std::optional<std::string> error;
  std::vector<BufferedParserStatus::Message> messages;
};

void replayBufferedMessages(
  ParserStatus& status, const std::vector<BufferedParserStatus::Message>& messages)
{
  for (const auto& msg : messages)
  {
    switch (msg.level)
    {
    case LogLevel::Debug:
      status.debug(msg.text);
      break;
    case LogLevel::Info:
      status.info(msg.text);
      break;
    case LogLevel::Warn:
      status.warn(msg.text);
      break;
    case LogLevel::Error:
      status.error(msg.text);
      break;
    }
  }
}

Result<void> runParallelObjectSpans(
  const std::string_view sourceStr,
  const MapFormat sourceFormat,
  const MapFormat targetFormat,
  const std::vector<ScannedObjectSpan>& objects,
  std::vector<std::optional<MapReader::ObjectInfo>>& parsedSlots,
  ParserStatus& status,
  kdl::task_manager& taskManager,
  const MapReadProgress& progress)
{
  if (objects.empty())
  {
    return kdl::void_success;
  }

  const size_t maxWorkers =
    std::max<size_t>(1u, static_cast<size_t>(std::thread::hardware_concurrency()) * 2u);
  const size_t chunkCount =
    std::clamp<size_t>((objects.size() + 127u) / 128u, 1u, maxWorkers);
  const size_t chunkSize = (objects.size() + chunkCount - 1u) / chunkCount;

  std::vector<std::pair<size_t, size_t>> ranges;
  ranges.reserve(chunkCount);
  for (size_t begin = 0u; begin < objects.size(); begin += chunkSize)
  {
    ranges.emplace_back(begin, std::min(begin + chunkSize, objects.size()));
  }

  std::atomic<size_t> completedChunks = 0u;
  auto tasks = ranges | std::views::transform([&](const auto range) {
                 return std::function{[&, range]() -> ChunkParseOutput {
                   ChunkParseOutput output;
                   NullLogger nullLogger;
                   BufferedParserStatus bufferedStatus{nullLogger};
                   ChunkObjectParser parser{sourceFormat, targetFormat};

                   try
                   {
                     for (size_t i = range.first; i < range.second; ++i)
                     {
                       if (
                         (i & 63u) == 0u && progress.cancelFlag
                         && progress.cancelFlag->load(std::memory_order_relaxed))
                       {
                         output.cancelled = true;
                         break;
                       }
                       const auto& span = objects[i];
                       parser.parseSpan(
                         sourceStr.substr(span.startOffset, span.endOffset - span.startOffset),
                         span,
                         bufferedStatus,
                         parsedSlots[span.objectInfoIndex]);
                     }
                   }
                   catch (const ParserException& e)
                   {
                     output.error = e.what();
                   }

                   output.messages = std::move(bufferedStatus.messages);
                   const size_t done =
                     completedChunks.fetch_add(1u, std::memory_order_relaxed) + 1u;
                   if (progress.onProgress)
                   {
                     const int pct =
                       15 + static_cast<int>((done * 20u) / ranges.size());
                     progress.onProgress(pct);
                   }
                   return output;
                 }};
               });

  auto results = taskManager.run_tasks_and_wait(std::move(tasks));
  for (const auto& res : results)
  {
    if (res.cancelled)
    {
      return Error{"Cancelled"};
    }
    if (res.error)
    {
      return Error{*res.error};
    }
  }
  for (const auto& res : results)
  {
    replayBufferedMessages(status, res.messages);
  }
  return kdl::void_success;
}

void compactObjectInfos(
  std::vector<std::optional<MapReader::ObjectInfo>>& slots,
  std::vector<MapReader::ObjectInfo>& out)
{
  auto oldToNew =
    std::vector<size_t>(slots.size(), std::numeric_limits<size_t>::max());
  out.reserve(slots.size());

  const auto remapParent = [&](std::optional<size_t>& parentIndex) {
    if (parentIndex && *parentIndex < oldToNew.size())
    {
      const size_t mapped = oldToNew[*parentIndex];
      if (mapped != std::numeric_limits<size_t>::max())
      {
        *parentIndex = mapped;
        return;
      }
    }
    parentIndex.reset();
  };

  for (size_t i = 0u; i < slots.size(); ++i)
  {
    if (!slots[i])
    {
      continue;
    }
    oldToNew[i] = out.size();
    std::visit(
      kdl::overload(
        [](MapReader::EntityInfo&) {},
        [&](MapReader::BrushInfo& brushInfo) { remapParent(brushInfo.parentIndex); },
        [&](MapReader::PatchInfo& patchInfo) { remapParent(patchInfo.parentIndex); }),
      *slots[i]);
    out.push_back(std::move(*slots[i]));
  }
}

bool isCancelledError(
  const Result<void>& result, const std::atomic<bool>* cancelFlag)
{
  if (cancelFlag && cancelFlag->load(std::memory_order_relaxed))
  {
    return true;
  }
  return result.is_error() && std::get<Error>(result.error()).msg == "Cancelled";
}

} // namespace

MapReader::MapReader(
  const std::string_view str,
  const MapFormat sourceMapFormat,
  const MapFormat targetMapFormat,
  EntityPropertyConfig entityPropertyConfig)
  : StandardMapParser{str, sourceMapFormat, targetMapFormat}
  , m_sourceStr{str}
  , m_entityPropertyConfig{std::move(entityPropertyConfig)}
{
}

Result<void> MapReader::readEntities(
  const vm::bbox3d& worldBounds,
  ParserStatus& status,
  kdl::task_manager& taskManager,
  const MapReadProgress& progress)
{
  m_worldBounds = worldBounds;
  if (m_sourceStr.size() >= ParallelParseMinBytes)
  {
    auto scan = scanMapStructure(m_sourceStr, true, progress.cancelFlag);
    if (scan.cancelled)
    {
      return Error{"Cancelled"};
    }
    if (scan.valid)
    {
      if (progress.onProgress)
      {
        progress.onProgress(10);
      }

      std::vector<std::optional<ObjectInfo>> parsedSlots(scan.totalObjectInfos);
      bool fallbackToSerial = false;
      try
      {
        for (const auto& entitySpan : scan.entities)
        {
          if (
            progress.cancelFlag
            && progress.cancelFlag->load(std::memory_order_relaxed))
          {
            return Error{"Cancelled"};
          }
          const auto sliceLen = entitySpan.headerEndOffset - entitySpan.startOffset + 1u;
          resetSource(
            m_sourceStr.substr(entitySpan.startOffset, sliceLen),
            entitySpan.startLine,
            entitySpan.startColumn);
          auto properties = parseEntityHeaderProperties(status);
          parsedSlots[entitySpan.objectInfoIndex].emplace(EntityInfo{
            std::move(properties),
            FileLocation{entitySpan.startLine, entitySpan.startColumn},
            entitySpan.endLocation});
        }
      }
      catch (const ParserException&)
      {
        fallbackToSerial = true;
      }

      if (!fallbackToSerial)
      {
        if (progress.onProgress)
        {
          progress.onProgress(15);
        }

        auto parseResult = runParallelObjectSpans(
          m_sourceStr,
          m_sourceMapFormat,
          m_targetMapFormat,
          scan.objects,
          parsedSlots,
          status,
          taskManager,
          progress);
        if (parseResult.is_success())
        {
          compactObjectInfos(parsedSlots, m_objectInfos);
          return createNodes(status, taskManager, progress);
        }
        if (isCancelledError(parseResult, progress.cancelFlag))
        {
          return parseResult;
        }
      }

      m_objectInfos.clear();
      m_currentEntityInfo.reset();
      resetSource(m_sourceStr, 1u, 1u);
    }
  }

  return parseEntities(status)
         | kdl::and_then([&]() { return createNodes(status, taskManager, progress); });
}

Result<void> MapReader::readBrushes(
  const vm::bbox3d& worldBounds,
  ParserStatus& status,
  kdl::task_manager& taskManager,
  const MapReadProgress& progress)
{
  m_worldBounds = worldBounds;
  if (m_sourceStr.size() >= ParallelParseMinBytes)
  {
    auto scan = scanMapStructure(m_sourceStr, false, progress.cancelFlag);
    if (scan.cancelled)
    {
      return Error{"Cancelled"};
    }
    if (scan.valid)
    {
      std::vector<std::optional<ObjectInfo>> parsedSlots(scan.totalObjectInfos);
      auto parseResult = runParallelObjectSpans(
        m_sourceStr,
        m_sourceMapFormat,
        m_targetMapFormat,
        scan.objects,
        parsedSlots,
        status,
        taskManager,
        progress);
      if (parseResult.is_success())
      {
        compactObjectInfos(parsedSlots, m_objectInfos);
        return createNodes(status, taskManager, progress);
      }
      if (isCancelledError(parseResult, progress.cancelFlag))
      {
        return parseResult;
      }

      m_objectInfos.clear();
      m_currentEntityInfo.reset();
      resetSource(m_sourceStr, 1u, 1u);
    }
  }

  return parseBrushesOrPatches(status)
         | kdl::and_then([&]() { return createNodes(status, taskManager, progress); });
}

Result<void> MapReader::readBrushFaces(
  const vm::bbox3d& worldBounds, ParserStatus& status)
{
  m_worldBounds = worldBounds;
  return parseBrushFaces(status);
}

// implement MapParser interface

void MapReader::onBeginEntity(
  const FileLocation& location,
  std::vector<EntityProperty> properties,
  ParserStatus& /* status */)
{
  m_currentEntityInfo = m_objectInfos.size();
  m_objectInfos.emplace_back(EntityInfo{std::move(properties), location, std::nullopt});
}

void MapReader::onEndEntity(const FileLocation& endLocation, ParserStatus& /* status */)
{
  contract_pre(m_currentEntityInfo != std::nullopt);
  contract_pre(std::holds_alternative<EntityInfo>(m_objectInfos[*m_currentEntityInfo]));

  auto& entity = std::get<EntityInfo>(m_objectInfos[*m_currentEntityInfo]);
  entity.endLocation = endLocation;

  m_currentEntityInfo = std::nullopt;
}

void MapReader::onBeginBrush(const FileLocation& location, ParserStatus& /* status */)
{
  m_objectInfos.emplace_back(BrushInfo{{}, location, std::nullopt, m_currentEntityInfo});
}

void MapReader::onEndBrush(const FileLocation& endLocation, ParserStatus& /* status */)
{
  contract_pre(std::holds_alternative<BrushInfo>(m_objectInfos.back()));

  auto& brush = std::get<BrushInfo>(m_objectInfos.back());
  brush.endLocation = endLocation;
}

void MapReader::onStandardBrushFace(
  const FileLocation& location,
  const MapFormat targetMapFormat,
  const vm::vec3d& point1,
  const vm::vec3d& point2,
  const vm::vec3d& point3,
  std::string materialName,
  const UvAttributes& uvAttributes,
  const SurfaceAttributes& surfaceAttributes,
  ParserStatus& status)
{
  BrushFace::createFromStandard(
    point1,
    point2,
    point3,
    std::move(materialName),
    uvAttributes,
    surfaceAttributes,
    targetMapFormat)
    | kdl::transform([&](auto face) {
        face.setFilePosition(location.line, location.column.value_or(1));
        onBrushFace(std::move(face), status);
      })
    | kdl::transform_error(
      [&](auto e) { status.error(location, fmt::format("Skipping face: {}", e.msg)); });
}

void MapReader::onValveBrushFace(
  const FileLocation& location,
  const MapFormat targetMapFormat,
  const vm::vec3d& point1,
  const vm::vec3d& point2,
  const vm::vec3d& point3,
  std::string materialName,
  const UvAttributes& uvAttributes,
  const SurfaceAttributes& surfaceAttributes,
  const vm::vec3d& uAxis,
  const vm::vec3d& vAxis,
  ParserStatus& status)
{
  BrushFace::createFromValve(
    point1,
    point2,
    point3,
    std::move(materialName),
    uvAttributes,
    surfaceAttributes,
    uAxis,
    vAxis,
    targetMapFormat)
    | kdl::transform([&](BrushFace&& face) {
        face.setFilePosition(location.line, location.column.value_or(1));
        onBrushFace(std::move(face), status);
      })
    | kdl::transform_error(
      [&](auto e) { status.error(location, fmt::format("Skipping face: {}", e.msg)); });
}

void MapReader::onPatch(
  const FileLocation& startLocation,
  const FileLocation& endLocation,
  MapFormat,
  const size_t rowCount,
  const size_t columnCount,
  std::vector<vm::vec<double, 5>> controlPoints,
  std::string materialName,
  std::optional<PatchSubdivisions> explicitSubdivisions,
  ParserStatus&)
{
  m_objectInfos.emplace_back(PatchInfo{
    rowCount,
    columnCount,
    std::move(controlPoints),
    std::move(materialName),
    std::move(explicitSubdivisions),
    startLocation,
    endLocation,
    m_currentEntityInfo});
}

// helper methods

namespace
{
/** The type of a node's container. */
enum class ContainerType
{
  Layer,
  Group,
};

[[maybe_unused]] std::ostream& operator<<(std::ostream& lhs, const ContainerType rhs)
{
  switch (rhs)
  {
  case ContainerType::Layer:
    return lhs << "layer";
  case ContainerType::Group:
    return lhs << "group";
    switchDefault();
  }
}

/** Records the container of a group or entity node. */
struct ContainerInfo
{
  ContainerType type;
  IdType id;
};

/**
 * Represents the parent information stored in ObjectInfo, which is either the index of
 * the object info for the parent, or container info read from entity properties.
 */
using ParentInfo = std::variant<size_t, ContainerInfo>;

/** A linked group node has a missing or malformed transformation. */
struct MalformedTransformationIssue
{
  std::string transformationStr;
};

/** A group or entity node contained a malformed container ID. */
struct InvalidContainerId
{
  ContainerType type;
  std::string idStr;
};

/**
 * Records issues that occured during node creation. These issues did not prevent node
 * creation, but they must be logged nevertheless.
 */
using NodeIssue = std::variant<MalformedTransformationIssue, InvalidContainerId>;

/**
 * The data returned by the functions that create nodes.
 */
struct NodeInfo
{
  std::unique_ptr<Node> node;
  std::optional<ParentInfo> parentInfo;
  std::vector<NodeIssue> issues;
};

/** Records errors that occur during node creation. These errors did prevent node
 * creation. */
struct NodeError
{
  FileLocation location;
  std::string msg;
};

/** This is the result returned from functions that create nodes. */
using CreateNodeResult = Result<NodeInfo, NodeError>;

/**
 * Extracts container info (either a layer or a group ID) from the given entity properties
 * if present. In case of a malformed ID, an issue is added to the given vector of node
 * issues and an empty optional is returned.
 */
std::optional<ContainerInfo> extractContainerInfo(
  const std::vector<EntityProperty>& properties, std::vector<NodeIssue>& nodeIssues)
{
  if (const std::string& parentLayerIdStr =
        findEntityPropertyOrDefault(properties, EntityPropertyKeys::TbLayer);
      !kdl::str_is_blank(parentLayerIdStr))
  {
    if (const auto rawParentLayerId = kdl::str_to_long(parentLayerIdStr);
        rawParentLayerId && *rawParentLayerId >= 0)
    {
      const auto parentLayerId = static_cast<IdType>(*rawParentLayerId);
      return ContainerInfo{ContainerType::Layer, parentLayerId};
    }

    nodeIssues.emplace_back(InvalidContainerId{ContainerType::Layer, parentLayerIdStr});
  }
  else if (const std::string& parentGroupIdStr =
             findEntityPropertyOrDefault(properties, EntityPropertyKeys::TbGroup);
           !kdl::str_is_blank(parentGroupIdStr))
  {
    if (const auto rawParentGroupId = kdl::str_to_long(parentGroupIdStr);
        rawParentGroupId && *rawParentGroupId >= 0)
    {
      const auto parentGroupId = static_cast<IdType>(*rawParentGroupId);
      return ContainerInfo{ContainerType::Group, parentGroupId};
    }

    nodeIssues.emplace_back(InvalidContainerId{ContainerType::Group, parentGroupIdStr});
  }

  return std::nullopt;
}

/**
 * Creates a world node for the given entity info and configures its default layer
 * according to the information in the entity attributes.
 */
CreateNodeResult createWorldNode(
  MapReader::EntityInfo entityInfo,
  const EntityPropertyConfig& entityPropertyConfig,
  const MapFormat mapFormat)
{
  auto entity = Entity{std::move(entityInfo.properties)};
  auto worldNode = std::make_unique<WorldNode>(entityPropertyConfig, Entity{}, mapFormat);

  const auto [startLine, lineCount] = getFilePosition(entityInfo);
  worldNode->setFilePosition(startLine, lineCount);

  // handle default layer attributes, which are stored in worldspawn
  auto* defaultLayerNode = worldNode->defaultLayer();
  auto defaultLayer = defaultLayerNode->layer();
  if (const auto* colorStr = entity.property(EntityPropertyKeys::TbLayerColor))
  {
    Color::parse(*colorStr)
      | kdl::transform([&](const auto& color) { defaultLayer.setColor(color); })
      | kdl::ignore();
    entity.removeProperty(EntityPropertyKeys::TbLayerColor);
  }
  if (
    const auto* omitFromExportStr =
      entity.property(EntityPropertyKeys::TbLayerOmitFromExport))
  {
    if (*omitFromExportStr == EntityPropertyValues::LayerOmitFromExportValue)
    {
      defaultLayer.setOmitFromExport(true);
    }
    entity.removeProperty(EntityPropertyKeys::TbLayerOmitFromExport);
  }
  defaultLayerNode->setLayer(std::move(defaultLayer));

  if (const auto* lockedStr = entity.property(EntityPropertyKeys::TbLayerLocked))
  {
    if (*lockedStr == EntityPropertyValues::LayerLockedValue)
    {
      defaultLayerNode->setLockState(LockState::Locked);
    }
    entity.removeProperty(EntityPropertyKeys::TbLayerOmitFromExport);
  }
  if (const auto* hiddenStr = entity.property(EntityPropertyKeys::TbLayerHidden))
  {
    if (*hiddenStr == EntityPropertyValues::LayerHiddenValue)
    {
      defaultLayerNode->setVisibilityState(VisibilityState::Hidden);
    }
    entity.removeProperty(EntityPropertyKeys::TbLayerOmitFromExport);
  }

  worldNode->setEntity(std::move(entity));

  return NodeInfo{
    std::move(worldNode),
    {}, // parent info
    {}  // issues
  };
}

/**
 * Creates a layer node for the given entity info. Returns an error if the entity
 * attributes contain missing or invalid information.
 */
CreateNodeResult createLayerNode(const MapReader::EntityInfo& entityInfo)
{
  const auto& properties = entityInfo.properties;

  const auto& name =
    findEntityPropertyOrDefault(properties, EntityPropertyKeys::TbLayerName);
  if (kdl::str_is_blank(name))
  {
    return NodeError{entityInfo.startLocation, "Skipping layer entity: missing name"};
  }

  const auto& idStr =
    findEntityPropertyOrDefault(properties, EntityPropertyKeys::TbLayerId);
  if (kdl::str_is_blank(idStr))
  {
    return NodeError{entityInfo.startLocation, "Skipping layer entity: missing id"};
  }

  const auto rawId = kdl::str_to_size(idStr);
  if (!rawId || *rawId <= 0u)
  {
    return NodeError{
      entityInfo.startLocation,
      fmt::format("Skipping layer entity: '{}' is not a valid id", idStr)};
  }

  auto layer = Layer{name};
  // This is optional (not present on maps saved in TB 2020.1 and earlier)
  if (
    const auto layerSortIndex = kdl::str_to_int(
      findEntityPropertyOrDefault(properties, EntityPropertyKeys::TbLayerSortIndex)))
  {
    layer.setSortIndex(*layerSortIndex);
  }

  if (
    findEntityPropertyOrDefault(properties, EntityPropertyKeys::TbLayerOmitFromExport)
    == EntityPropertyValues::LayerOmitFromExportValue)
  {
    layer.setOmitFromExport(true);
  }

  auto layerNode = std::make_unique<LayerNode>(std::move(layer));
  const auto [startLine, lineCount] = getFilePosition(entityInfo);
  layerNode->setFilePosition(startLine, lineCount);

  const auto layerId = static_cast<IdType>(*rawId);
  layerNode->setPersistentId(layerId);

  if (
    findEntityPropertyOrDefault(properties, EntityPropertyKeys::TbLayerLocked)
    == EntityPropertyValues::LayerLockedValue)
  {
    layerNode->setLockState(LockState::Locked);
  }

  if (
    findEntityPropertyOrDefault(properties, EntityPropertyKeys::TbLayerHidden)
    == EntityPropertyValues::LayerHiddenValue)
  {
    layerNode->setVisibilityState(VisibilityState::Hidden);
  }

  return NodeInfo{
    std::move(layerNode),
    {}, // parent info
    {}  // issues
  };
}

/**
 * Creates a group node for the given entity info. Returns an error if the entity
 * attributes contain missing or invalid information.
 */
CreateNodeResult createGroupNode(const MapReader::EntityInfo& entityInfo)
{
  const auto& name =
    findEntityPropertyOrDefault(entityInfo.properties, EntityPropertyKeys::TbGroupName);
  if (kdl::str_is_blank(name))
  {
    return NodeError{entityInfo.startLocation, "Skipping group entity: missing name"};
  }

  const auto& idStr =
    findEntityPropertyOrDefault(entityInfo.properties, EntityPropertyKeys::TbGroupId);
  if (kdl::str_is_blank(idStr))
  {
    return NodeError{entityInfo.startLocation, "Skipping group entity: missing id"};
  }

  const auto rawId = kdl::str_to_size(idStr);
  if (!rawId || *rawId <= 0)
  {
    return NodeError{
      entityInfo.startLocation,
      fmt::format("Skipping group entity: '{}' is not a valid id", idStr)};
  }

  auto transformation = std::optional<vm::mat4x4d>{};
  auto nodeIssues = std::vector<NodeIssue>{};

  const auto linkId =
    findEntityPropertyOrDefault(entityInfo.properties, EntityPropertyKeys::TbLinkId);
  if (!linkId.empty())
  {
    const auto& transformationStr = findEntityPropertyOrDefault(
      entityInfo.properties, EntityPropertyKeys::TbGroupTransformation);
    if (!transformationStr.empty())
    {
      transformation = vm::parse<double, 4u, 4u>(transformationStr);
      if (!transformation)
      {
        nodeIssues.emplace_back(MalformedTransformationIssue{transformationStr});
      }
    }
  }

  auto group = Group{name};
  if (transformation)
  {
    group.setTransformation(*transformation);
  }

  // prefab provenance; like every other group key, these are not kept as properties
  if (const auto& prefabPath =
        findEntityPropertyOrDefault(entityInfo.properties, EntityPropertyKeys::TbPrefab);
      !kdl::str_is_blank(prefabPath))
  {
    group.setPrefabPath(prefabPath);
  }
  if (const auto& prefabHash = findEntityPropertyOrDefault(
        entityInfo.properties, EntityPropertyKeys::TbPrefabHash);
      !kdl::str_is_blank(prefabHash))
  {
    group.setPrefabHash(prefabHash);
  }

  auto groupNode = std::make_unique<GroupNode>(std::move(group));
  const auto [startLine, lineCount] = getFilePosition(entityInfo);
  groupNode->setFilePosition(startLine, lineCount);
  if (!linkId.empty())
  {
    groupNode->setLinkId(linkId);
  }

  const auto groupId = static_cast<IdType>(*rawId);
  groupNode->setPersistentId(groupId);

  auto containerInfo = extractContainerInfo(entityInfo.properties, nodeIssues);

  return NodeInfo{
    std::move(groupNode),
    std::move(containerInfo),
    std::move(nodeIssues),
  };
}

/**
 * Creates an entity node for the given entity info.
 */
CreateNodeResult createEntityNode(MapReader::EntityInfo entityInfo)
{
  auto entity = Entity{std::move(entityInfo.properties)};
  if (
    const auto* protectedPropertiesStr =
      entity.property(EntityPropertyKeys::TbProtectedEntityProperties))
  {
    auto protectedProperties =
      kdl::str_split(*protectedPropertiesStr, ";")
      | std::views::transform([](const auto& key) { return kdl::str_unescape(key, ";"); })
      | kdl::ranges::to<std::vector>();

    entity.setProtectedProperties(std::move(protectedProperties));
    entity.removeProperty(EntityPropertyKeys::TbProtectedEntityProperties);
  }

  auto nodeIssues = std::vector<NodeIssue>{};
  auto containerInfo = extractContainerInfo(entity.properties(), nodeIssues);

  // strip container properties
  entity.removeProperty(EntityPropertyKeys::TbLayer);
  entity.removeProperty(EntityPropertyKeys::TbGroup);

  auto entityNode = std::make_unique<EntityNode>(std::move(entity));
  const auto [startLine, lineCount] = getFilePosition(entityInfo);
  entityNode->setFilePosition(startLine, lineCount);

  return NodeInfo{std::move(entityNode), std::move(containerInfo), std::move(nodeIssues)};
}

/**
 * Creates a world, layer, group or entity node depending on the information stored in the
 * given entity info.
 *
 * Returns an error if the node could not be created.
 */
CreateNodeResult createNodeFromEntityInfo(
  const EntityPropertyConfig& entityPropertyConfig,
  MapReader::EntityInfo entityInfo,
  const MapFormat mapFormat)
{
  const auto& classname =
    findEntityPropertyOrDefault(entityInfo.properties, EntityPropertyKeys::Classname);
  if (isWorldspawn(classname))
  {
    return createWorldNode(std::move(entityInfo), entityPropertyConfig, mapFormat);
  }
  if (isLayer(classname, entityInfo.properties))
  {
    return createLayerNode(entityInfo);
  }
  if (isGroup(classname, entityInfo.properties))
  {
    return createGroupNode(entityInfo);
  }
  return createEntityNode(std::move(entityInfo));
}

/**
 * Creates a brush node from the given brush info. Returns an error if the brush could not
 * be created.
 */
CreateNodeResult createBrushNode(
  MapReader::BrushInfo brushInfo, const vm::bbox3d& worldBounds)
{
  return Brush::create(worldBounds, std::move(brushInfo.faces))
         | kdl::transform([&](auto brush) {
             auto brushNode = std::make_unique<BrushNode>(std::move(brush));
             const auto [startLine, lineCount] = getFilePosition(brushInfo);
             brushNode->setFilePosition(startLine, lineCount);

             auto parentInfo = brushInfo.parentIndex ? ParentInfo{*brushInfo.parentIndex}
                                                     : std::optional<ParentInfo>{};
             return NodeInfo{
               std::move(brushNode), std::move(parentInfo), {} // issues
             };
           })
         | kdl::or_else([&](auto e) {
             return CreateNodeResult{NodeError{brushInfo.startLocation, e.msg}};
           });
}

/**
 * Creates a patch node from the given patch info. Returns an error if the patch could not
 * be created.
 */
CreateNodeResult createPatchNode(MapReader::PatchInfo patchInfo)
{
  return BezierPatch::create(
           patchInfo.rowCount,
           patchInfo.columnCount,
           std::move(patchInfo.controlPoints),
           std::move(patchInfo.materialName),
           std::move(patchInfo.explicitSubdivisions))
         | kdl::transform([&](auto patch) {
             auto patchNode = std::make_unique<PatchNode>(std::move(patch));
             const auto [startLine, lineCount] = getFilePosition(patchInfo);
             patchNode->setFilePosition(startLine, lineCount);

             auto parentInfo = patchInfo.parentIndex ? ParentInfo{*patchInfo.parentIndex}
                                                     : std::optional<ParentInfo>{};
             return NodeInfo{
               std::move(patchNode), std::move(parentInfo), {} // issues
             };
           })
         | kdl::or_else([&](auto e) {
             return CreateNodeResult{NodeError{patchInfo.startLocation, e.msg}};
           });
}

/**
 * Transforms the given object infos into a vector of node infos. The returned vector is
 * sparse, that is, it contains empty optionals in place of nodes that we failed to
 * create. We need the indices to remain correct because we use them to refer to parent
 * nodes later.
 */
Result<std::vector<std::optional<NodeInfo>>> createNodesFromObjectInfos(
  const EntityPropertyConfig& entityPropertyConfig,
  std::vector<MapReader::ObjectInfo> objectInfos,
  const vm::bbox3d& worldBounds,
  const MapFormat mapFormat,
  ParserStatus& status,
  kdl::task_manager& taskManager,
  const MapReadProgress& progress)
{
  const size_t total = objectInfos.size();
  std::vector<std::optional<NodeInfo>> nodeInfos(total);
  if (total == 0u)
  {
    return nodeInfos;
  }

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

  struct ChunkCreateResult
  {
    bool cancelled = false;
    std::vector<NodeError> errors;
  };

  std::atomic<size_t> completedChunks = 0u;
  auto tasks = ranges | std::views::transform([&](const auto range) {
                 return std::function{[&, range]() -> ChunkCreateResult {
                   ChunkCreateResult chunkRes;
                   for (size_t i = range.first; i < range.second; ++i)
                   {
                     if (
                       (i & 63u) == 0u && progress.cancelFlag
                       && progress.cancelFlag->load(std::memory_order_relaxed))
                     {
                       chunkRes.cancelled = true;
                       break;
                     }

                     auto res = std::visit(
                       kdl::overload(
                         [&](MapReader::EntityInfo& entityInfo) {
                           return createNodeFromEntityInfo(
                             entityPropertyConfig, std::move(entityInfo), mapFormat);
                         },
                         [&](MapReader::BrushInfo& brushInfo) {
                           return createBrushNode(std::move(brushInfo), worldBounds);
                         },
                         [&](MapReader::PatchInfo& patchInfo) {
                           return createPatchNode(std::move(patchInfo));
                         }),
                       objectInfos[i]);
                     if (res.is_success())
                     {
                       nodeInfos[i] = std::move(res).value();
                     }
                     else
                     {
                       chunkRes.errors.push_back(std::get<NodeError>(res.error()));
                     }
                   }

                   const size_t done =
                     completedChunks.fetch_add(1u, std::memory_order_relaxed) + 1u;
                   if (progress.onProgress)
                   {
                     const int pct =
                       35 + static_cast<int>((done * 15u) / ranges.size());
                     progress.onProgress(pct);
                   }
                   return chunkRes;
                 }};
               });

  auto results = taskManager.run_tasks_and_wait(std::move(tasks));
  for (const auto& res : results)
  {
    for (const auto& e : res.errors)
    {
      status.error(e.location, e.msg);
    }
    if (res.cancelled)
    {
      return Error{"Cancelled"};
    }
  }
  return nodeInfos;
}

void validateDuplicateLayersAndGroups(
  std::vector<std::optional<NodeInfo>>& nodeInfos, ParserStatus& status)
{
  auto layerIds = std::unordered_set<IdType>{};
  auto groupIds = std::unordered_set<IdType>{};

  for (auto& nodeInfo : nodeInfos)
  {
    if (nodeInfo)
    {
      nodeInfo->node->accept(kdl::overload(
        [](WorldNode&) {},
        [&](LayerNode& layerNode) {
          const auto persistentId = *layerNode.persistentId();
          if (!layerIds.emplace(persistentId).second)
          {
            status.error(
              FileLocation{layerNode.lineNumber()},
              fmt::format("Skipping duplicate layer with ID '{}'", persistentId));
            nodeInfo.reset();
          }
        },
        [&](GroupNode& groupNode) {
          const auto persistentId = *groupNode.persistentId();
          if (!groupIds.emplace(persistentId).second)
          {
            status.error(
              FileLocation{groupNode.lineNumber()},
              fmt::format("Skipping duplicate group with ID '{}'", persistentId));
            nodeInfo.reset();
          }
        },
        [](EntityNode&) {},
        [](BrushNode&) {},
        [](PatchNode&) {}));
    }
  }
}

void unlinkGroup(GroupNode& groupNode, const bool resetLinkId)
{
  auto newGroup = groupNode.group();
  newGroup.setTransformation(vm::mat4x4d::identity());
  groupNode.setGroup(std::move(newGroup));

  if (resetLinkId)
  {
    groupNode.setLinkId(generateUuid());
  }
}

void logValidationIssues(
  std::vector<std::optional<NodeInfo>>& nodeInfos, ParserStatus& status)
{
  for (auto& nodeInfo : nodeInfos)
  {
    if (nodeInfo)
    {
      // log issues
      for (const auto& issue : nodeInfo->issues)
      {
        std::visit(
          kdl::overload(
            [&](const MalformedTransformationIssue& m) {
              status.warn(
                FileLocation{nodeInfo->node->lineNumber()},
                fmt::format(
                  "Not linking group: malformed transformation '{}'",
                  m.transformationStr));
            },
            [&](const InvalidContainerId& c) {
              status.warn(
                FileLocation{nodeInfo->node->lineNumber()},
                fmt::format(
                  "Adding object to default layer: Invalid {} ID '{}'",
                  fmt::streamed(c.type),
                  c.idStr));
            }),
          issue);
      }
      nodeInfo->issues.clear();
    }
  }
}

bool isRecursiveLinkedGroup(const std::string& nestedLinkId, Node* parentNode)
{
  if (auto* parentGroupNode = dynamic_cast<GroupNode*>(parentNode))
  {
    return nestedLinkId == parentGroupNode->linkId();
  }
  return false;
}

void validateRecursiveLinkedGroups(
  std::vector<std::optional<NodeInfo>>& nodeInfos,
  const std::unordered_map<Node*, Node*>& nodeToParentMap,
  ParserStatus& status)
{
  for (auto& nodeInfo : nodeInfos)
  {
    if (nodeInfo)
    {
      if (auto* groupNode = dynamic_cast<GroupNode*>(nodeInfo->node.get()))
      {
        const auto groupNodeLinkId = groupNode->linkId();
        auto iParent = nodeToParentMap.find(groupNode);
        while (iParent != nodeToParentMap.end())
        {
          if (isRecursiveLinkedGroup(groupNodeLinkId, iParent->second))
          {
            status.error(
              FileLocation{groupNode->lineNumber()},
              fmt::format(
                "Unlinking recursive linked group with ID '{}'",
                *groupNode->persistentId()));

            unlinkGroup(*groupNode, true);
            break;
          }
          iParent = nodeToParentMap.find(iParent->second);
        }
      }
    }
  }
}

/**
 * Builds a map of nodes to their intended parents using the parent info stored in each
 * node info object (this either refers to a parent node by index or a parent layer or
 * group by ID).
 *
 * Not every node comes with parent information, so the returned map does not contain
 * entries for each of the given nodes.
 */
std::unordered_map<Node*, Node*> buildNodeToParentMap(
  std::vector<std::optional<NodeInfo>>& nodeInfos, ParserStatus& status)
{
  auto layerIdMap = std::unordered_map<IdType, LayerNode*>{};
  auto groupIdMap = std::unordered_map<IdType, GroupNode*>{};

  for (const auto& nodeInfo : nodeInfos)
  {
    if (nodeInfo)
    {
      nodeInfo->node->accept(kdl::overload(
        [](WorldNode&) {},
        [&](LayerNode& layerNode) {
          const auto persistentId = *layerNode.persistentId();
          assertResult(layerIdMap.emplace(persistentId, &layerNode).second);
        },
        [&](GroupNode& groupNode) {
          const auto persistentId = *groupNode.persistentId();
          assertResult(groupIdMap.emplace(persistentId, &groupNode).second);
        },
        [](EntityNode&) {},
        [](BrushNode&) {},
        [](PatchNode&) {}));
    }
  }

  const auto findContainerNode = [&](const ContainerInfo& containerInfo) -> Node* {
    switch (containerInfo.type)
    {
    case ContainerType::Layer:
      if (const auto layerIt = layerIdMap.find(containerInfo.id);
          layerIt != std::end(layerIdMap))
      {
        return layerIt->second;
      }
      break;
    case ContainerType::Group:
      if (const auto groupIt = groupIdMap.find(containerInfo.id);
          groupIt != std::end(groupIdMap))
      {
        return groupIt->second;
      }
      break;
    }
    return nullptr;
  };

  // maps a node to its intended parent
  auto nodeToParentMap = std::unordered_map<Node*, Node*>{};
  for (const auto& nodeInfo : nodeInfos)
  {
    if (nodeInfo && nodeInfo->parentInfo)
    {
      std::visit(
        kdl::overload(
          [&](const size_t parentIndex) {
            if (const auto& parentNodeInfo = nodeInfos[parentIndex])
            {
              nodeToParentMap.emplace(nodeInfo->node.get(), parentNodeInfo->node.get());
            }
          },
          [&](const ContainerInfo& containerInfo) {
            if (auto* containerNode = findContainerNode(containerInfo))
            {
              nodeToParentMap.emplace(nodeInfo->node.get(), containerNode);
            }
            else
            {
              if (containerInfo.type == ContainerType::Layer)
              {
                status.warn(
                  FileLocation{nodeInfo->node->lineNumber()},
                  fmt::format(
                    "Entity references missing layer '{}', adding to default layer",
                    containerInfo.id));
              }
              else
              {
                status.warn(
                  FileLocation{nodeInfo->node->lineNumber()},
                  fmt::format(
                    "Entity references missing group '{}', adding to default layer",
                    containerInfo.id));
              }
            }
          }),
        *nodeInfo->parentInfo);
    }
  }
  return nodeToParentMap;
}

} // namespace

/**
 * Creates nodes from the recorded object infos and resolves parent / child relationships.
 *
 * Brushes should be added to the node corresponding to the preceding recorded entity
 * info. We stored the index of the preceding entity info for each brush, so we can
 * determine the parent node for a brush using that index.
 *
 * Group and entity nodes can belong to the default layer, a custom layer or another
 * group. If such a node belongs to a custom layer or a group, the ID of the containing
 * layer or group is stored in the entity properties of the entity info from which the
 * node was created. Since the entity properties of these nodes are discarded when the
 * node is created, we record this information in a separate map before creating nodes. We
 * later use it to find the parent layer or group of a group or entity node.
 *
 * Nodes for which the parent node is not known (e.g. when parsing only brushes) are added
 * to a default parent, which is returned from the `onWorldNode` callback.
 */
Result<void> MapReader::createNodes(
  ParserStatus& status, kdl::task_manager& taskManager, const MapReadProgress& progress)
{
  // create nodes from the recorded object infos
  auto nodeInfosResult = createNodesFromObjectInfos(
    m_entityPropertyConfig,
    std::move(m_objectInfos),
    m_worldBounds,
    m_targetMapFormat,
    status,
    taskManager,
    progress);
  if (!nodeInfosResult)
  {
    return std::get<Error>(nodeInfosResult.error());
  }
  auto nodeInfos = std::move(nodeInfosResult).value();

  // call onWorldNode for the first world node, remember the default parent and clear out
  // all other world nodes the brushes belonging to redundant world nodes will be added to
  // the default parent
  auto* defaultParent = static_cast<Node*>(nullptr);
  for (auto& nodeInfo : nodeInfos)
  {
    if (nodeInfo)
    {
      if (dynamic_cast<WorldNode*>(nodeInfo->node.get()))
      {
        if (!defaultParent)
        {
          auto worldNode =
            std::unique_ptr<WorldNode>{static_cast<WorldNode*>(nodeInfo->node.release())};
          defaultParent = onWorldNode(std::move(worldNode), status);
        }
        nodeInfo.reset();
      }
    }
  }

  validateDuplicateLayersAndGroups(nodeInfos, status);

  // build a map that maps nodes to their intended parents
  // if a node is not in this map, we will pass defaultParent to the callbacks for the
  // parent
  const auto nodeToParentMap = buildNodeToParentMap(nodeInfos, status);

  validateRecursiveLinkedGroups(nodeInfos, nodeToParentMap, status);

  logValidationIssues(nodeInfos, status);

  // call the callbacks now
  for (auto& nodeInfo : nodeInfos)
  {
    if (nodeInfo)
    {
      auto& node = nodeInfo->node;
      const auto parentNodeIt = nodeToParentMap.find(node.get());
      auto* parentNode =
        parentNodeIt != std::end(nodeToParentMap) ? parentNodeIt->second : defaultParent;

      node->accept(kdl::overload(
        [&](WorldNode&) {
          // this should not happen since we already cleared out any world nodes
        },
        [&](LayerNode&) { onLayerNode(std::move(node), status); },
        [&](GroupNode&) { onNode(parentNode, std::move(node), status); },
        [&](EntityNode&) { onNode(parentNode, std::move(node), status); },
        [&](BrushNode&) { onNode(parentNode, std::move(node), status); },
        [&](PatchNode&) { onNode(parentNode, std::move(node), status); }));
    }
  }
  return kdl::void_success;
}

/**
 * Default implementation adds it to the current BrushInfo
 * Overridden in BrushFaceReader (which doesn't use m_brushInfos) to collect the faces
 * directly
 */
void MapReader::onBrushFace(BrushFace face, ParserStatus& /* status */)
{
  contract_pre(std::holds_alternative<BrushInfo>(m_objectInfos.back()));

  auto& brush = std::get<BrushInfo>(m_objectInfos.back());
  brush.faces.push_back(std::move(face));
}

} // namespace tb::mdl
