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

#include <QObject>

#include "base/NotifierConnection.h"

#include <chrono>
#include <filesystem>
#include <unordered_map>

class QFileSystemWatcher;
class QTimer;

namespace tb::ui
{
class MapDocument;

/**
 * Keeps `Map::hotspotLibrary()` scanned, pumped, and folder-watched for the entire
 * lifetime of a MapWindow, even when the Face Inspector's Hotspots tab is never opened
 * (HS A7 / B1).
 */
class HotspotLibraryController : public QObject
{
  Q_OBJECT
private:
  MapDocument& m_document;
  QTimer* m_scanPollTimer = nullptr;
  QTimer* m_watchDebounceTimer = nullptr;
  QFileSystemWatcher* m_watcher = nullptr;
  std::unordered_map<std::string, std::chrono::steady_clock::time_point> m_ownWrites;
  std::unordered_map<std::string, std::string> m_promptedSheetHashes;
  bool m_promptOpen = false;
  bool m_syncedDuringPoll = false;
  uint64_t m_documentGeneration = 0;
  NotifierConnection m_notifierConnection;

public:
  explicit HotspotLibraryController(MapDocument& document, QObject* parent = nullptr);
  ~HotspotLibraryController() override;

  /**
   * Suppresses folder-watch rescans caused by our own write for 2 seconds and schedules
   * an immediate single-entry update in the library.
   */
  void noteOwnWrite(const std::filesystem::path& absolutePath);

  void rescanNow();

private:
  void connectObservers();
  void syncWatchPaths();
  void startScanPollIfNeeded();
  void pollScanResults();
  void handleWatchedChange(const QString& path);
  bool isRecentOwnWrite(const std::filesystem::path& path);
  void checkChangedSheetsForRefit();
};

} // namespace tb::ui
