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

#pragma once

#include "base/Notifier.h"
#include "base/Result.h"
#include "mdl/HotspotSheet.h"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace kdl
{
class task_manager;
} // namespace kdl

namespace tb::mdl
{
class Map;

constexpr auto HotspotMaxFolderDepth = 64;

enum class HotspotRoot
{
  User,
  Mod,
};

struct HotspotEntry
{
  HotspotRoot root = HotspotRoot::User;
  std::filesystem::path relativePath;
  std::filesystem::path absolutePath;
  std::string relativePathString;
  std::string pathKey;
  HotspotSheet sheet;
  std::string hash;
  std::uintmax_t fileSize = 0;
  std::filesystem::file_time_type modificationTime;
  std::optional<std::string> error;

  bool isValid() const { return !error.has_value(); }
};

struct SaveHotspotOptions
{
  std::string name;
  std::filesystem::path category;
  std::vector<std::string> tags;
  std::string description;
  std::optional<HotspotRoot> root;
};

/**
 * Watched library of `.hotspot` files owned by a `Map`.
 * Mirrors PrefabLibrary's scanning/caching architecture independently:
 * - Active root is the user's Hotspot Path preference if set (absolute), else
 *   `<gamePath>/<mod>/maps/hotspots/`.
 * - Runs on its own 2-worker task_manager with mtime+size entry reuse and generation
 *   cancellation.
 * - Maintains a case-insensitive material -> sheet lookup index for intrinsic auto-fit.
 */
class HotspotLibrary
{
private:
  struct ListedFile
  {
    HotspotRoot root = HotspotRoot::User;
    std::filesystem::path absolutePath;
    std::filesystem::path relativePath;
    std::string relativePathString;
    std::string pathKey;
    std::uintmax_t fileSize = 0;
    std::filesystem::file_time_type modificationTime;
  };

  struct Listing
  {
    std::vector<ListedFile> files;
    std::vector<std::filesystem::path> directories;
    std::vector<std::string> warnings;
  };

  struct PendingUpdate
  {
    std::string key;
    std::uint64_t sequence = 0;
    std::future<HotspotEntry> future;
  };

  Map& m_map;
  std::filesystem::path m_userRoot;

  std::vector<std::unique_ptr<HotspotEntry>> m_entries;
#ifdef _WIN32
  std::unordered_map<std::string, HotspotEntry*, CiStringHash, CiStringEqual>
    m_entriesByKey;
#else
  std::unordered_map<
    std::string,
    HotspotEntry*,
    TransparentStringHash,
    TransparentStringEqual>
    m_entriesByKey;
#endif
  std::unordered_map<
    std::string,
    std::vector<const HotspotEntry*>,
    CiStringHash,
    CiStringEqual>
    m_entriesByMaterial;
  std::vector<std::filesystem::path> m_directories;

  std::shared_ptr<std::atomic<std::uint64_t>> m_generation;
  std::optional<std::future<Listing>> m_pendingListing;
  std::vector<std::future<HotspotEntry>> m_pendingEntries;
  std::vector<HotspotEntry*> m_reusedEntries;
  std::vector<std::filesystem::path> m_pendingDirectories;
  std::vector<PendingUpdate> m_pendingUpdates;
  std::unordered_map<std::string, std::uint64_t> m_updateSequences;
  std::uint64_t m_nextUpdateSequence = 0;
  bool m_scanning = false;
  bool m_scannedOnce = false;

  // Destroyed first so worker threads finish before futures are destroyed.
  std::unique_ptr<kdl::task_manager> m_taskManager;

public:
  Notifier<> libraryDidChangeNotifier;
  Notifier<> scanStartedNotifier;

  explicit HotspotLibrary(Map& map);
  ~HotspotLibrary();

  const std::filesystem::path& userRoot() const;
  void setUserRoot(const std::filesystem::path& userRoot);

  static std::filesystem::path normalizeUserRoot(const std::filesystem::path& userRoot);

  std::vector<std::filesystem::path> roots() const;
  std::filesystem::path writeRootFor(HotspotRoot root) const;
  std::optional<HotspotRoot> writeRoot() const;
  std::filesystem::path modFolder() const;

  void rescan();
  void updateEntry(const std::filesystem::path& absolutePath);
  void processPendingResults();

  bool scanning() const;
  bool scannedOnce() const;
  const std::vector<std::unique_ptr<HotspotEntry>>& entries() const;
  const std::vector<std::filesystem::path>& directories() const;

  const HotspotEntry* find(
    HotspotRoot root, const std::filesystem::path& relativePath) const;
  const HotspotEntry* entryForKey(std::string_view key) const;
  const HotspotEntry* entryForAbsolutePath(
    const std::filesystem::path& absolutePath) const;

  // Payload format: "hotspot:user/<rel>" | "hotspot:mod/<rel>"
  std::string payloadFor(const HotspotEntry& entry) const;
  const HotspotEntry* fromPayload(const std::string& payload) const;

  // Material lookup helpers (case-insensitive)
  const std::vector<const HotspotEntry*>& sheetsForMaterial(
    std::string_view materialName) const;
  bool isHotspotMaterial(std::string_view materialName) const;
  const HotspotEntry* defaultSheetForMaterial(
    std::string_view materialName, std::string_view preferredSheetKey = {}) const;

private:
  kdl::task_manager& taskManager();
  void startParsing(Listing listing);
  bool integrateScan();
  bool integrateUpdate(std::unique_ptr<HotspotEntry> entry);
  void rebuildIndices();
};

Result<std::filesystem::path> hotspotFilePath(
  const HotspotLibrary& library, const SaveHotspotOptions& options);

Result<std::filesystem::path> saveHotspotSheet(
  const HotspotLibrary& library,
  HotspotSheet sheet,
  const SaveHotspotOptions& options);

std::string hotspotTimestamp();

} // namespace tb::mdl
