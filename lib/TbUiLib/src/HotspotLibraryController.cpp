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

#include "ui/HotspotLibraryController.h"

#include <QApplication>
#include <QDir>
#include <QFileSystemWatcher>
#include <QMessageBox>
#include <QPointer>
#include <QPushButton>
#include <QStringList>
#include <QTimer>
#include <QWidget>

#include "base/PreferenceManager.h"
#include "mdl/GameInfo.h"
#include "mdl/HotspotLibrary.h"
#include "mdl/Map.h"
#include "mdl/Map_Hotspots.h"
#include "ui/MapDocument.h"
#include "ui/QPathUtils.h"

#include "kd/invoke.h"
#include "kd/string_format.h"

namespace tb::ui
{
namespace
{

using namespace std::chrono_literals;

constexpr auto ScanPollInterval = 50ms;
constexpr auto WatchDebounceInterval = 500ms;
constexpr auto OwnWriteInterval = 2s;

std::string normalizeWatchKey(const std::filesystem::path& path)
{
  const auto str = path.lexically_normal().generic_u8string();
  auto utf8 = std::string{str.begin(), str.end()};
#ifdef _WIN32
  return kdl::str_to_lower(utf8);
#else
  return utf8;
#endif
}

} // namespace

HotspotLibraryController::HotspotLibraryController(MapDocument& document, QObject* parent)
  : QObject{parent}
  , m_document{document}
  , m_scanPollTimer{new QTimer{this}}
  , m_watchDebounceTimer{new QTimer{this}}
  , m_watcher{new QFileSystemWatcher{this}}
{
  m_scanPollTimer->setInterval(ScanPollInterval);
  connect(
    m_scanPollTimer, &QTimer::timeout, this, &HotspotLibraryController::pollScanResults);

  m_watchDebounceTimer->setSingleShot(true);
  m_watchDebounceTimer->setInterval(WatchDebounceInterval);
  connect(
    m_watchDebounceTimer,
    &QTimer::timeout,
    this,
    &HotspotLibraryController::rescanNow);

  connect(
    m_watcher,
    &QFileSystemWatcher::directoryChanged,
    this,
    &HotspotLibraryController::handleWatchedChange);
  connect(
    m_watcher,
    &QFileSystemWatcher::fileChanged,
    this,
    &HotspotLibraryController::handleWatchedChange);

  connectObservers();
  startScanPollIfNeeded();
  syncWatchPaths();
}

HotspotLibraryController::~HotspotLibraryController() = default;

void HotspotLibraryController::noteOwnWrite(const std::filesystem::path& absolutePath)
{
  const auto now = std::chrono::steady_clock::now();
  m_ownWrites[normalizeWatchKey(absolutePath)] = now;
  if (const auto parent = absolutePath.parent_path(); !parent.empty())
  {
    m_ownWrites[normalizeWatchKey(parent)] = now;
  }
  m_document.map().hotspotLibrary().updateEntry(absolutePath);
  startScanPollIfNeeded();
}

void HotspotLibraryController::rescanNow()
{
  m_document.map().hotspotLibrary().rescan();
  startScanPollIfNeeded();
}

void HotspotLibraryController::connectObservers()
{
  m_notifierConnection += m_document.documentWasLoadedNotifier.connect([this]() {
    ++m_documentGeneration;
    m_promptedSheetHashes.clear();
    startScanPollIfNeeded();
    syncWatchPaths();
  });

  m_notifierConnection += m_document.hotspotLibraryDidChangeNotifier.connect([this]() {
    syncWatchPaths();
    QTimer::singleShot(0, this, &HotspotLibraryController::checkChangedSheetsForRefit);
  });

  m_notifierConnection += m_document.hotspotLibraryScanStartedNotifier.connect([this]() {
    startScanPollIfNeeded();
  });

  auto& prefs = PreferenceManager::instance();
  m_notifierConnection +=
    prefs.preferenceDidChangeNotifier.connect([this](const std::filesystem::path& path) {
      const auto& gameInfo = m_document.map().gameInfo();
      if (
        path == gameInfo.gamePathPreference.path
        || path == gameInfo.hotspotPathPreference.path)
      {
        startScanPollIfNeeded();
      }
    });
}

void HotspotLibraryController::syncWatchPaths()
{
  m_syncedDuringPoll = true;

  const auto normalizePath = [](const QString& p) {
    return QDir::cleanPath(QDir::fromNativeSeparators(p));
  };

  const auto existingFiles = m_watcher->files();
  if (!existingFiles.isEmpty())
  {
    m_watcher->removePaths(existingFiles);
  }

  auto desired = QStringList{};
  const auto& lib = m_document.map().hotspotLibrary();
  for (const auto& dir : lib.directories())
  {
    auto ec = std::error_code{};
    if (std::filesystem::exists(dir, ec) && !ec)
    {
      desired.push_back(normalizePath(pathAsQString(dir)));
    }
  }
  if (desired.isEmpty())
  {
    for (const auto& root : lib.roots())
    {
      auto ec = std::error_code{};
      if (std::filesystem::exists(root, ec) && !ec)
      {
        desired.push_back(normalizePath(pathAsQString(root)));
      }
    }
  }
  desired.sort();
  desired.removeDuplicates();

  auto existingDirs = QStringList{};
  for (const auto& dir : m_watcher->directories())
  {
    existingDirs.push_back(normalizePath(dir));
  }
  existingDirs.sort();
  existingDirs.removeDuplicates();
  if (existingDirs == desired)
  {
    return;
  }

  auto toRemove = QStringList{};
  auto toAdd = QStringList{};
  auto itOld = existingDirs.cbegin();
  auto itNew = desired.cbegin();
  while (itOld != existingDirs.cend() && itNew != desired.cend())
  {
    if (*itOld < *itNew)
    {
      toRemove.push_back(*itOld);
      ++itOld;
    }
    else if (*itNew < *itOld)
    {
      toAdd.push_back(*itNew);
      ++itNew;
    }
    else
    {
      ++itOld;
      ++itNew;
    }
  }
  while (itOld != existingDirs.cend())
  {
    toRemove.push_back(*itOld);
    ++itOld;
  }
  while (itNew != desired.cend())
  {
    toAdd.push_back(*itNew);
    ++itNew;
  }

  if (!toRemove.isEmpty())
  {
    m_watcher->removePaths(toRemove);
  }
  if (!toAdd.isEmpty())
  {
    m_watcher->addPaths(toAdd);
  }
}

void HotspotLibraryController::startScanPollIfNeeded()
{
  if (m_document.map().hotspotLibrary().scanning() && !m_scanPollTimer->isActive())
  {
    m_scanPollTimer->start();
  }
}

void HotspotLibraryController::pollScanResults()
{
  auto& lib = m_document.map().hotspotLibrary();
  m_syncedDuringPoll = false;
  lib.processPendingResults();
  if (!lib.scanning())
  {
    m_scanPollTimer->stop();
    if (!m_syncedDuringPoll)
    {
      syncWatchPaths();
    }
  }
}

bool HotspotLibraryController::isRecentOwnWrite(const std::filesystem::path& path)
{
  const auto now = std::chrono::steady_clock::now();
  for (auto it = m_ownWrites.begin(); it != m_ownWrites.end();)
  {
    if (now - it->second > OwnWriteInterval)
    {
      it = m_ownWrites.erase(it);
    }
    else
    {
      ++it;
    }
  }
  return m_ownWrites.contains(normalizeWatchKey(path));
}

void HotspotLibraryController::handleWatchedChange(const QString& path)
{
  if (isRecentOwnWrite(pathFromQString(path)))
  {
    return;
  }
  m_watchDebounceTimer->start();
}

void HotspotLibraryController::checkChangedSheetsForRefit()
{
  const auto self = QPointer<HotspotLibraryController>{this};
  const auto startGen = m_documentGeneration;
  {
    auto& map = m_document.map();
    if (m_promptOpen || !map.isCurrentDocumentStateObservable() || map.isTransactionActive())
    {
      return;
    }
  }
  if (QApplication::activeModalWidget() != nullptr)
  {
    QTimer::singleShot(500, this, &HotspotLibraryController::checkChangedSheetsForRefit);
    return;
  }

  // Snapshot candidate path keys BEFORE showing any modal dialog, because a background
  // scan or file-watcher update while QMessageBox::exec() is running could replace
  // HotspotLibrary::m_entries and invalidate raw entry pointers.
  auto candidateKeys = std::vector<std::string>{};
  for (const auto& entryPtr : m_document.map().hotspotLibrary().entries())
  {
    if (!entryPtr || !entryPtr->isValid() || entryPtr->sheet.previousLayouts.empty())
    {
      continue;
    }
    const auto prevIt = m_promptedSheetHashes.find(entryPtr->pathKey);
    if (prevIt != m_promptedSheetHashes.end() && prevIt->second == entryPtr->hash)
    {
      continue;
    }
    candidateKeys.push_back(entryPtr->pathKey);
  }

  for (const auto& key : candidateKeys)
  {
    if (!self || self->m_documentGeneration != startGen)
    {
      return;
    }
    auto& map = self->m_document.map();
    if (!map.isCurrentDocumentStateObservable() || map.isTransactionActive())
    {
      return;
    }

    const auto* entryPtr = map.hotspotLibrary().entryForKey(key);
    if (!entryPtr || !entryPtr->isValid() || entryPtr->sheet.previousLayouts.empty())
    {
      continue;
    }

    const auto prevIt = self->m_promptedSheetHashes.find(key);
    if (prevIt != self->m_promptedSheetHashes.end() && prevIt->second == entryPtr->hash)
    {
      continue;
    }
    self->m_promptedSheetHashes[key] = entryPtr->hash;

    const auto entrySnapshot = *entryPtr;
    const auto matches = mdl::findFacesFittedToPreviousLayouts(map, entrySnapshot);
    if (matches.editableFaces.empty() && matches.lockedFaces.empty())
    {
      continue;
    }

    self->m_promptOpen = true;
    const auto resetPromptOpen = kdl::invoke_later{[self]() {
      if (self)
      {
        self->m_promptOpen = false;
      }
    }};

    auto msgText =
      tr("Hotspot sheet '%1' has changed.\n\n%2 editable face(s) in this map match its "
         "previous layout.")
        .arg(QString::fromStdString(entrySnapshot.sheet.name))
        .arg(matches.editableFaces.size());
    if (!matches.lockedFaces.empty())
    {
      msgText += tr("\n%1 face(s) in locked layers/objects will be left unchanged.")
                   .arg(matches.lockedFaces.size());
    }

    auto* parentWidget = qobject_cast<QWidget*>(self->parent());
    auto* box = new QMessageBox{parentWidget};
    const auto boxGuard = QPointer<QMessageBox>{box};
    box->setWindowTitle(tr("Hotspot Sheet Changed"));
    box->setIcon(QMessageBox::Question);
    box->setText(msgText);
    auto* updateBtn = box->addButton(tr("Update"), QMessageBox::AcceptRole);
    updateBtn->setEnabled(!matches.editableFaces.empty());
    box->addButton(tr("Not now"), QMessageBox::RejectRole);
    box->exec();

    const bool clickedUpdate = boxGuard && boxGuard->clickedButton() == updateBtn;
    if (boxGuard)
    {
      delete boxGuard.data();
    }

    if (!self || self->m_documentGeneration != startGen)
    {
      return;
    }
    auto& curMap = self->m_document.map();
    if (!curMap.isCurrentDocumentStateObservable() || curMap.isTransactionActive())
    {
      return;
    }

    if (clickedUpdate)
    {
      const auto* latestEntry = curMap.hotspotLibrary().entryForKey(key);
      const auto targetEntry =
        (latestEntry && latestEntry->isValid()) ? *latestEntry : entrySnapshot;
      const auto freshMatches = mdl::findFacesFittedToPreviousLayouts(curMap, targetEntry);
      if (!freshMatches.editableFaces.empty())
      {
        mdl::refitChangedSheetFaces(curMap, targetEntry, freshMatches.editableFaces);
      }
    }
  }
}

} // namespace tb::ui
