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

#include <QDateTime>

#include "base/NotifierConnection.h"
#include "mdl/AasExportNumbering.h"
#include "mdl/AasOverlay.h"
#include "ui/SidebarPanel.h"

#include "vm/vec.h"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <vector>

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QFileSystemWatcher;
class QLabel;
class QListWidget;
class QPushButton;
class QSpinBox;
class QSplitter;
class QTableWidget;
class QTimer;

namespace tb::gl
{
class Camera;
}

namespace tb::ui
{
class MapDocument;

/**
 * The "AAS" sidebar panel (Phase 2C K5): shows the AAS overlay rbdmap writes beside a
 * compiled map (<map>.<type>.aasvis, one a type) in the map views, coloured by component,
 * out-degree, area, layer, flags, size or cluster; names the area under the 3D crosshair;
 * lists the overlay's problems (a double-click shows the place); counts every type's
 * areas and their estimated RAM after a bake (the post-bake counter); lists K1's
 * visportal point files. It reloads the overlay after a recompile once the file is whole,
 * and says when the map was edited after it. Nothing is read or drawn until the panel is
 * shown; closing it unloads the overlay.
 *
 * Phase 2C H3: "Pick edge" turns on the edge pick mode; a click in a map view picks the
 * drawn floor edge nearest the mouse, and the panel says what made it (the overlay's cut
 * source) and selects the brush or the face that caused it, once it has checked that the
 * map still holds that brush as the compiler read it.
 */
class AasPanel : public SidebarPanel
{
  Q_OBJECT
public:
  static constexpr auto PanelId = "AAS";

private:
  MapDocument& m_document;

  QComboBox* m_typeChoice = nullptr;
  QPushButton* m_reloadButton = nullptr;
  QPushButton* m_browseButton = nullptr;
  QPushButton* m_unloadButton = nullptr;
  QLabel* m_statusLabel = nullptr;
  QLabel* m_summaryLabel = nullptr;
  QLabel* m_counterLabel = nullptr;

  QComboBox* m_modeChoice = nullptr;
  QCheckBox* m_everyReachCheck = nullptr;
  QCheckBox* m_reachesCheck = nullptr;
  QCheckBox* m_edgesCheck = nullptr;
  QCheckBox* m_problemsCheck = nullptr;
  QDoubleSpinBox* m_radiusSpin = nullptr;
  QCheckBox* m_bandCheck = nullptr;
  QDoubleSpinBox* m_bandMinSpin = nullptr;
  QDoubleSpinBox* m_bandMaxSpin = nullptr;
  QSpinBox* m_clusterSpin = nullptr;
  QSpinBox* m_areaSpin = nullptr;

  QLabel* m_crosshairLabel = nullptr;

  // Phase 2C H3: the edge pick
  QPushButton* m_pickEdgeButton = nullptr;
  QLabel* m_edgeLabel = nullptr;
  QPushButton* m_selectBrushButton = nullptr;
  QPushButton* m_selectFaceButton = nullptr;
  QPushButton* m_showEdgeButton = nullptr;

  QCheckBox* m_infoCheck = nullptr;
  QComboBox* m_kindChoice = nullptr; // K5 fix2: every kind, or one kind at every level
  QTableWidget* m_problemTable = nullptr;
  QLabel* m_fixLabel = nullptr;

  QLabel* m_pointFileHeader = nullptr;
  QListWidget* m_pointFileList = nullptr;

  QSplitter* m_splitter = nullptr;
  bool m_splitterSized = false;

  QFileSystemWatcher* m_watcher = nullptr;
  QTimer* m_watchTimer = nullptr;
  QTimer* m_pickTimer = nullptr;

  std::vector<mdl::AasOverlayHeader> m_headers;
  // a header each: why its overlay cannot belong to the .aas beside it (empty: nothing says
  // so, or the file is still being written); the counter leaves those types out of its total
  std::vector<std::string> m_headerMismatch;
  std::vector<std::filesystem::path> m_pointFiles;
  std::shared_ptr<const mdl::AasOverlay> m_overlay;
  std::optional<QDateTime> m_overlayTime;
  // why the loaded overlay cannot belong to the .aas beside it (empty: nothing says so)
  std::string m_overlayMismatch;
  bool m_overlayGone = false; // the shown file was deleted (a recompile)
  QDateTime m_lastEdit;
  std::filesystem::path m_mapPath;
  bool m_scanned = false;
  bool m_autoLoaded = false;
  int m_incompleteRetries = 0;

