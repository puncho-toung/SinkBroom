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

#include <QString>

#include "base/NotifierConnection.h"
#include "mdl/BrushFaceHandle.h"
#include "ui/SidebarPanel.h"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

class QCheckBox;
class QEvent;
class QHideEvent;
class QLabel;
class QPushButton;
class QShowEvent;
class QSplitter;
class QWidget;

namespace tb::mdl
{
class PatchNode;
}

namespace tb::ui
{
class AppController;
class HotspotBrowser;
class HotspotRegionPreviewWidget;
class MapDocument;
class SignalDelayer;
struct SidebarContext;

/**
 * Dedicated dockable/floatable sidebar panel for hotspot sheet texturing.
 * Decoupled from FaceInspector and regular texturing workflows: selecting a sheet
 * previews its UV regions with green/red session-only ON/OFF center toggles, and
 * clicking "Apply Hotspot" is the sole explicit trigger that applies hotspot fitting
 * to selected brush faces.
 */
class HotspotInspector : public SidebarPanel
{
  Q_OBJECT
public:
  static constexpr auto PanelId = "HotspotInspector";

private:
  MapDocument& m_document;
  QSplitter* m_splitter = nullptr;

  QLabel* m_statusLabel = nullptr;
  HotspotRegionPreviewWidget* m_previewWidget = nullptr;
  QLabel* m_selectedRegionLabel = nullptr;
  QCheckBox* m_regionRandomRotationCheck = nullptr;
  QPushButton* m_applyButton = nullptr;
  QPushButton* m_nextIslandButton = nullptr;
  QPushButton* m_rerollButton = nullptr;
  QPushButton* m_enableAllButton = nullptr;
  QPushButton* m_releaseButton = nullptr;
  QCheckBox* m_allowTurnsCheck = nullptr;
  QCheckBox* m_adjoiningCheck = nullptr;
  QCheckBox* m_keepFittedCheck = nullptr;

  QWidget* m_unmatchedRow = nullptr;
  QLabel* m_unmatchedLabel = nullptr;
  QPushButton* m_selectUnmatchedButton = nullptr;

  HotspotBrowser* m_hotspotBrowser = nullptr;

  uint32_t m_rerollSalt = 0u;
  std::vector<mdl::BrushFaceHandle> m_lastUnmatchedFaces;
  std::vector<mdl::PatchNode*> m_lastUnmatchedPatches;
  bool m_selectingUnmatchedFaces = false;
  bool m_fitControlsStale = false;
  size_t m_fitScanCount = 0u;
  SignalDelayer* m_fitUpdateDelayer = nullptr;

  NotifierConnection m_notifierConnection;

public:
  explicit HotspotInspector(const SidebarContext& context, QWidget* parent = nullptr);
  ~HotspotInspector() override;

  QString panelId() const override;
  QString title() const override;
  std::filesystem::path iconPath() const override;
  bool shownByDefault() const override;
  void panelShown() override;
  void panelHidden() override;

  std::string activeHotspotSheetKey() const;
  bool toggleRegionById(uint32_t islandId);
  std::optional<uint32_t> hoveredRegionId() const;
  std::optional<uint32_t> selectedRegionId() const;
  void selectRegionById(std::optional<uint32_t> islandId);
  size_t fitScanCountForTesting() const { return m_fitScanCount; }
  bool isBrowserDeferredForTesting() const;

signals:
  void createHotspotRequested();
  void editHotspotSheetRequested(const std::filesystem::path& absolutePath);

protected:
  void changeEvent(QEvent* event) override;
  void showEvent(QShowEvent* event) override;
  void hideEvent(QHideEvent* event) override;

private:
  bool isOutOfSight() const;
  void createGui(AppController& appController);
  void connectObservers();
  void scheduleControlsUpdate();
  void updateControls();
  void updateFastControls();
  void updateFitDependentControls();

  void applyHotspotClicked();
  void nextIslandClicked();
  void rerollClicked();
  void enableAllClicked();
  void releaseClicked();
  void selectUnmatchedClicked();
};

} // namespace tb::ui
