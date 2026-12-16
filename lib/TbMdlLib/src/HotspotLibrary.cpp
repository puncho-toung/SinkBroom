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

#include "mdl/HotspotLibrary.h"

#include "base/Logger.h"
#include "mdl/ContentHash.h"
#include "mdl/GameConfig.h"
#include "mdl/GameInfo.h"
#include "mdl/Map.h"
#include "mdl/Map_World.h"

#include "kd/path_utils.h"
#include "kd/string_compare.h"
#include "kd/string_format.h"
#include "kd/string_utils.h"
#include "kd/task_manager.h"

#include <fmt/format.h>
#include <fmt/std.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <system_error>
#include <utility>

namespace tb::mdl
{
namespace
{

const auto PayloadPrefix = std::string{"hotspot:"};
const auto PayloadPrefixUser = std::string{"hotspot:user/"};
const auto PayloadPrefixMod = std::string{"hotspot:mod/"};

constexpr auto WorkerCount = std::size_t(2);

std::string toUtf8String(const std::filesystem::path& path)
{
  const auto str = path.generic_u8string();
  return std::string{str.begin(), str.end()};
}

std::string makePathKey(const std::string& relativePathString)
{
#ifdef _WIN32
  return kdl::str_to_lower(relativePathString);
#else
  return relativePathString;
#endif
}

std::string makeEntryKey(const HotspotRoot root, const std::string& pathKey)
{
  return (root == HotspotRoot::User ? "user/" : "mod/") + pathKey;
}

bool hasHotspotExtension(const std::filesystem::path& path)
{
  return kdl::ci::str_is_equal(toUtf8String(path.extension()), ".hotspot");
}

std::string sanitizePathSegment(std::string_view raw)
{
  auto out = std::string{};
  out.reserve(raw.size());
  for (const unsigned char ch : raw)
  {
    if (
      ch < 0x20 || ch == '<' || ch == '>' || ch == ':' || ch == '"' || ch == '/'
      || ch == '\\' || ch == '|' || ch == '?' || ch == '*')
    {
      out.push_back('_');
    }
    else
    {
      out.push_back(static_cast<char>(ch));
    }
  }
  while (!out.empty() && out.front() == ' ')
  {
    out.erase(out.begin());
  }
  while (!out.empty() && (out.back() == ' ' || out.back() == '.'))
  {
    out.pop_back();
  }
  if (out.empty())
  {
    return out;
  }

  static constexpr auto Reserved = std::to_array<std::string_view>(
    {"CON", "PRN", "AUX", "NUL", "COM1", "COM2", "COM3", "COM4", "COM5", "COM6", "COM7",
     "COM8", "COM9", "LPT1", "LPT2", "LPT3", "LPT4", "LPT5", "LPT6", "LPT7", "LPT8",
     "LPT9"});
  const auto upper = kdl::str_to_upper(out);
  if (std::ranges::find(Reserved, upper) != Reserved.end())
  {
    out.push_back('_');
  }
  return out;
}

Result<std::string> readTextFile(const std::filesystem::path& path)
{
  auto in = std::ifstream{path, std::ios::binary};
  if (!in.is_open())
  {
    return Error{fmt::format("Could not open hotspot file {}", path)};
  }
  auto ss = std::ostringstream{};
  ss << in.rdbuf();
  if (in.bad())
  {
    return Error{fmt::format("Failed reading hotspot file {}", path)};
  }
  return ss.str();
}

Result<void> writeTextFile(const std::filesystem::path& path, std::string_view content)
{
  if (const auto parent = path.parent_path(); !parent.empty())
  {
    auto ec = std::error_code{};
    std::filesystem::create_directories(parent, ec);
    if (ec)
    {
      return Error{fmt::format("Could not create folder {}: {}", parent, ec.message())};
    }
  }
  auto out = std::ofstream{path, std::ios::binary | std::ios::trunc};
  if (!out.is_open())
  {
    return Error{fmt::format("Could not write hotspot file {}", path)};
  }
  out.write(content.data(), static_cast<std::streamsize>(content.size()));
  out.flush();
  if (!out.good())
  {
    return Error{fmt::format("Failed writing hotspot file {}", path)};
  }
  return kdl::void_success;
}

HotspotEntry parseEntryFromDisk(
  const HotspotRoot root,
  std::filesystem::path absolutePath,
  std::filesystem::path relativePath,
  std::string relativePathString,
  std::string pathKey,
  const std::uintmax_t fileSize,
  const std::filesystem::file_time_type modificationTime)
{
  auto entry = HotspotEntry{};
  entry.root = root;
  entry.absolutePath = std::move(absolutePath);
  entry.relativePath = std::move(relativePath);
  entry.relativePathString = std::move(relativePathString);
  entry.pathKey = makeEntryKey(root, pathKey);
  entry.fileSize = fileSize;
  entry.modificationTime = modificationTime;

  auto text = readTextFile(entry.absolutePath);
  if (text.is_error())
  {
    entry.error = std::get<Error>(text.error()).msg;
    return entry;
  }

  entry.hash = fnv1a64HexNormalizedLineEndings(text.value());
  auto parsed = parseHotspotSheet(text.value());
  if (parsed.is_error())
  {
    entry.error = std::get<Error>(parsed.error()).msg;
    return entry;
  }

  entry.sheet = std::move(parsed.value());
  if (entry.sheet.name.empty())
  {
    entry.sheet.name = toUtf8String(entry.relativePath.stem());
  }
  return entry;
}

bool sameSerializedDouble(const double a, const double b)
{
  if (!std::isfinite(a) || !std::isfinite(b))
  {
    return false;
  }
  const auto formatVal = [](const double v) {
    if (std::abs(v) <= 9.0e18 && std::abs(v - std::round(v)) < 1e-9)
    {
      return fmt::format("{}", static_cast<long long>(std::llround(v)));
    }
    return fmt::format("{:.6g}", v);
  };
  return formatVal(a) == formatVal(b);
}

bool islandsLayoutChanged(const HotspotSheet& a, const HotspotSheet& b)
{
  if (
    a.imageWidth != b.imageWidth || a.imageHeight != b.imageHeight || a.inset != b.inset
    || a.looseMode != b.looseMode || !sameSerializedDouble(a.density, b.density)
    || a.islands.size() != b.islands.size())
  {
    return true;
  }
  for (size_t i = 0; i < a.islands.size(); ++i)
  {
    const auto& lhs = a.islands[i];
    const auto& rhs = b.islands[i];
    if (
      lhs.id != rhs.id || lhs.x != rhs.x || lhs.y != rhs.y || lhs.width != rhs.width
      || lhs.height != rhs.height || lhs.kind != rhs.kind
      || lhs.sourceMaterial != rhs.sourceMaterial || lhs.vertices != rhs.vertices
      || !sameSerializedDouble(lhs.worldWidth, rhs.worldWidth)
      || !sameSerializedDouble(lhs.worldHeight, rhs.worldHeight))
    {
      return true;
    }
  }
  return false;
}

} // namespace

HotspotLibrary::HotspotLibrary(Map& map)
  : m_map{map}
  , m_generation{std::make_shared<std::atomic<std::uint64_t>>(0)}
{
}

HotspotLibrary::~HotspotLibrary()
{
  m_generation->fetch_add(1u, std::memory_order_relaxed);
  m_taskManager.reset();
}

const std::filesystem::path& HotspotLibrary::userRoot() const
{
  return m_userRoot;
}

void HotspotLibrary::setUserRoot(const std::filesystem::path& userRoot)
{
  m_userRoot = normalizeUserRoot(userRoot);
}

std::filesystem::path HotspotLibrary::normalizeUserRoot(
  const std::filesystem::path& userRoot)
{
  if (userRoot.empty() || !userRoot.is_absolute())
  {
    return {};
  }
  auto normalized = userRoot.lexically_normal();
  while (normalized.has_relative_path() && normalized.filename().empty())
  {
    normalized = normalized.parent_path();
  }
  return normalized;
}

std::filesystem::path HotspotLibrary::modFolder() const
{
  const auto gamePath = m_map.gamePath();
  if (gamePath.empty())
  {
    return {};
  }
  const auto mods = enabledMods(m_map);
  return (gamePath / (mods.empty() ? defaultMod(m_map) : mods.back())).lexically_normal();
}

std::vector<std::filesystem::path> HotspotLibrary::roots() const
{
  if (!m_userRoot.empty())
  {
    return {m_userRoot};
  }
  if (const auto mod = modFolder(); !mod.empty())
  {
    return {(mod / "maps" / "hotspots").lexically_normal()};
  }
  return {};
}

std::filesystem::path HotspotLibrary::writeRootFor(const HotspotRoot root) const
{
  if (root == HotspotRoot::User)
  {
    return m_userRoot;
  }
  if (!m_userRoot.empty())
  {
    return {};
  }
  if (const auto mod = modFolder(); !mod.empty())
  {
    return (mod / "maps" / "hotspots").lexically_normal();
  }
  return {};
}

std::optional<HotspotRoot> HotspotLibrary::writeRoot() const
{
  if (!m_userRoot.empty())
  {
    return HotspotRoot::User;
  }
  if (!modFolder().empty())
  {
    return HotspotRoot::Mod;
  }
  return std::nullopt;
}

kdl::task_manager& HotspotLibrary::taskManager()
{
  if (!m_taskManager)
  {
    m_taskManager = std::make_unique<kdl::task_manager>(WorkerCount);
  }
  return *m_taskManager;
}

void HotspotLibrary::rescan()
{
  const auto gen = m_generation->fetch_add(1u, std::memory_order_relaxed) + 1u;
  m_pendingListing.reset();
  m_pendingEntries.clear();
  m_reusedEntries.clear();
  m_pendingDirectories.clear();
  m_pendingUpdates.clear();

  const auto activeRootKind = writeRoot();
  if (!activeRootKind)
  {
    m_scanning = false;
    const bool hadData = !m_entries.empty() || !m_directories.empty() || !m_scannedOnce;
    m_entries.clear();
    m_directories.clear();
    rebuildIndices();
    m_scannedOnce = true;
    if (hadData)
    {
      libraryDidChangeNotifier();
    }
    return;
  }

  const auto rootPath = writeRootFor(*activeRootKind);
  const auto generation = m_generation;
  m_scanning = true;

  m_pendingListing = taskManager().run_task(
    std::function<Listing()>{[rootKind = *activeRootKind, rootPath, generation, gen]() -> Listing {
      auto listing = Listing{};
      auto ec = std::error_code{};
      if (!std::filesystem::exists(rootPath, ec) || ec)
      {
        return listing;
      }

      listing.directories.push_back(rootPath.lexically_normal());

      struct StackEntry
      {
        std::filesystem::path dir;
        int depth;
      };
      auto stack = std::vector<StackEntry>{{rootPath, 0}};

      while (!stack.empty())
      {
        if (generation->load(std::memory_order_relaxed) != gen)
        {
          return listing;
        }
        const auto current = std::move(stack.back());
        stack.pop_back();

        auto iterEc = std::error_code{};
        auto it = std::filesystem::directory_iterator{
          current.dir, std::filesystem::directory_options::skip_permission_denied, iterEc};
        if (iterEc)
        {
          listing.warnings.push_back(
            fmt::format("Could not list {}: {}", current.dir, iterEc.message()));
          continue;
        }

        for (auto end = std::filesystem::directory_iterator{}; it != end;
             it.increment(iterEc))
        {
          if (iterEc)
          {
            break;
          }
          if (generation->load(std::memory_order_relaxed) != gen)
          {
            return listing;
          }

          const auto entryPath = it->path();
          auto statusEc = std::error_code{};
          const auto status = it->status(statusEc);
          if (statusEc)
          {
            continue;
          }

          if (std::filesystem::is_directory(status))
          {
            if (current.depth < HotspotMaxFolderDepth)
            {
              const auto normDir = entryPath.lexically_normal();
              listing.directories.push_back(normDir);
              stack.push_back({normDir, current.depth + 1});
            }
          }
          else if (
            std::filesystem::is_regular_file(status) && hasHotspotExtension(entryPath))
          {
            auto relEc = std::error_code{};
            const auto rel = std::filesystem::relative(entryPath, rootPath, relEc);
            if (relEc || rel.empty())
            {
              continue;
            }
            auto sizeEc = std::error_code{};
            const auto fileSize = std::filesystem::file_size(entryPath, sizeEc);
            auto timeEc = std::error_code{};
            const auto modTime = std::filesystem::last_write_time(entryPath, timeEc);
            if (sizeEc || timeEc)
            {
              continue;
            }
            const auto relStr = toUtf8String(rel);
            listing.files.push_back(ListedFile{
              rootKind,
              entryPath.lexically_normal(),
              rel.lexically_normal(),
              relStr,
              makePathKey(relStr),
              fileSize,
              modTime,
            });
          }
        }
      }

      std::ranges::sort(listing.directories);
      listing.directories.erase(
        std::unique(listing.directories.begin(), listing.directories.end()),
        listing.directories.end());
      return listing;
    }});
  scanStartedNotifier();
}

void HotspotLibrary::updateEntry(const std::filesystem::path& absolutePath)
{
  if (!hasHotspotExtension(absolutePath))
  {
    return;
  }
  if (m_scanning)
  {
    rescan();
    return;
  }

  const auto activeRootKind = writeRoot();
  if (!activeRootKind)
  {
    return;
  }
  const auto rootPath = writeRootFor(*activeRootKind);
  if (rootPath.empty())
  {
    return;
  }

  auto ec = std::error_code{};
  if (!std::filesystem::exists(absolutePath, ec) || ec)
  {
    rescan();
    return;
  }

  auto relEc = std::error_code{};
  const auto rel = std::filesystem::relative(absolutePath, rootPath, relEc);
  if (relEc || rel.empty() || toUtf8String(rel).starts_with(".."))
  {
    return;
  }

  auto sizeEc = std::error_code{};
  const auto fileSize = std::filesystem::file_size(absolutePath, sizeEc);
  auto timeEc = std::error_code{};
  const auto modTime = std::filesystem::last_write_time(absolutePath, timeEc);
  if (sizeEc || timeEc)
  {
    rescan();
    return;
  }

  const auto relStr = toUtf8String(rel);
  const auto pathKey = makePathKey(relStr);
  const auto fullKey = makeEntryKey(*activeRootKind, pathKey);
  const auto seq = ++m_nextUpdateSequence;
  m_updateSequences[fullKey] = seq;

  m_pendingUpdates.push_back(PendingUpdate{
    fullKey,
    seq,
    taskManager().run_task(std::function<HotspotEntry()>{[rootKind = *activeRootKind,
                            absPath = absolutePath.lexically_normal(),
                            relPath = rel.lexically_normal(),
                            relStr,
                            pathKey,
                            fileSize,
                            modTime]() {
      return parseEntryFromDisk(
        rootKind, absPath, relPath, relStr, pathKey, fileSize, modTime);
    }}),
  });
  scanStartedNotifier();
}

void HotspotLibrary::startParsing(Listing listing)
{
  for (const auto& warning : listing.warnings)
  {
    m_map.logger().warn() << warning;
  }

  m_pendingDirectories = std::move(listing.directories);
  m_reusedEntries.clear();
  m_pendingEntries.clear();

  for (auto& file : listing.files)
  {
    const auto fullKey = makeEntryKey(file.root, file.pathKey);
    if (const auto it = m_entriesByKey.find(fullKey); it != m_entriesByKey.end())
    {
      auto* existing = it->second;
      if (
        existing->isValid() && existing->fileSize == file.fileSize
        && existing->modificationTime == file.modificationTime)
      {
        m_reusedEntries.push_back(existing);
        continue;
      }
    }

    m_pendingEntries.push_back(taskManager().run_task(std::function<HotspotEntry()>{[file = std::move(file)]() mutable {
      return parseEntryFromDisk(
        file.root,
        std::move(file.absolutePath),
        std::move(file.relativePath),
        std::move(file.relativePathString),
        std::move(file.pathKey),
        file.fileSize,
        file.modificationTime);
    }}));
  }
}

bool HotspotLibrary::integrateScan()
{
  auto nextEntries = std::vector<std::unique_ptr<HotspotEntry>>{};
  nextEntries.reserve(m_reusedEntries.size() + m_pendingEntries.size());

  auto reusedSet = std::unordered_set<HotspotEntry*>{
    m_reusedEntries.begin(), m_reusedEntries.end()};
  const bool countChanged =
    (m_reusedEntries.size() + m_pendingEntries.size()) != m_entries.size();
  bool anyChanged = !m_scannedOnce || countChanged || !m_pendingEntries.empty()
                    || m_directories != m_pendingDirectories;

  for (auto& existing : m_entries)
  {
    if (reusedSet.contains(existing.get()))
    {
      nextEntries.push_back(std::move(existing));
    }
  }

  for (auto& fut : m_pendingEntries)
  {
    nextEntries.push_back(std::make_unique<HotspotEntry>(fut.get()));
  }

  std::ranges::sort(nextEntries, [](const auto& lhs, const auto& rhs) {
    if (lhs->root != rhs->root)
    {
      return static_cast<int>(lhs->root) < static_cast<int>(rhs->root);
    }
    return lhs->relativePathString < rhs->relativePathString;
  });

  m_entries = std::move(nextEntries);
  m_directories = std::move(m_pendingDirectories);
  m_reusedEntries.clear();
  m_pendingEntries.clear();
  m_scanning = false;
  m_scannedOnce = true;

  rebuildIndices();
  return anyChanged;
}

bool HotspotLibrary::integrateUpdate(std::unique_ptr<HotspotEntry> entry)
{
  const auto key = entry->pathKey;
  if (const auto it = m_entriesByKey.find(key); it != m_entriesByKey.end())
  {
    *(it->second) = std::move(*entry);
  }
  else
  {
    m_entries.push_back(std::move(entry));
    std::ranges::sort(m_entries, [](const auto& lhs, const auto& rhs) {
      if (lhs->root != rhs->root)
      {
        return static_cast<int>(lhs->root) < static_cast<int>(rhs->root);
      }
      return lhs->relativePathString < rhs->relativePathString;
    });
  }
  rebuildIndices();
  return true;
}

void HotspotLibrary::rebuildIndices()
{
  m_entriesByKey.clear();
  m_entriesByMaterial.clear();

  for (const auto& entry : m_entries)
  {
    m_entriesByKey[entry->pathKey] = entry.get();
    if (!entry->isValid())
    {
      continue;
    }
    for (const auto& mat : allSheetMaterials(entry->sheet))
    {
      const auto lowerMat = kdl::str_to_lower(mat);
      auto& vec = m_entriesByMaterial[lowerMat];
      if (std::ranges::find(vec, entry.get()) == vec.end())
      {
        vec.push_back(entry.get());
      }
    }
  }
}

void HotspotLibrary::processPendingResults()
{
  bool changed = false;

  if (m_pendingListing)
  {
    if (
      m_pendingListing->wait_for(std::chrono::milliseconds(0))
      == std::future_status::ready)
    {
      auto listing = m_pendingListing->get();
      m_pendingListing.reset();
      startParsing(std::move(listing));
    }
  }

  if (m_scanning && !m_pendingListing)
  {
    const bool allReady = std::ranges::all_of(m_pendingEntries, [](const auto& fut) {
      return fut.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready;
    });
    if (allReady)
    {
      if (integrateScan())
      {
        changed = true;
      }
    }
  }

  for (auto it = m_pendingUpdates.begin(); it != m_pendingUpdates.end();)
  {
    if (it->future.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready)
    {
      auto updated = std::make_unique<HotspotEntry>(it->future.get());
      const auto latestSeq = m_updateSequences[it->key];
      const bool isLatest = it->sequence == latestSeq;
      it = m_pendingUpdates.erase(it);
      if (isLatest && integrateUpdate(std::move(updated)))
      {
        changed = true;
      }
    }
    else
    {
      ++it;
    }
  }

  if (changed)
  {
    if (
      const auto& selectedKey = m_map.selectedHotspotSheetKey();
      !selectedKey.empty())
    {
      const auto* activeEntry = entryForKey(selectedKey);
      if (!activeEntry || !activeEntry->isValid())
      {
        m_map.setSelectedHotspotSheetKey({});
      }
    }
    libraryDidChangeNotifier();
  }
}

bool HotspotLibrary::scanning() const
{
  return m_scanning || !m_pendingUpdates.empty();
}

bool HotspotLibrary::scannedOnce() const
{
  return m_scannedOnce;
}

const std::vector<std::unique_ptr<HotspotEntry>>& HotspotLibrary::entries() const
{
  return m_entries;
}

const std::vector<std::filesystem::path>& HotspotLibrary::directories() const
{
  return m_directories;
}

const HotspotEntry* HotspotLibrary::find(
  const HotspotRoot root, const std::filesystem::path& relativePath) const
{
  const auto key = makeEntryKey(root, makePathKey(toUtf8String(relativePath)));
  return entryForKey(key);
}

const HotspotEntry* HotspotLibrary::entryForKey(std::string_view key) const
{
  if (key.find('\\') == std::string_view::npos)
  {
    const auto it = m_entriesByKey.find(key);
    return it != m_entriesByKey.end() ? it->second : nullptr;
  }
  const auto lookup = makePathKey(std::string{key});
  const auto it = m_entriesByKey.find(lookup);
  return it != m_entriesByKey.end() ? it->second : nullptr;
}

const HotspotEntry* HotspotLibrary::entryForAbsolutePath(
  const std::filesystem::path& absolutePath) const
{
  const auto norm = absolutePath.lexically_normal();
  const auto normKey = makePathKey(toUtf8String(norm));
  for (const auto& entry : m_entries)
  {
    if (makePathKey(toUtf8String(entry->absolutePath.lexically_normal())) == normKey)
    {
      return entry.get();
    }
  }
  return nullptr;
}

std::string HotspotLibrary::payloadFor(const HotspotEntry& entry) const
{
  return (entry.root == HotspotRoot::User ? PayloadPrefixUser : PayloadPrefixMod)
         + entry.relativePathString;
}

const HotspotEntry* HotspotLibrary::fromPayload(const std::string& payload) const
{
  if (!payload.starts_with(PayloadPrefix))
  {
    return nullptr;
  }
  return entryForKey(std::string_view{payload}.substr(PayloadPrefix.size()));
}

const std::vector<const HotspotEntry*>& HotspotLibrary::sheetsForMaterial(
  std::string_view materialName) const
{
  static const auto empty = std::vector<const HotspotEntry*>{};
  const auto it = m_entriesByMaterial.find(materialName);
  return it != m_entriesByMaterial.end() ? it->second : empty;
}

bool HotspotLibrary::isHotspotMaterial(std::string_view materialName) const
{
  return !sheetsForMaterial(materialName).empty();
}

const HotspotEntry* HotspotLibrary::defaultSheetForMaterial(
  std::string_view materialName, std::string_view preferredSheetKey) const
{
  const auto& sheets = sheetsForMaterial(materialName);
  if (sheets.empty())
  {
    return nullptr;
  }
  if (!preferredSheetKey.empty())
  {
    if (preferredSheetKey.find('\\') == std::string_view::npos)
    {
      for (const auto* entry : sheets)
      {
#ifdef _WIN32
        if (CiStringEqual{}(entry->pathKey, preferredSheetKey))
#else
        if (entry->pathKey == preferredSheetKey)
#endif
        {
          return entry;
        }
      }
    }
    else
    {
      const auto prefLower = makePathKey(std::string{preferredSheetKey});
      for (const auto* entry : sheets)
      {
        if (entry->pathKey == prefLower)
        {
          return entry;
        }
      }
    }
  }
  return sheets.front();
}

std::string hotspotTimestamp()
{
  const auto now = std::chrono::system_clock::now();
  const auto tt = std::chrono::system_clock::to_time_t(now);
  auto tmBuf = std::tm{};
#ifdef _WIN32
  localtime_s(&tmBuf, &tt);
#else
  localtime_r(&tt, &tmBuf);
#endif
  auto oss = std::ostringstream{};
  oss << std::put_time(&tmBuf, "%Y-%m-%dT%H:%M:%S");
  return oss.str();
}

Result<std::filesystem::path> hotspotFilePath(
  const HotspotLibrary& library, const SaveHotspotOptions& options)
{
  const auto rootKind = options.root.has_value() ? options.root : library.writeRoot();
  if (!rootKind)
  {
    return Error{"No hotspot folder is configured"};
  }
  const auto rootDir = library.writeRootFor(*rootKind);
  if (rootDir.empty())
  {
    return Error{"Hotspot library root is unavailable"};
  }

  const auto fileName = sanitizePathSegment(options.name);
  if (fileName.empty())
  {
    return Error{"Hotspot sheet name is empty"};
  }

  auto fullPath = rootDir;
  if (!options.category.empty())
  {
    if (options.category.is_absolute() || options.category.has_root_name())
    {
      return Error{"Hotspot category must be a relative folder"};
    }
    for (const auto& part : options.category)
    {
      const auto s = toUtf8String(part);
      if (s == "." || s.empty())
      {
        continue;
      }
      if (s == "..")
      {
        return Error{"Hotspot category cannot leave the hotspot folder"};
      }
      const auto clean = sanitizePathSegment(s);
      if (clean.empty())
      {
        return Error{"Hotspot category contains an invalid folder name"};
      }
      fullPath /= clean;
    }
  }

  fullPath /= (fileName + ".hotspot");
  return fullPath.lexically_normal();
}

Result<std::filesystem::path> saveHotspotSheet(
  const HotspotLibrary& library,
  HotspotSheet sheet,
  const SaveHotspotOptions& options)
{
  auto pathResult = hotspotFilePath(library, options);
  if (pathResult.is_error())
  {
    return std::get<Error>(pathResult.error());
  }
  const auto& path = pathResult.value();

  // Preserve previous layout history (D22) when overwriting an existing sheet whose
  // islands changed.
  auto ec = std::error_code{};
  if (std::filesystem::exists(path, ec) && !ec)
  {
    if (auto existingText = readTextFile(path); existingText.is_success())
    {
      if (auto existingSheet = parseHotspotSheet(existingText.value());
          existingSheet.is_success())
      {
        sheet.previousLayouts = existingSheet.value().previousLayouts;
        if (islandsLayoutChanged(existingSheet.value(), sheet))
        {
          sheet.previousLayouts.push_back(HotspotLayoutSnapshot{
            existingSheet.value().saved,
            existingSheet.value().imageWidth,
            existingSheet.value().imageHeight,
            existingSheet.value().inset,
            existingSheet.value().islands,
            existingSheet.value().looseMode,
            existingSheet.value().density,
          });
        }
        // Preserve unknown keys from disk if caller doesn't carry them
        if (sheet.unknownKeys.empty() && !existingSheet.value().unknownKeys.empty())
        {
          sheet.unknownKeys = existingSheet.value().unknownKeys;
        }
      }
    }
  }

  sheet.version = HotspotFormatVersion;
  sheet.name = options.name;
  sheet.tags = options.tags;
  sheet.description = foldHotspotDescription(options.description);
  sheet.saved = hotspotTimestamp();

  const auto text = serializeHotspotSheet(sheet);
  if (auto writeRes = writeTextFile(path, text); writeRes.is_error())
  {
    return std::get<Error>(writeRes.error());
  }
  return path;
}

} // namespace tb::mdl