  std::vector<size_t> m_visibleProblems; // the listed problems (a row's index: problemIndex)
  int m_currentRow = -1;

  std::optional<vm::vec3f> m_cameraPosition;
  std::optional<vm::vec3f> m_cameraDirection;
  uint32_t m_crosshairArea = 0;

  // Phase 2C H3: the picked edge, and the export's numbering of the map's nodes, built
  // when a pick needs it and dropped at every change of the map (it holds node pointers)
  std::optional<mdl::AasEdgePick> m_pickedEdge;
  bool m_pickMissed = false;
  bool m_edgeUpdateQueued = false;
  std::string m_selectNote; // why the last Select did not select (hidden, locked)
  std::optional<mdl::AasExportNumbering> m_numbering;
  // the map's brushes and patches by shape, built when a record's number does not hold;
  // dropped with the numbering (it holds node pointers too)
  mdl::AasShapeIndex m_shapes;
  double m_numberingMilliseconds = 0.0;

  NotifierConnection m_notifierConnection;

public:
  explicit AasPanel(const SidebarContext& context, QWidget* parent = nullptr);
  ~AasPanel() override;

  QString panelId() const override;
  QString title() const override;

  void panelShown() override;
  void panelHidden() override;

  /** Shows the next (step 1) or previous (step -1) problem of the table. */
  void showNextProblem(int step);
  bool hasProblems() const;

  /** The loaded overlay, or null. */
  const mdl::AasOverlay* overlay() const;
  /** Loads the given overlay file; false and a status line if it could not be read. */
  bool loadOverlay(const std::filesystem::path& path);
  void unloadOverlay();
  /** Looks for the map's overlays and point files again. */
  void rescan();

  /** Phase 2C H3: the edge pick mode, the picked edge and what the panel says about it. */
  void setEdgePickMode(bool on);
  void pickEdge(const mdl::AasEdgePick* pick);
  const std::optional<mdl::AasEdgePick>& pickedEdge() const;
  QString edgeText();
  /** Selects the picked edge's brush (or its face); false when it cannot. */
  bool selectEdgeSource(bool face);
  /** The numbering of the map's nodes as the export numbers them (built if needed). */
  const mdl::AasExportNumbering& exportNumbering();
  double exportNumberingMilliseconds() const;
  /** The shape index as the last match left it (for the cost gate). */
  const mdl::AasShapeIndex& shapeIndex() const;

private:
  void createGui();
  QWidget* createTopBar();
  QWidget* createDisplayControls();
  QWidget* createEdgeControls();
  void connectObservers();

  void documentWasLoaded();
  void documentWasSaved();
  void documentDidChange();
  void cameraDidChange(const gl::Camera& camera);
  void folderDidChange();
  void watchTimerDidRunOut();
  void pickTimerDidRunOut();
  void edgePickModeDidChange(bool on);
  void mapNodesDidChange();

  std::vector<std::filesystem::path> searchDirectories() const;
  void watchSearchDirectories();
  void loadSelectedType();
  void browseForOverlay();

  void updateStatus();
  void updateOverlayMismatch();
  void updateSummary();
  void updateCounter();
  void updateKindChoice();
  void updateProblemTable();
  /** The problem a table row shows (rows sort by column, K5 fix2), or nullopt. */
  std::optional<size_t> problemIndex(int row) const;
  void updatePointFiles();
  void updateCrosshair();
  void updateRenderer();
  void updateFixLabel();
  void updateEdge();
  /** The picked edge's recorded source checked against the map now, or nullopt. */
  std::optional<mdl::AasSourceMatch> edgeMatch();
  /** Whether the picked edge is the BSP's own cut (midsplit, grid): nothing to select. */
  bool pickedBspCut() const;
  void showEdge();
  void notifyViews();

  void selectProblemRow(int row, bool showPlace);
};

} // namespace tb::ui
