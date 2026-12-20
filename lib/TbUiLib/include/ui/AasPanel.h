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
#include "mdl/AasAreaEdit.h"
#include "mdl/AasExportNumbering.h"
#include "mdl/AasOverlay.h"
#include "ui/SidebarPanel.h"

#include "vm/vec.h"

#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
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

namespace tb::mdl
{
class Node;
}

namespace tb::render
{
struct AasGhost;
}

namespace tb::ui
{
struct AasPickedAreas;
class MapDocument;

/** Phase 2C H4: what the AAS panel writes over its selected areas. */
enum class AasAreaCommand
{
  DeleteThisType, // a func_aas_solid for the shown type: no navigation for it there
  DeleteAllTypes, // aassolid brushes: no navigation for any type there
  Merge,          // a monster-clip prism, "Ramp" in the UI (H4 fix 1)
};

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
 *
 * Phase 2C H4: "Pick areas" turns on the area pick mode (H3's edge pick mode goes off); a
 * click in a map view selects the AAS area under the mouse, Ctrl + click adds or removes
 * one, a drag selects the areas in a rectangle (Ctrl adds them, Ctrl + Shift removes
 * them). The selection is held as geometry and found again in every overlay the panel
 * loads (an area number is new every compile); the panel says what it found and lost.
 * Delete (for the shown type or for all types) and Ramp (H4 fix 1: Merge's name in the
 * UI, a monster clip ramp over the selected floors) show the brushes they would write
 * (the ghost) and the numbers (the floor removed and left, the largest lift, what the
 * other types get), and write them on Write, in one undo step, selected; a compile shows
 * the result.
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

  // Phase 2C H4: the area selection and its commands
  QPushButton* m_pickAreasButton = nullptr;
  QPushButton* m_clearAreasButton = nullptr;
  QPushButton* m_showAreasButton = nullptr;
  QCheckBox* m_previewCheck = nullptr;
  QLabel* m_areaLabel = nullptr;
  QPushButton* m_deleteTypeButton = nullptr;
  QPushButton* m_deleteAllButton = nullptr;
  QPushButton* m_mergeButton = nullptr;
  QWidget* m_confirmBox = nullptr;
  QLabel* m_confirmLabel = nullptr;
  QPushButton* m_writeButton = nullptr;
  QPushButton* m_cancelButton = nullptr;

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
  // H4 review (Opus C): the time of the map the overlay was compiled from: the earlier of
  // the overlay file's time and the time of the .map beside it (the profile exports the map
  // there before rbdmap runs, so an edit made while it runs is newer than this)
  std::optional<QDateTime> m_overlaySourceTime;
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
  bool m_edgeMapDirty = false;
  std::string m_selectNote; // why the last Select did not select (hidden, locked)
  std::optional<mdl::AasExportNumbering> m_numbering;
  // the map's brushes and patches by shape, built when a record's number does not hold;
  // dropped with the numbering (it holds node pointers too)
  mdl::AasShapeIndex m_shapes;
  double m_numberingMilliseconds = 0.0;

  // Phase 2C H4: one area selection a type, held as geometry (the shown one is the loaded
  // overlay's type; each is found again in the next overlay of its type); the command
  // waiting for Write, its plan and the ghost drawn of it; what the panel says about the
  // last pick, write and overlay load
  std::map<std::string, mdl::AasAreaSelection> m_areaSelections;
  std::optional<AasAreaCommand> m_command;
  std::optional<mdl::AasEditPlan> m_plan;
  std::shared_ptr<const render::AasGhost> m_planGhost;
  bool m_planQueued = false;
  bool m_planAfterTransaction = false; // a map change inside a transaction (a drag)
  QString m_areaNote;
  QString m_resolveNote;
  std::optional<QDateTime> m_resolveNoteTime; // the overlay file time the note is about
  double m_planMilliseconds = 0.0;
  double m_resolveMilliseconds = 0.0;
  // the last change of the map that was not an H4 write, nor an undo or redo of one: a
  // write is refused when it comes after the compile of the loaded overlay
  QDateTime m_lastMapEdit;
  // Phase 2C H4 fix 1: only a change of the AAS's geometry counts (brushes,
  // brush entities, the layers and groups holding them; never a point entity or
  // worldspawn's keys): the nodes the running transaction touched, told when it ends; why
  // the map is newer than an older overlay; whether the geometry changed since the last
  // load or save (recorded for the next session once)
  bool m_aasGeometryChanged = false;
  // Phase 2C H4 fix 2: the running transaction touched a point entity (or what holds one): a
  // waiting Delete is planned again when its flood seeds moved (Opus C)
  bool m_pointEntitiesChanged = false;
  QString m_lastMapEditReason;
  bool m_unsavedGeometry = false;
  bool m_writingAreas = false;
  // the last write: the next overlay of its type says what became of its areas
  struct AreaWrite
  {
    AasAreaCommand command = AasAreaCommand::Merge;
    size_t areas = 0;   // the selected areas it covered
    size_t staying = 0; // Delete: those its plan said keep a floor
    std::string type;   // the overlay type it was planned in
    std::optional<QDateTime>
      overlayTime;             // that overlay's file time: a newer one shows it
    double removedFloor = 0.0; // Delete: the floor its plan removes and leaves, u^2
    double leftFloor = 0.0;
  };
  std::optional<AreaWrite> m_lastWrite;
  // H4 writes undone since the last write (a redo counts one back): its line shows at 0
  size_t m_writesUndone = 0;
  // H4 review (Opus C): when each H4 write in the undo history was made, oldest first, and
  // those undone, the next redo last: an undo of a write that an overlay's compile saw
  // changes the map that overlay was compiled from; H4 fix 2: a redo enters its time again
  // (when the write last went into the map)
  std::vector<QDateTime> m_writeTimes;
  std::vector<QDateTime> m_undoneWriteTimes;

  NotifierConnection m_notifierConnection;

public:
  explicit AasPanel(const SidebarContext& context, QWidget* parent = nullptr);
  ~AasPanel() override;

  QString panelId() const override;
  QString title() const override;
  std::filesystem::path iconPath() const override;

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

  /** Phase 2C H4: the area pick mode, and a map view's pick (MapDocument's notifier). */
  void setAreaPickMode(bool on);
  void pickAreas(const AasPickedAreas& pick);
  /** Phase 2C H4: the selected areas as the loaded overlay numbers them (ascending). */
  std::vector<uint32_t> selectedAreas() const;
  bool hasAreaSelection() const;
  /** Phase 2C H4: the loaded overlay type's selection (null: no overlay loaded). */
  const mdl::AasAreaSelection* areaSelection() const;
  /** Phase 2C H4: the waiting command's plan, or null. */
  const mdl::AasEditPlan* areaPlan() const;
  /**
   * Phase 2C H4: why a write is refused now because the map changed since the compile of
   * the loaded overlay (H4's own writes, their undo and redo aside); empty: it is not.
   */
  QString areaStaleReason() const;
  void clearAreas();
  /** Phase 2C H4: moves the 3D camera to look at the selected areas. */
  void showAreas();
  /** Phase 2C H4: whether the views draw the waiting command's brushes (the ghost). */
  void setAreaPreview(bool on);
  /**
   * Phase 2C H4: plans the command over the selection and asks for Write (the ghost, the
   * numbers, any refusal); a later selection change plans it again.
   */
  void startAreaCommand(AasAreaCommand command);
  void cancelAreaCommand();
  std::optional<AasAreaCommand> waitingAreaCommand() const;
  /** Phase 2C H4: writes the waiting command's brushes; the nodes written (or none). */
  std::vector<mdl::Node*> writeAreaCommand();
  /** Phase 2C H4: the Areas section's texts (the selection, the waiting command). */
  QString areaText() const;
  QString confirmText() const;
  double areaPlanMilliseconds() const;
  double areaResolveMilliseconds() const;

private:
  void createGui();
  QWidget* createTopBar();
  QWidget* createDisplayControls();
  QWidget* createEdgeControls();
  QWidget* createAreaControls(); // Phase 2C H4
  void connectObservers();

  void documentWasLoaded();
  void documentWasSaved();
  void documentDidChange();
  void cameraDidChange(const gl::Camera& camera);
  void folderDidChange();
  void watchTimerDidRunOut();
  void pickTimerDidRunOut();
  void edgePickModeDidChange(bool on);
  void areaPickModeDidChange(bool on); // Phase 2C H4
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
  void updateEdge(bool allowRematch = true);
  /** The picked edge's recorded source checked against the map now, or nullopt. */
  std::optional<mdl::AasSourceMatch> edgeMatch();
  /** Whether the picked edge is the BSP's own cut (midsplit, grid): nothing to select. */
  bool pickedBspCut() const;
  void showEdge();
  // Phase 2C H4: the section's text and buttons and the renderer's selection; the waiting
  // command's plan (now, or once the event loop runs); the selection found again in a new
  // overlay; the selection dropped (a new or reloaded document)
  void updateAreas();
  void updateAreaPlan();
  void queueAreaPlan();
  void resolveAreaSelection();
  void dropAreaSelection(const QString& note);
  mdl::AasAreaSelection* currentAreaSelection();
  // a transaction done, undone or redone
  void mapTransactionDone(
    const std::string& name, bool observable, bool isModification, bool undone);
  // Phase 2C H4 fix 1: nodes added, removed or changed (the geometry rule above); the map
  // edit time a loaded map starts with; the record a save (or a first unsaved change of
  // the geometry) leaves for the next session
  void mapNodesTouched(const std::vector<mdl::Node*>& nodes);
  void loadMapEditTime();
  void writeMapEditRecord(bool unsaved);
  void notifyViews();

  void selectProblemRow(int row, bool showPlace);
};

} // namespace tb::ui
