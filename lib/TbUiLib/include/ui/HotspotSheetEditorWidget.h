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

#include <QImage>
#include <QPointer>
#include <QWidget>

#include "base/NotifierConnection.h"
#include "mdl/HotspotSheet.h"
#include "mdl/Palette.h"

#include <filesystem>
#include <list>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QListWidgetItem;
class QProgressBar;
class QPushButton;
class QShowEvent;
class QSlider;
class QSpinBox;
class QSplitter;
class QUndoStack;
class QVariantAnimation;

namespace tb::ui
{
class AppController;
class CollapsibleBladePane;
class HotspotLibraryController;
class HotspotSheetCanvas;
class MapDocument;

/**
 * Hotspot Sheet authoring tab inside TextureDoc.
 * Hosts the 2D canvas, island list, per-island & sheet properties, live validation bar,
 * multi-source companion MaterialBrowser integration, Loose-texture save button, and
 * Bake-as-unified-atlas button with 4096-family modal warning & 1 s completion pulse.
 */
class HotspotSheetEditorWidget : public QWidget
{
  Q_OBJECT
private:
  AppController& m_appController;
  MapDocument& m_document;
  HotspotLibraryController* m_libraryController = nullptr;

  mdl::HotspotSheet m_sheet;
  std::filesystem::path m_filePath;
  bool m_dirty = false;
  bool m_seedEdited = false;
  QUndoStack* m_undoStack = nullptr;
  QPointer<QWidget> m_multiSourceBrowserWindow;
  struct CachedPreviewEntry
  {
    QImage image;
    int nativeWidth = 0;
    int nativeHeight = 0;
    size_t byteSize = 0;
    std::list<std::string>::iterator lruIt;
  };
  struct LoadedPreviewImage
  {
    QImage image;
    int nativeWidth = 0;
    int nativeHeight = 0;
  };

  NotifierConnection m_notifierConnection;
  std::list<std::string> m_previewCacheLru;
  std::unordered_map<std::string, CachedPreviewEntry> m_previewImageCache;
  size_t m_previewCacheBytes = 0;
  std::string m_lastPreviewSignature;
  std::optional<mdl::Palette> m_cachedPalette;
  bool m_paletteLoaded = false;

  HotspotSheetCanvas* m_canvas = nullptr;
  QSplitter* m_splitter = nullptr;
  CollapsibleBladePane* m_rightBladePane = nullptr;
  bool m_stateRestored = false;

  // Toolbar controls
  QPushButton* m_drawIslandBtn = nullptr;
  QPushButton* m_drawPolygonBtn = nullptr;
  QPushButton* m_splitBtn = nullptr;
  QPushButton* m_deleteBtn = nullptr;
  QPushButton* m_multiSourceBtn = nullptr;
  QPushButton* m_repackBtn = nullptr;
  QComboBox* m_channelCombo = nullptr;
  QSlider* m_mipSlider = nullptr;
  QLabel* m_mipLabel = nullptr;

  // Right inspector controls
  QListWidget* m_islandList = nullptr;

  // Island fields
  QSpinBox* m_islandX = nullptr;
  QSpinBox* m_islandY = nullptr;
  QSpinBox* m_islandW = nullptr;
  QSpinBox* m_islandH = nullptr;
  QDoubleSpinBox* m_islandWorldW = nullptr;
  QDoubleSpinBox* m_islandWorldH = nullptr;
  QComboBox* m_islandKind = nullptr;
  QCheckBox* m_islandTurns = nullptr;
  QCheckBox* m_islandMirror = nullptr;
  QDoubleSpinBox* m_islandWeight = nullptr;
  QSpinBox* m_islandSeed = nullptr;
  QPushButton* m_islandShuffleSeedBtn = nullptr;
  QLineEdit* m_islandTag = nullptr;
  QLineEdit* m_islandName = nullptr;
  QLabel* m_islandSourceMatLabel = nullptr;
  QLabel* m_islandFitLabel = nullptr;

  // Sheet fields
  QLineEdit* m_materialsEdit = nullptr;
  QPushButton* m_addCurrentMatBtn = nullptr;
  QComboBox* m_layoutCombo = nullptr;
  QDoubleSpinBox* m_densitySpin = nullptr;
  QDoubleSpinBox* m_toleranceSpin = nullptr;
  QSpinBox* m_snapSpin = nullptr;
  QSpinBox* m_insetSpin = nullptr;

  // Validation & Output buttons
  QLabel* m_validationLabel = nullptr;
  QPushButton* m_saveLooseBtn = nullptr;
  QPushButton* m_bakeAtlasBtn = nullptr;
  QProgressBar* m_bakePulseBar = nullptr;
  QVariantAnimation* m_bakePulseAnim = nullptr;

public:
  HotspotSheetEditorWidget(
    AppController& appController,
    MapDocument& document,
    HotspotLibraryController* libraryController,
    QWidget* parent = nullptr);
  ~HotspotSheetEditorWidget() override;

  void loadSheet(const mdl::HotspotSheet& sheet, const std::filesystem::path& filePath = {});
  const mdl::HotspotSheet& sheet() const;
  const std::filesystem::path& filePath() const;
  bool isDirty() const;
  QUndoStack* undoStack() const;
  HotspotSheetCanvas* canvas() const;
  QListWidget* islandList() const;
  CollapsibleBladePane* rightBladePane() const;
  void saveSplitterState() const;
  void restoreSplitterState();

  void openMultiSourceBrowser();
  void closeMultiSourceBrowser();
  void addMaterialAsPackedRegion(const std::string& materialName);
  void repackAllLooseRegions();

  bool saveLooseSheet(bool saveAs = false);
  bool bakeUnifiedAtlas();

  void duplicateSelectedIslands();
  void deleteSelectedIslands();
  void splitSelectedIsland();
  void zoomToFit();

  static bool confirm4096AtlasBake(QWidget* parent, int width, int height);

signals:
  void dirtyStateChanged(bool dirty);
  void filePathChanged(const std::filesystem::path& path);
  void sheetTitleChanged(const QString& title);

protected:
  void showEvent(QShowEvent* event) override;

private:
  void createGui();
  void connectObservers();
  void invalidatePreviewCache();
  void prunePreviewCacheForSheet(const mdl::HotspotSheet& sheet);
  const std::optional<mdl::Palette>& cachedPalette();
  LoadedPreviewImage loadCachedPreviewImage(
    const std::string& materialName, const std::string& chStr);
  void assignMaterialToIsland(uint32_t islandId, const std::string& materialName);
  void pushSheetEdit(const mdl::HotspotSheet& nextSheet, const QString& label);
  void applySheetSnapshot(const mdl::HotspotSheet& sheet);
  void reloadPreviewImages();
  void syncIslandList();
  void syncIslandPropertyFields();
  void syncSheetPropertyFields();
  void updateValidationBanner();
  void setDirty(bool dirty);
  void triggerBakeCompletionPulse();

  void onIslandPropertyEdited();
  void onSheetPropertyEdited();
  void onNudgeIslands(int dx, int dy, bool duplicate);
  void onSetSelectedKind(mdl::HotspotIslandKind kind);
};

} // namespace tb::ui
