/*
 Copyright (C) 2025 Kristian Duske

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

#include "mdl/Map.h"

#include "Map_local.h"

#include "base/Logger.h"
#include "fs/DiskIO.h"
#include "fs/PathInfo.h"
#include "mdl/Autosaver.h"
#include "mdl/GameInfo.h"
#include "mdl/MapFileSerializer.h"
#include "mdl/MapHeader.h"
#include "mdl/NodeWriter.h"
#include "mdl/ObjSerializer.h"
#include "mdl/WorldNode.h"
#include "version/Version.h"

#include "kd/contracts.h"
#include "kd/overload.h"
#include "kd/path_utils.h"

#include <fmt/format.h>
#include <fmt/std.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <deque>
#include <exception>
#include <filesystem>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

namespace tb::mdl
{
void Map::AsyncSaveState::workerLoop()
{
  workerThreadId.store(std::this_thread::get_id(), std::memory_order_relaxed);
  while (true)
  {
    PendingJob job;
    SaveWriterFn writer;
    {
      auto lock = std::unique_lock{mutex};
      cv.wait(lock, [this]() { return stopping || !pendingQueue.empty(); });
      if (stopping && pendingQueue.empty())
      {
        workerThreadId.store(std::thread::id{}, std::memory_order_relaxed);
        return;
      }
      job = std::move(pendingQueue.front());
      pendingQueue.pop_front();
      inFlight = true;
      writer = testWriter;
    }

    auto debugLogs = std::vector<std::string>{};
    auto infoLog = std::string{};
    auto errorLog = std::string{};
    auto targetPath = job.path;
    Result<void> writeResult = kdl::void_success;

    try
    {
      if (job.kind == Kind::Autosave)
      {
        writeResult =
          prepareAutosaveBackupPath(job.path, job.maxBackups, &debugLogs)
          | kdl::and_then([&](const auto& backupFilePath) {
              targetPath = backupFilePath;
              return (writer ? writer(backupFilePath, job.snapshot)
                             : job.snapshot.writeToFile(backupFilePath))
                     | kdl::transform([&]() {
                         infoLog = fmt::format(
                           "Created autosave backup at {}", backupFilePath.string());
                       });
            });
        if (!writeResult)
        {
          errorLog = fmt::format(
            "Aborting autosave: {}", std::get<Error>(writeResult.error()).msg);
        }
      }
      else
      {
        writeResult =
          writer ? writer(targetPath, job.snapshot) : job.snapshot.writeToFile(targetPath);
        if (!writeResult)
        {
          errorLog = fmt::format(
            "Could not save document: {}", std::get<Error>(writeResult.error()).msg);
        }
      }
    }
    catch (const std::exception& e)
    {
      writeResult = Error{e.what()};
      errorLog = fmt::format("Could not save document: {}", e.what());
    }
    catch (...)
    {
      writeResult = Error{"Unknown exception while saving document"};
      errorLog = "Could not save document: Unknown exception";
    }

    const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::steady_clock::now() - job.startTime);

    std::function<void()> callbackCopy;
    {
      auto lock = std::unique_lock{mutex};
      completedQueue.push_back(CompletedJob{
        job.kind,
        std::move(targetPath),
        job.savedModificationCount,
        elapsedMs,
        std::move(writeResult),
        std::move(debugLogs),
        std::move(infoLog),
        std::move(errorLog)});
      inFlight = false;
      if (pendingQueue.empty())
      {
        idleCv.notify_all();
      }
      callbackCopy = onCompletedCallback;
    }

    if (callbackCopy)
    {
      callbackCopy();
    }
  }
}

Result<std::unique_ptr<Map>> Map::reload()
{
  if (!persistent())
  {
    return Error{"Cannot reload transient document"};
  }

  (void)waitForPendingSaves();

  return loadMap(
    environmentConfig(),
    gameInfo(),
    gamePath(),
    m_worldNode->mapFormat(),
    m_worldBounds,
    m_path,
    taskManager(),
    m_resourceManager,
    logger());
}

SerializedMapSnapshot Map::gatherSerializedMap() const
{
  const auto generator =
    fmt::format("TrenchBroom {} (Build {})", VERSION_STR, BUILD_ID_STR);

  auto headerStream = std::ostringstream{};
  writeMapHeader(
    headerStream, gameInfo().gameConfig.name, m_worldNode->mapFormat(), generator);

  auto snapshot = SerializedMapSnapshot{};
  snapshot.appendTransient(headerStream.str());

  auto writer = NodeWriter{*m_worldNode, snapshot};
  writer.setExporting(false);
  writer.writeMap(m_taskManager);
  return snapshot;
}

Result<void> Map::save()
{
  return saveAs(m_path);
}

Result<void> Map::saveAs(const std::filesystem::path& path)
{
  (void)waitForPendingSaves();

  return saveTo(path).transform([&]() {
    setLastSaveModificationCount();
    setPath(path);
    mapWasSavedNotifier();
  });
}

Result<void> Map::saveTo(const std::filesystem::path& path) const
{
  if (!path.is_absolute())
  {
    return Error{"Path must be absolute"};
  }

  waitForPendingSavesOnly();

  m_logger.info() << "Saving document to " << path;

  auto snapshot = gatherSerializedMap();
  SaveWriterFn writer;
  if (m_asyncSave)
  {
    auto lock = std::unique_lock{m_asyncSave->mutex};
    writer = m_asyncSave->testWriter;
  }

  // R1-pf3-6: a failed write is an error, so that saveAs keeps the old path and
  // modification count and its callers report it
  return (writer ? writer(path, snapshot) : snapshot.writeToFile(path))
         | kdl::or_else([&](auto e) {
             m_logger.error() << "Could not save document: " << e.msg;
             return Result<void>{std::move(e)};
           });
}

Result<void> Map::saveAsync()
{
  return saveAsAsync(m_path);
}

Result<void> Map::saveAsAsync(const std::filesystem::path& path)
{
  if (!path.is_absolute())
  {
    return Error{"Path must be absolute"};
  }

  (void)waitForPendingSaves();

  m_logger.info() << "Saving document to " << path;

  auto job = AsyncSaveState::PendingJob{
    AsyncSaveState::Kind::PrimarySave,
    path,
    50u,
    m_modificationCount,
    std::chrono::steady_clock::now(),
    gatherSerializedMap()};

  {
    auto lock = std::unique_lock{m_asyncSave->mutex};
    m_asyncSave->ensureStartedLocked();
    m_asyncSave->pendingQueue.push_back(std::move(job));
  }
  m_asyncSave->cv.notify_one();
  return kdl::void_success;
}

Result<void> Map::saveToAsync(const std::filesystem::path& path, const bool isAutosave)
{
  if (!path.is_absolute())
  {
    return Error{"Path must be absolute"};
  }

  (void)waitForPendingSaves();

  if (!isAutosave)
  {
    m_logger.info() << "Saving document to " << path;
  }

  auto job = AsyncSaveState::PendingJob{
    AsyncSaveState::Kind::SaveTo,
    path,
    50u,
    m_modificationCount,
    std::chrono::steady_clock::now(),
    gatherSerializedMap()};

  {
    auto lock = std::unique_lock{m_asyncSave->mutex};
    m_asyncSave->ensureStartedLocked();
    m_asyncSave->pendingQueue.push_back(std::move(job));
  }
  m_asyncSave->cv.notify_one();
  return kdl::void_success;
}

Result<void> Map::autosaveToAsync(
  const std::filesystem::path& mapPath, const size_t maxBackups)
{
  if (!mapPath.is_absolute())
  {
    return Error{"Path must be absolute"};
  }

  if (hasPendingSave())
  {
    return kdl::void_success;
  }

  auto job = AsyncSaveState::PendingJob{
    AsyncSaveState::Kind::Autosave,
    mapPath,
    std::max<size_t>(1u, maxBackups),
    m_modificationCount,
    std::chrono::steady_clock::now(),
    gatherSerializedMap()};

  {
    auto lock = std::unique_lock{m_asyncSave->mutex};
    m_asyncSave->ensureStartedLocked();
    m_asyncSave->pendingQueue.push_back(std::move(job));
  }
  m_asyncSave->cv.notify_one();
  return kdl::void_success;
}

bool Map::hasPendingSave() const
{
  if (!m_asyncSave)
  {
    return false;
  }
  auto lock = std::unique_lock{m_asyncSave->mutex};
  return m_asyncSave->inFlight || !m_asyncSave->pendingQueue.empty();
}

void Map::processCompletedSaves()
{
  (void)drainCompletedSaves();
}

void Map::waitForPendingSavesOnly() const
{
  if (!m_asyncSave)
  {
    return;
  }
  if (
    std::this_thread::get_id()
    == m_asyncSave->workerThreadId.load(std::memory_order_relaxed))
  {
    return;
  }
  auto lock = std::unique_lock{m_asyncSave->mutex};
  m_asyncSave->idleCv.wait(lock, [this]() {
    return m_asyncSave->pendingQueue.empty() && !m_asyncSave->inFlight;
  });
}

Result<void> Map::waitForPendingSaves()
{
  if (!m_asyncSave)
  {
    return kdl::void_success;
  }

  waitForPendingSavesOnly();
  return drainCompletedSaves();
}

Result<void> Map::drainCompletedSaves()
{
  if (!m_asyncSave)
  {
    return kdl::void_success;
  }

  auto completed = std::deque<AsyncSaveState::CompletedJob>{};
  {
    auto lock = std::unique_lock{m_asyncSave->mutex};
    completed.swap(m_asyncSave->completedQueue);
  }

  Result<void> lastPrimaryOrSaveToResult = kdl::void_success;
  for (auto& job : completed)
  {
    for (const auto& msg : job.debugLogs)
    {
      m_logger.debug() << msg;
    }
    if (!job.infoLog.empty())
    {
      m_logger.info() << job.infoLog;
    }
    if (!job.errorLog.empty())
    {
      m_logger.error() << job.errorLog;
    }

    if (job.kind == AsyncSaveState::Kind::PrimarySave)
    {
      if (job.result)
      {
        m_lastSaveModificationCount = job.savedModificationCount;
        setPath(job.path);
        modificationStateDidChangeNotifier();
        mapWasSavedNotifier();
        m_logger.info() << "Saved " << job.path << " in " << job.elapsedMs.count()
                        << "ms";
        lastPrimaryOrSaveToResult = kdl::void_success;
      }
      else
      {
        if (m_lastSaveModificationCount == m_modificationCount && job.path == m_path)
        {
          m_lastSaveModificationCount = std::numeric_limits<size_t>::max();
        }
        modificationStateDidChangeNotifier();
        mapSaveFailedNotifier(job.path, std::get<Error>(job.result.error()));
        lastPrimaryOrSaveToResult = job.result;
      }
    }
    else if (job.kind == AsyncSaveState::Kind::SaveTo)
    {
      lastPrimaryOrSaveToResult = job.result;
    }
  }

  return lastPrimaryOrSaveToResult;
}

void Map::setOnSaveCompletedCallback(std::function<void()> callback)
{
  if (m_asyncSave)
  {
    auto lock = std::unique_lock{m_asyncSave->mutex};
    m_asyncSave->onCompletedCallback = std::move(callback);
  }
}

void Map::setSaveWriterForTesting(SaveWriterFn writer)
{
  if (m_asyncSave)
  {
    auto lock = std::unique_lock{m_asyncSave->mutex};
    m_asyncSave->testWriter = std::move(writer);
  }
}

Result<void> Map::exportAs(const ExportOptions& options) const
{
  waitForPendingSavesOnly();

  return std::visit(
    kdl::overload(
      [&](const ObjExportOptions& objOptions) {
        return fs::Disk::withOutputStream(objOptions.exportPath, [&](auto& objStream) {
          const auto mtlPath = kdl::path_replace_extension(objOptions.exportPath, ".mtl");
          return fs::Disk::withOutputStream(mtlPath, [&](auto& mtlStream) {
            // engines with their own OBJ convention get files they can read back
            auto writer = NodeWriter{
              *m_worldNode,
              std::make_unique<ObjSerializer>(
                objStream,
                mtlStream,
                mtlPath.filename().string(),
                objOptions,
                m_gameInfo.gameConfig.entityConfig.modelConvention,
                m_gameInfo.gameConfig.materialConfig.root)};
            writer.setExporting(true);
            writer.writeMap(m_taskManager);
          });
        });
      },
      [&](const MapExportOptions& mapOptions) {
        return fs::Disk::withOutputStream(mapOptions.exportPath, [&](auto& stream) {
          auto writer = NodeWriter{*m_worldNode, stream};
          writer.setExporting(true);
          writer.setStripTbProperties(mapOptions.stripTbProperties);
          writer.setStripEntityPattern(mapOptions.stripEntityPattern);
          writer.setEntityToAdd(mapOptions.entityToAdd);
          writer.writeMap(m_taskManager);
        });
      }),
    options);
}

bool Map::persistent() const
{
  return m_path.is_absolute() && fs::Disk::pathInfo(m_path) == fs::PathInfo::File;
}

std::string Map::filename() const
{
  return m_path.empty() ? "" : m_path.filename().string();
}

const std::filesystem::path& Map::path() const
{
  return m_path;
}

bool Map::modified() const
{
  return m_modificationCount != m_lastSaveModificationCount;
}

size_t Map::modificationCount() const
{
  return m_modificationCount;
}

void Map::incModificationCount(const size_t delta)
{
  m_modificationCount += delta;
  modificationStateDidChangeNotifier();
}

void Map::decModificationCount(const size_t delta)
{
  contract_pre(m_modificationCount >= delta);

  m_modificationCount -= delta;
  modificationStateDidChangeNotifier();
}

void Map::setPath(const std::filesystem::path& path)
{
  m_path = path;
}

void Map::setLastSaveModificationCount()
{
  m_lastSaveModificationCount = m_modificationCount;
  modificationStateDidChangeNotifier();
}

void Map::clearModificationCount()
{
  m_lastSaveModificationCount = m_modificationCount = 0;
  modificationStateDidChangeNotifier();
}

} // namespace tb::mdl
