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

#include <QIcon>
#include <QImage>
#include <QWidget>

#include "base/NotifierConnection.h"
#include "mdl/Palette.h"

#include <cstdint>
#include <deque>
#include <filesystem>
#include <list>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>

class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QListWidgetItem;
class QPushButton;
class QStackedWidget;
class QThreadPool;
class QTimer;

namespace tb::mdl
{
struct HotspotEntry;
} // namespace tb::mdl

namespace tb::ui
{
class AppController;
class MapDocument;

/**
 * Hotspot sheet list browser hosted inside HotspotInspector.
 * Lists `.hotspot` sheets from `HotspotLibrary`, filters by folder category / search text
 * (name, `tag:<t>`, material), renders island-layout thumbnails, and selects sheets for
 * previewing and region toggling (never auto-applies on click or drag).
 */
class HotspotBrowser : public QWidget
{
  Q_OBJECT
private:
  AppController& m_appController;
  MapDocument& m_document;

  QLineEdit* m_searchBox = nullptr;
  QComboBox* m_categoryCombo = nullptr;
  QPushButton* m_createButton = nullptr;
  QPushButton* m_rescanButton = nullptr;
  QWidget* m_activeSheetBanner = nullptr;
  QLabel* m_activeSheetLabel = nullptr;
  QPushButton* m_clearActiveSheetButton = nullptr;
  QStackedWidget* m_stack = nullptr;
  QListWidget* m_listWidget = nullptr;
  QLabel* m_emptyLabel = nullptr;

  struct CachedThumb
  {
    std::string hash;
    QIcon icon;
    bool hasTexture = false;
    std::list<std::string>::iterator lruIt;
  };
  struct CachedMaterialThumb
  {
    QImage image;
    std::list<std::string>::iterator lruIt;
  };
  std::list<std::string> m_thumbLru;
  std::unordered_map<std::string, CachedThumb> m_thumbCache;
  std::list<std::string> m_materialThumbLru;
  std::unordered_map<std::string, CachedMaterialThumb> m_materialThumbCache;
  std::unordered_map<std::string, std::string> m_pendingThumbHashes;
  std::deque<std::pair<std::string, std::string>> m_thumbQueue;
  size_t m_inFlightThumbJobs = 0u;
  std::unique_ptr<QThreadPool> m_thumbPool;
  QTimer* m_thumbDispatchTimer = nullptr;
  uint64_t m_thumbGeneration = 0;
  bool m_deferred = false;
  bool m_stale = false;
  mutable std::optional<mdl::Palette> m_cachedPalette;
  mutable bool m_paletteLoaded = false;

  NotifierConnection m_notifierConnection;

public:
  HotspotBrowser(
    AppController& appController,
    MapDocument& document,
    QWidget* parent = nullptr,
    bool startDeferred = false);
  ~HotspotBrowser() override;

  void selectSheetByKey(const std::string& sheetKey);
  void refresh();
  void setDeferred(bool deferred);
  bool isDeferred() const { return m_deferred; }
  void refreshIfStale();
  size_t thumbCacheSize() const { return m_thumbCache.size(); }

signals:
  void createHotspotRequested();
  void editHotspotSheetRequested(const std::filesystem::path& absolutePath);

private:
  void createGui();
  void connectObservers();

  void invalidateThumbCaches();
  void rebuildCategories();
  void populateList();
  void updateEmptyState(bool hasAnyEntries);
  void syncSelectionFromSession();

  const CachedThumb& thumbnailFor(const mdl::HotspotEntry& entry);
  void enqueueAsyncThumbnail(const mdl::HotspotEntry& entry);
  void pumpThumbnailQueue();
  void touchMaterialThumbCache(const std::string& lowerMatKey, QImage img);
  QPixmap buildVectorThumbnailPixmap(const mdl::HotspotEntry& entry) const;
  QString buildTooltip(const mdl::HotspotEntry& entry) const;

  void onItemClicked(QListWidgetItem* item);
  void onContextMenuRequested(const QPoint& pos);

  void duplicateSheet(const mdl::HotspotEntry& entry);
  void deleteSheet(const mdl::HotspotEntry& entry);
};

} // namespace tb::ui
