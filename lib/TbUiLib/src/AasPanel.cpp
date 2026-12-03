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

#include "ui/AasPanel.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QListWidget>
#include <QPushButton>
#include <QScrollArea>
#include <QSpinBox>
#include <QSplitter>
#include <QTableWidget>
#include <QTimer>
#include <QVBoxLayout>

#include "base/PreferenceManager.h"
#include "gl/Camera.h"
#include "mdl/GameInfo.h"
#include "mdl/Map.h"
#include "mdl/Map_World.h"
#include "prefs/Preferences.h"
#include "render/AasOverlayRenderer.h"
#include "ui/MapDocument.h"
#include "ui/QPathUtils.h"
#include "ui/QStyleUtils.h"
#include "ui/ViewConstants.h"

#include <fmt/format.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <map>
#include <string>

namespace tb::ui
{
namespace
{

// rbdmap writes the overlay straight to its name: wait for quiet, then for the end line
constexpr auto WatchDebounce = std::chrono::milliseconds{500};
constexpr auto PickDelay = std::chrono::milliseconds{100};
constexpr int MaxIncompleteRetries = 40;
constexpr float CrosshairDistance = 32768.0f;

QString levelName(const int32_t level)
{
  return level >= 2   ? QObject::tr("error")
         : level == 1 ? QObject::tr("warning")
                      : QObject::tr("info");
}

QString className(const mdl::AasComponentClass cls)
{
  switch (cls)
  {
  case mdl::AasComponentClass::Main:
    return QObject::tr("main");
  case mdl::AasComponentClass::Trap:
    return QObject::tr("trap");
  case mdl::AasComponentClass::EntryOnly:
    return QObject::tr("entry only");
  case mdl::AasComponentClass::Island:
    return QObject::tr("island");
  case mdl::AasComponentClass::None:
    break;
  }
  return QObject::tr("none");
}

QString flagNames(const mdl::AasOverlayArea& area)
{
  using namespace mdl::AasBits;
  auto names = QStringList{};
  if (area.flags & AreaFloor)
  {
    names << "floor";
  }
  if (area.flags & AreaLadder)
  {
    names << "ladder";
  }
  if (area.flags & AreaLedge)
  {
    names << "ledge";
  }
  if (area.flags & AreaGap)
  {
    names << "gap";
  }
  if (area.flags & AreaCrouch)
  {
    names << "crouch";
  }
  if (area.flags & AreaLiquid || area.contents & ContentsWater)
  {
    names << "liquid";
  }
  if (area.contents & ContentsClusterPortal)
  {
    names << "portal";
  }
  return names.join(" ");
}

QString formatPlace(const vm::vec3f& p)
{
  return QString::fromStdString(fmt::format("{:.0f} {:.0f} {:.0f}", p.x(), p.y(), p.z()));
}

/** count, floor, other and value as the kind uses them (the core's table). */
QString problemDetail(const mdl::AasOverlayProblem& problem)
{
  const auto& kind = problem.kind;
  if (kind == "overCap" || kind == "nearCap" || kind == "airLeaf")
  {
    return QObject::tr("out %1").arg(problem.value, 0, 'f', 0);
  }
  if (kind == "travelTimes")
  {
    return QObject::tr("total %1").arg(problem.value, 0, 'f', 0);
  }
  if (kind == "monsterIsland")
  {
    // core issue 7: one row a component, its monsters counted
    return QObject::tr("%1 monsters, %2 u2").arg(problem.count).arg(problem.floor, 0, 'f', 0);
  }
  if (kind == "startOff")
  {
    return QObject::tr("%1 player starts, main = the largest part").arg(problem.count);
  }
  if (kind == "startsApart")
  {
    return QObject::tr("%1 parts, a start in area %2").arg(problem.count).arg(problem.other);
  }
  if (
    kind == "island" || kind == "trap" || kind == "entryOnly" || kind == "sealedIsland")
  {
    auto detail =
      QObject::tr("%1 areas, %2 u2").arg(problem.count).arg(problem.floor, 0, 'f', 0);
    if (kind == "trap" && problem.other > 0)
    {
      detail += QObject::tr(", entry %1").arg(problem.other);
    }
    if (kind == "entryOnly" && problem.other > 0)
    {
      detail += QObject::tr(", exit %1").arg(problem.other);
    }
    // K5 fix2: the class under every reach (the core's value): a drop or a jump reaches
    // it, or it is cut off under every move too
    if (problem.value >= -1.0 && problem.value <= 3.0)
    {
      detail += QObject::tr(", every reach: %1")
                  .arg(className(mdl::AasComponentClass(int8_t(std::lround(problem.value)))));
    }
    return detail;
  }
  if (
    kind == "seamGap" || kind == "highStep" || kind == "portalOneSided"
    || kind == "oneWayWalk")
  {
    return QObject::tr("area %1, dz %2").arg(problem.other).arg(problem.value, 0, 'f', 1);
  }
  if (kind == "treeDepth")
  {
    return QObject::tr("depth %1, the game allows %2")
      .arg(problem.value, 0, 'f', 0)
      .arg(problem.other);
  }
  if (kind == "clusterCache")
  {
    return QObject::tr("cluster %1, %2 KB")
      .arg(problem.other)
      .arg(problem.value, 0, 'f', 0);
  }
  return {};
}

/** A summary value of the overlay as a number, 0 when it has none (K5 fix2). */
int64_t summaryNumber(const mdl::AasOverlay& overlay, const std::string_view key)
{
  auto value = int64_t(0);
  if (const auto text = overlay.summaryValue(key))
  {
    if (std::from_chars(text->data(), text->data() + text->size(), value).ec != std::errc{})
    {
      value = 0;
    }
  }
  return value;
}

// the problem table (K5 fix2): column 0 holds the problem's index; a cell with a number
// sorts by it, the others by their text
constexpr int ProblemIndexRole = Qt::UserRole;
constexpr int SortKeyRole = Qt::UserRole + 1;

class SortItem : public QTableWidgetItem
{
public:
  explicit SortItem(const QString& text, const std::optional<double> key = std::nullopt)
    : QTableWidgetItem{text}
  {
    if (key)
    {
      setData(SortKeyRole, *key);
    }
  }

  bool operator<(const QTableWidgetItem& other) const override
  {
    const auto mine = data(SortKeyRole);
    const auto theirs = other.data(SortKeyRole);
    return mine.isValid() && theirs.isValid() ? mine.toDouble() < theirs.toDouble()
                                              : QTableWidgetItem::operator<(other);
  }
};

QString formatBytes(const uint64_t bytes)
{
  return QString::fromStdString(fmt::format("{:.1f} MB", double(bytes) / 1.0e6));
}

QString formatCount(const uint64_t count)
{
  return QLocale::c().toString(qulonglong(count));
}

std::string mapBaseName(const std::filesystem::path& mapPath)
{
  return mapPath.stem().string();
}

QDateTime fileTime(const std::filesystem::path& path)
{
  return QFileInfo{pathAsQString(path)}.lastModified();
}

} // namespace

AasPanel::AasPanel(const SidebarContext& context, QWidget* parent)
  : SidebarPanel{parent}
  , m_document{context.document}
  , m_watcher{new QFileSystemWatcher{this}}
  , m_watchTimer{new QTimer{this}}
  , m_pickTimer{new QTimer{this}}
{
  createGui();

  m_watcher->setObjectName("AasPanel_watcher");
  m_watchTimer->setSingleShot(true);
  m_watchTimer->setInterval(WatchDebounce);
  connect(m_watchTimer, &QTimer::timeout, this, &AasPanel::watchTimerDidRunOut);
  connect(
    m_watcher, &QFileSystemWatcher::directoryChanged, this, &AasPanel::folderDidChange);
  connect(m_watcher, &QFileSystemWatcher::fileChanged, this, &AasPanel::folderDidChange);

  m_pickTimer->setSingleShot(true);
  m_pickTimer->setInterval(PickDelay);
  connect(m_pickTimer, &QTimer::timeout, this, &AasPanel::pickTimerDidRunOut);

  connectObservers();
  m_notifierConnection +=
    context.cameraDidChangeNotifier.connect(this, &AasPanel::cameraDidChange);
}

AasPanel::~AasPanel()
{
  // the document outlives the panel's window only briefly; never leave it drawing an
  // overlay nobody can unload
  if (m_overlay)
  {
    m_document.setAasOverlayRenderer(nullptr);
  }
}

QString AasPanel::panelId() const
{
  return QString::fromLatin1(PanelId);
}

QString AasPanel::title() const
{
  return tr("AAS");
}

void AasPanel::panelShown()
{
  if (!m_splitterSized && height() > 0)
  {
    // the controls whole, the problems below them
    m_splitterSized = true;
    const auto top = m_splitter->widget(0)->sizeHint().height() + 2;
    m_splitter->setSizes({top, std::max(height() - top, 1)});
  }
  if (!m_scanned)
  {
    rescan();
  }
  if (!m_overlay && !m_autoLoaded && !m_headers.empty())
  {
    m_autoLoaded = true;
    loadSelectedType();
  }
}

void AasPanel::panelHidden()
{
  // closed by the user: nothing is drawn and nothing is held or watched, and no pending
  // timer brings any of it back
  m_watchTimer->stop();
  m_pickTimer->stop();
  m_incompleteRetries = 0;
  unloadOverlay();
  m_autoLoaded = false;
  m_scanned = false;
  if (const auto watched = m_watcher->directories() + m_watcher->files();
      !watched.isEmpty())
  {
    m_watcher->removePaths(watched);
  }
}

void AasPanel::createGui()
{
  const auto margins = [](QLayout* layout) {
    layout->setContentsMargins(
      LayoutConstants::MediumHMargin,
      LayoutConstants::MediumVMargin,
      LayoutConstants::MediumHMargin,
      LayoutConstants::MediumVMargin);
    layout->setSpacing(LayoutConstants::MediumVMargin);
  };

  // above: the file, its summary, the counter, the display controls and the crosshair, in
  // a scroll area; below: the problem table, which takes the height the splitter gives it
  auto* top = new QWidget{};
  auto* topLayout = new QVBoxLayout{};
  margins(topLayout);
  topLayout->addWidget(createTopBar());

  m_statusLabel = new QLabel{};
  m_statusLabel->setObjectName("AasPanel_status");
  m_statusLabel->setWordWrap(true);
  topLayout->addWidget(m_statusLabel);

  m_summaryLabel = new QLabel{};
  m_summaryLabel->setWordWrap(true);
  m_summaryLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
  setSmallStyle(m_summaryLabel);
  topLayout->addWidget(m_summaryLabel);

  m_counterLabel = new QLabel{};
  m_counterLabel->setTextFormat(Qt::RichText);
  m_counterLabel->setWordWrap(true);
  m_counterLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
  topLayout->addWidget(m_counterLabel);

  topLayout->addWidget(createDisplayControls());

  m_crosshairLabel = new QLabel{};
  m_crosshairLabel->setWordWrap(true);
  m_crosshairLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
  topLayout->addWidget(m_crosshairLabel);
  topLayout->addStretch(1);
  top->setLayout(topLayout);

  auto* scrollArea = new QScrollArea{};
  scrollArea->setWidget(top);
  scrollArea->setWidgetResizable(true);
  scrollArea->setFrameShape(QFrame::NoFrame);
  scrollArea->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);

  auto* bottom = new QWidget{};
  auto* bottomLayout = new QVBoxLayout{};
  margins(bottomLayout);

  auto* problemBar = new QHBoxLayout{};
  auto* problemHeader = new QLabel{tr("Problems")};
  setEmphasizedStyle(problemHeader);
  problemBar->addWidget(problemHeader);
  problemBar->addStretch(1);
  m_infoCheck = new QCheckBox{tr("Info")};
  m_infoCheck->setObjectName("AasPanel_info");
  m_infoCheck->setToolTip(
    tr("Also list the INFO problems (small islands, cache, curtains)"));
  problemBar->addWidget(m_infoCheck);
  m_kindChoice = new QComboBox{};
  m_kindChoice->setObjectName("AasPanel_kind");
  m_kindChoice->setToolTip(
    tr("Every kind (INFO as the Info box says), or one kind at every level"));
  problemBar->addWidget(m_kindChoice);
  auto* previousButton = new QPushButton{tr("Previous")};
  auto* nextButton = new QPushButton{tr("Next")};
  problemBar->addWidget(previousButton);
  problemBar->addWidget(nextButton);
  bottomLayout->addLayout(problemBar);

  m_problemTable = new QTableWidget{};
  m_problemTable->setObjectName("AasPanel_problems");
  // K5 fix2: "#" is the core's order (level, kind, score); a header click sorts
  m_problemTable->setColumnCount(7);
  m_problemTable->setHorizontalHeaderLabels(
    {tr("#"), tr("Level"), tr("Kind"), tr("Score"), tr("Area"), tr("Place"), tr("Detail")});
  m_problemTable->horizontalHeader()->setSortIndicator(0, Qt::AscendingOrder);
  m_problemTable->setSortingEnabled(true);
  m_problemTable->setSelectionBehavior(QAbstractItemView::SelectRows);
  m_problemTable->setSelectionMode(QAbstractItemView::SingleSelection);
  m_problemTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
  m_problemTable->verticalHeader()->setVisible(false);
  m_problemTable->verticalHeader()->setDefaultSectionSize(
    m_problemTable->fontMetrics().height() + 4);
  m_problemTable->horizontalHeader()->setStretchLastSection(true);
  m_problemTable->setMinimumHeight(m_problemTable->fontMetrics().height() * 8);
  bottomLayout->addWidget(m_problemTable, 1);

  m_fixLabel = new QLabel{};
  m_fixLabel->setWordWrap(true);
  setInfoStyle(m_fixLabel);
  bottomLayout->addWidget(m_fixLabel);

  // K1's findings, shown only when the compile wrote some
  m_pointFileHeader = new QLabel{tr("Visportal point files")};
  setEmphasizedStyle(m_pointFileHeader);
  bottomLayout->addWidget(m_pointFileHeader);
  m_pointFileList = new QListWidget{};
  m_pointFileList->setToolTip(
    tr("dmap's visportal findings (K1); double-click to load one"));
  m_pointFileList->setMaximumHeight(m_pointFileList->fontMetrics().height() * 5);
  bottomLayout->addWidget(m_pointFileList);
  bottom->setLayout(bottomLayout);

  m_splitter = new QSplitter{Qt::Vertical};
  m_splitter->addWidget(scrollArea);
  m_splitter->addWidget(bottom);
  m_splitter->setStretchFactor(0, 0);
  m_splitter->setStretchFactor(1, 1);
  m_splitter->setChildrenCollapsible(false);

  auto* layout = new QVBoxLayout{};
  layout->setContentsMargins(0, 0, 0, 0);
  layout->addWidget(m_splitter);
  setLayout(layout);

  connect(m_infoCheck, &QCheckBox::toggled, this, [&]() { updateProblemTable(); });
  connect(
    m_kindChoice, QOverload<int>::of(&QComboBox::activated), this, [&](int) {
      updateProblemTable();
    });
  connect(previousButton, &QPushButton::clicked, this, [&]() { showNextProblem(-1); });
  connect(nextButton, &QPushButton::clicked, this, [&]() { showNextProblem(1); });
  connect(
    m_problemTable, &QTableWidget::cellDoubleClicked, this, [&](const int row, int) {
      selectProblemRow(row, true);
    });
  connect(
    m_problemTable,
    &QTableWidget::currentCellChanged,
    this,
    [&](const int row, int, int, int) { selectProblemRow(row, false); });
  connect(
    m_pointFileList, &QListWidget::itemDoubleClicked, this, [&](QListWidgetItem* item) {
      const auto row = m_pointFileList->row(item);
      if (row >= 0 && size_t(row) < m_pointFiles.size())
      {
        m_document.loadPointFile(m_pointFiles[size_t(row)]);
      }
    });

  updateStatus();
  updateSummary();
  updateCounter();
  updateCrosshair();
  updateFixLabel();
  updatePointFiles();
}

QWidget* AasPanel::createTopBar()
{
  auto* widget = new QWidget{};
  auto* layout = new QVBoxLayout{};
  layout->setContentsMargins(0, 0, 0, 0);
  layout->setSpacing(LayoutConstants::NarrowVMargin);
  auto* typeRow = new QHBoxLayout{};
  auto* buttonRow = new QHBoxLayout{};

  m_typeChoice = new QComboBox{};
  m_typeChoice->setToolTip(tr("The AAS type whose overlay is shown"));
  m_reloadButton = new QPushButton{tr("Reload")};
  m_reloadButton->setToolTip(
    tr("Look for the map's overlays again and reload the shown one"));
  m_browseButton = new QPushButton{tr("Browse...")};
  m_unloadButton = new QPushButton{tr("Unload")};

  typeRow->addWidget(new QLabel{tr("Type")});
  typeRow->addWidget(m_typeChoice, 1);
  buttonRow->addWidget(m_reloadButton);
  buttonRow->addWidget(m_browseButton);
  buttonRow->addWidget(m_unloadButton);
  buttonRow->addStretch(1);
  layout->addLayout(typeRow);
  layout->addLayout(buttonRow);
  widget->setLayout(layout);

  connect(m_typeChoice, QOverload<int>::of(&QComboBox::activated), this, [&](int) {
    loadSelectedType();
  });
  connect(m_reloadButton, &QPushButton::clicked, this, [&]() {
    rescan();
    loadSelectedType();
  });
  connect(m_browseButton, &QPushButton::clicked, this, &AasPanel::browseForOverlay);
  connect(m_unloadButton, &QPushButton::clicked, this, &AasPanel::unloadOverlay);
  return widget;
}

QWidget* AasPanel::createDisplayControls()
{
  auto* widget = new QWidget{};
  auto* layout = new QVBoxLayout{};
  layout->setContentsMargins(0, 0, 0, 0);
  layout->setSpacing(LayoutConstants::NarrowVMargin);

  auto* modeRow = new QHBoxLayout{};
  m_modeChoice = new QComboBox{};
  m_modeChoice->setObjectName("AasPanel_mode");
  for (const auto& [mode, name] : render::aasColorModes())
  {
    m_modeChoice->addItem(QString::fromStdString(name), int(mode));
  }
  m_everyReachCheck = new QCheckBox{tr("Every reach")};
  m_everyReachCheck->setObjectName("AasPanel_everyReach");
  m_everyReachCheck->setToolTip(tr(
    "Components under every reach but flying (ledge drops, jumps, ladders ...) instead "
    "of the walking monsters' walk and air moves"));
  modeRow->addWidget(new QLabel{tr("Colour")});
  modeRow->addWidget(m_modeChoice, 1);
  modeRow->addWidget(m_everyReachCheck);
  layout->addLayout(modeRow);

  auto* showRow = new QHBoxLayout{};
  m_reachesCheck = new QCheckBox{tr("Reaches")};
  m_reachesCheck->setChecked(true);
  m_reachesCheck->setToolTip(
    tr("Ledge drops, jumps, ladders and the walk moves into traps, as arrows near the 3D "
       "camera"));
  m_edgesCheck = new QCheckBox{tr("Edges")};
  m_edgesCheck->setChecked(true);
  m_problemsCheck = new QCheckBox{tr("Markers")};
  m_problemsCheck->setChecked(true);
  m_problemsCheck->setToolTip(tr("Mark every problem's place"));
  showRow->addWidget(m_reachesCheck);
  showRow->addWidget(m_edgesCheck);
  showRow->addWidget(m_problemsCheck);
  showRow->addStretch(1);
  layout->addLayout(showRow);

  auto* filterRow = new QHBoxLayout{};
  m_radiusSpin = new QDoubleSpinBox{};
  m_radiusSpin->setRange(0.0, 65536.0);
  m_radiusSpin->setDecimals(0);
  m_radiusSpin->setSingleStep(512.0);
  m_radiusSpin->setSpecialValueText(tr("all"));
  m_radiusSpin->setToolTip(
    tr("Only the floors this near the 3D camera (all: every floor)"));
  m_clusterSpin = new QSpinBox{};
  m_clusterSpin->setRange(-1, 1 << 20);
  m_clusterSpin->setValue(-1);
  m_clusterSpin->setSpecialValueText(tr("all"));
  m_clusterSpin->setToolTip(tr("Only this cluster's areas"));
  m_areaSpin = new QSpinBox{};
  m_areaSpin->setRange(0, 1 << 24);
  m_areaSpin->setSpecialValueText(tr("all"));
  m_areaSpin->setToolTip(tr("Only this area, with its walk reaches"));
  filterRow->addWidget(new QLabel{tr("Radius")});
  filterRow->addWidget(m_radiusSpin, 1);
  filterRow->addWidget(new QLabel{tr("Cluster")});
  filterRow->addWidget(m_clusterSpin, 1);
  filterRow->addWidget(new QLabel{tr("Area")});
  filterRow->addWidget(m_areaSpin, 1);
  layout->addLayout(filterRow);

  auto* bandRow = new QHBoxLayout{};
  m_bandCheck = new QCheckBox{tr("Height")};
  m_bandCheck->setToolTip(tr("Only the floors between these heights"));
  m_bandMinSpin = new QDoubleSpinBox{};
  m_bandMaxSpin = new QDoubleSpinBox{};
  for (auto* spin : {m_bandMinSpin, m_bandMaxSpin})
  {
    spin->setRange(-131072.0, 131072.0);
    spin->setDecimals(0);
    spin->setSingleStep(64.0);
    spin->setEnabled(false);
  }
  m_bandMinSpin->setValue(-512.0);
  m_bandMaxSpin->setValue(512.0);
  bandRow->addWidget(m_bandCheck);
  bandRow->addWidget(m_bandMinSpin, 1);
  bandRow->addWidget(new QLabel{tr("to")});
  bandRow->addWidget(m_bandMaxSpin, 1);
  layout->addLayout(bandRow);

  widget->setLayout(layout);

  const auto changed = [&]() { updateRenderer(); };
  connect(
    m_modeChoice, QOverload<int>::of(&QComboBox::currentIndexChanged), this, changed);
  connect(m_everyReachCheck, &QCheckBox::toggled, this, changed);
  connect(m_reachesCheck, &QCheckBox::toggled, this, changed);
  connect(m_edgesCheck, &QCheckBox::toggled, this, changed);
  connect(m_problemsCheck, &QCheckBox::toggled, this, changed);
  connect(
    m_radiusSpin, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, changed);
  connect(m_clusterSpin, QOverload<int>::of(&QSpinBox::valueChanged), this, changed);
  connect(m_areaSpin, QOverload<int>::of(&QSpinBox::valueChanged), this, changed);
  connect(m_bandCheck, &QCheckBox::toggled, this, [&](const bool checked) {
    m_bandMinSpin->setEnabled(checked);
    m_bandMaxSpin->setEnabled(checked);
    updateRenderer();
  });
  connect(
    m_bandMinSpin, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, changed);
  connect(
    m_bandMaxSpin, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, changed);
  return widget;
}

void AasPanel::connectObservers()
{
  m_notifierConnection +=
    m_document.documentWasLoadedNotifier.connect(this, &AasPanel::documentWasLoaded);
  m_notifierConnection +=
    m_document.documentWasSavedNotifier.connect(this, &AasPanel::documentWasSaved);
  m_notifierConnection +=
    m_document.documentDidChangeNotifier.connect(this, &AasPanel::documentDidChange);
  auto& prefs = PreferenceManager::instance();
  m_notifierConnection +=
    prefs.preferenceDidChangeNotifier.connect([&](const std::filesystem::path& path) {
      if (
        path == Preferences::AasOverlayAlpha.path
        || path == Preferences::AasOverlayReachRadius.path
        || path == Preferences::AasOverlayEdgeColor.path)
      {
        updateRenderer();
      }
    });
}

void AasPanel::documentWasSaved()
{
  // saving is no edit: the edit time stays; a new name has other overlays
  const auto& map = m_document.map();
  const auto mapPath = map.persistent() ? map.path() : std::filesystem::path{};
  if (mapPath != m_mapPath)
  {
    unloadOverlay();
    m_autoLoaded = false;
    m_scanned = false;
    if (isVisible())
    {
      panelShown();
    }
    updateStatus();
  }
}

void AasPanel::documentWasLoaded()
{
  // a loaded map has other files; the overlay stays only while the map is the same file,
  // and the map was last edited when its file was written
  const auto& map = m_document.map();
  const auto mapPath = map.persistent() ? map.path() : std::filesystem::path{};
  if (mapPath != m_mapPath)
  {
    unloadOverlay();
    m_autoLoaded = false;
    m_scanned = false;
  }
  m_lastEdit = map.persistent() ? fileTime(mapPath) : QDateTime::currentDateTime();
  if (isVisible())
  {
    panelShown();
  }
  updateStatus();
}

void AasPanel::documentDidChange()
{
  const auto wasStale = m_overlayTime && *m_overlayTime < m_lastEdit;
  m_lastEdit = QDateTime::currentDateTime();
  if (!wasStale && m_overlay)
  {
    updateStatus();
  }
}

void AasPanel::cameraDidChange(const gl::Camera& camera)
{
  m_cameraPosition = camera.position();
  m_cameraDirection = camera.direction();
  if (m_overlay)
  {
    if (auto* renderer = m_document.aasOverlayRenderer())
    {
      renderer->setFocus(camera.position());
    }
    if (!m_pickTimer->isActive())
    {
      m_pickTimer->start();
    }
  }
}

void AasPanel::pickTimerDidRunOut()
{
  if (!m_overlay || !m_cameraPosition || !m_cameraDirection)
  {
    return;
  }
  const auto area =
    m_overlay->pickFloorArea(*m_cameraPosition, *m_cameraDirection, CrosshairDistance);
  if (area != m_crosshairArea)
  {
    m_crosshairArea = area;
    if (auto* renderer = m_document.aasOverlayRenderer())
    {
      renderer->setHighlightedArea(area);
      notifyViews();
    }
    updateCrosshair();
  }
}

std::vector<std::filesystem::path> AasPanel::searchDirectories() const
{
  // beside the map, then where the compilation profile exports and compiles it:
  // ${GAME_DIR_PATH}/${MODS[-1]}/maps
  auto directories = std::vector<std::filesystem::path>{};
  const auto& map = m_document.map();
  if (map.persistent())
  {
    directories.push_back(map.path().parent_path());
  }
  const auto gamePath = pref(map.gameInfo().gamePathPreference);
  if (!gamePath.empty())
  {
    auto mods = enabledMods(map);
    const auto mod = mods.empty() ? defaultMod(map) : mods.back();
    directories.push_back(gamePath / mod / "maps");
  }

  auto result = std::vector<std::filesystem::path>{};
  for (const auto& directory : directories)
  {
    auto error = std::error_code{};
    const auto canonical = std::filesystem::weakly_canonical(directory, error);
    const auto& path = error ? directory : canonical;
    if (
      std::filesystem::is_directory(path, error)
      && std::ranges::find(result, path) == result.end())
    {
      result.push_back(path);
    }
  }
  return result;
}

void AasPanel::watchSearchDirectories()
{
  if (const auto watched = m_watcher->directories(); !watched.isEmpty())
  {
    m_watcher->removePaths(watched);
  }
  for (const auto& directory : searchDirectories())
  {
    m_watcher->addPath(pathAsQString(directory));
  }
}

void AasPanel::rescan()
{
  m_scanned = true;
  const auto& map = m_document.map();
  m_mapPath = map.persistent() ? map.path() : std::filesystem::path{};
  if (map.persistent())
  {
    m_lastEdit = std::max(m_lastEdit, fileTime(m_mapPath));
  }

  m_headers.clear();
  m_pointFiles.clear();
  if (!m_mapPath.empty())
  {
    const auto baseName = mapBaseName(m_mapPath);
    auto seenTypes = std::vector<std::string>{};
    for (const auto& directory : searchDirectories())
    {
      for (const auto& path : mdl::findAasOverlays(directory, baseName))
      {
        // the first folder that has a type wins: beside the map before the game's
        const auto type = mdl::aasOverlayType(path);
        if (std::ranges::find(seenTypes, type) != seenTypes.end())
        {
          continue;
        }
        if (auto header = mdl::readAasOverlayHeader(path); header.is_success())
        {
          seenTypes.push_back(type);
          m_headers.push_back(std::move(header).value());
        }
      }

      // K1's findings: <map>_visportal<k>.pts beside the compiled map
      auto error = std::error_code{};
      for (const auto& entry : std::filesystem::directory_iterator{directory, error})
      {
        const auto name = entry.path().filename().string();
        if (
          name.starts_with(baseName + "_visportal") && entry.path().extension() == ".pts"
          && std::ranges::find(m_pointFiles, entry.path()) == m_pointFiles.end())
        {
          m_pointFiles.push_back(entry.path());
        }
      }
    }
    std::ranges::sort(m_pointFiles);
  }

  // the type choice: keep the shown type selected
  const auto current = m_overlay ? QString::fromStdString(m_overlay->type)
                                 : m_typeChoice->currentData().toString();
  m_typeChoice->clear();
  m_headerMismatch.clear();
  for (const auto& header : m_headers)
  {
    auto label = QString::fromStdString(header.type);
    if (header.refused)
    {
      label += header.refusal.empty()
                 ? tr(" (refused)")
                 : tr(" (refused: %1)").arg(QString::fromStdString(header.refusal));
    }
    m_headerMismatch.push_back(
      header.complete ? mdl::aasOverlayMismatch(header) : std::string{});
    if (!header.complete)
    {
      label += tr(" (being written)");
    }
    else if (!m_headerMismatch.back().empty())
    {
      label += tr(" (stale)");
    }
    m_typeChoice->addItem(label, QString::fromStdString(header.type));
  }
  if (const auto index = m_typeChoice->findData(current); index >= 0)
  {
    m_typeChoice->setCurrentIndex(index);
  }

  watchSearchDirectories();
  updateOverlayMismatch();
  updateCounter();
  updatePointFiles();
  updateStatus();
}

void AasPanel::loadSelectedType()
{
  const auto type = m_typeChoice->currentData().toString().toStdString();
  const auto it = std::ranges::find_if(
    m_headers, [&](const auto& header) { return header.type == type; });
  if (it != m_headers.end())
  {
    loadOverlay(it->path);
  }
}

void AasPanel::browseForOverlay()
{
  const auto directories = searchDirectories();
  const auto start = directories.empty() ? QString{} : pathAsQString(directories.back());
  const auto fileName = QFileDialog::getOpenFileName(
    this, tr("Load AAS Overlay"), start, tr("AAS overlays (*.aasvis)"));
  if (!fileName.isEmpty())
  {
    loadOverlay(pathFromQString(fileName));
  }
}

bool AasPanel::loadOverlay(const std::filesystem::path& path)
{
  auto result = mdl::loadAasOverlay(path);
  if (result.status == mdl::AasOverlayLoadStatus::Incomplete)
  {
    // rbdmap is still writing it: the watcher tries again
    m_statusLabel->setText(tr("%1 is being written").arg(pathAsQString(path.filename())));
    if (m_incompleteRetries++ < MaxIncompleteRetries)
    {
      m_watchTimer->start();
    }
    return false;
  }
  m_incompleteRetries = 0;
  if (result.status == mdl::AasOverlayLoadStatus::Failed || !result.overlay)
  {
    m_statusLabel->setText(tr("Could not load %1: %2")
                             .arg(pathAsQString(path.filename()))
                             .arg(QString::fromStdString(result.error)));
    setErrorStyle(m_statusLabel);
    return false;
  }

  m_overlay = std::make_shared<const mdl::AasOverlay>(std::move(*result.overlay));
  m_overlayTime = fileTime(path);
  m_overlayGone = false;
  updateOverlayMismatch();
  m_crosshairArea = 0;
  m_currentRow = -1;
  if (!m_watcher->files().contains(pathAsQString(path)))
  {
    m_watcher->addPath(pathAsQString(path));
  }

  auto renderer = std::make_unique<render::AasOverlayRenderer>(m_overlay);
  if (m_cameraPosition)
  {
    renderer->setFocus(*m_cameraPosition);
  }
  m_document.setAasOverlayRenderer(std::move(renderer));
  updateRenderer();

  if (const auto index = m_typeChoice->findData(QString::fromStdString(m_overlay->type));
      index >= 0)
  {
    m_typeChoice->setCurrentIndex(index);
  }
  updateStatus();
  updateSummary();
  updateKindChoice();
  updateProblemTable();
  updateCrosshair();
  if (!m_pickTimer->isActive())
  {
    m_pickTimer->start();
  }
  return true;
}

void AasPanel::unloadOverlay()
{
  if (m_overlay)
  {
    m_overlay = nullptr;
    m_overlayTime = std::nullopt;
    m_overlayMismatch.clear();
    m_crosshairArea = 0;
    m_currentRow = -1;
    m_document.setAasOverlayRenderer(nullptr);
    if (const auto files = m_watcher->files(); !files.isEmpty())
    {
      m_watcher->removePaths(files);
    }
  }
  updateStatus();
  updateSummary();
  updateKindChoice();
  updateProblemTable();
  updateCrosshair();
}

const mdl::AasOverlay* AasPanel::overlay() const
{
  return m_overlay.get();
}

void AasPanel::folderDidChange()
{
  m_watchTimer->start();
}

void AasPanel::watchTimerDidRunOut()
{
  // a watcher event queued before the panel was closed
  if (!m_scanned && !m_overlay)
  {
    return;
  }

  // after a recompile: the type list, the counter and the shown overlay, which keeps the
  // camera, the colour mode and the filters
  const auto shown = m_overlay ? std::optional{m_overlay->path} : std::nullopt;
  const auto shownTime = m_overlayTime;
  rescan();
  if (shown)
  {
    auto error = std::error_code{};
    if (!std::filesystem::exists(*shown, error))
    {
      // rbdmap deletes a type's overlay when it compiles the type again
      m_overlayGone = true;
      updateStatus();
    }
    else if (fileTime(*shown) != shownTime)
    {
      loadOverlay(*shown);
    }
  }
  else if (m_incompleteRetries > 0)
  {
    loadSelectedType();
  }
}

void AasPanel::updateStatus()
{
  setDefaultStyle(m_statusLabel);
  m_unloadButton->setEnabled(m_overlay != nullptr);
  m_reloadButton->setEnabled(!m_mapPath.empty() || m_overlay != nullptr);
  if (!m_overlay)
  {
    if (m_document.map().persistent() && m_scanned && m_headers.empty())
    {
      m_statusLabel->setText(
        tr("No AAS overlay for this map: compile it with rbdmap (aas_visFile 1)"));
    }
    else if (!m_document.map().persistent())
    {
      m_statusLabel->setText(tr("Save and compile the map to see its AAS"));
    }
    else
    {
      m_statusLabel->setText(tr("No overlay loaded"));
    }
    return;
  }

  auto text = QString::fromStdString(
    fmt::format("{} {}: {}", m_overlay->map, m_overlay->type, m_overlay->path.string()));
  if (m_overlay->refused)
  {
    text +=
      m_overlay->refusal.empty()
        ? tr("\nRefused by the compiler: the .aas was not written; the problems name why")
        : tr("\nRefused by the compiler (%1): the .aas was not written")
            .arg(QString::fromStdString(m_overlay->refusal));
  }
  // K5 fix2 (Fable finding 1): what the core's cap left out of the problem list, by level
  // (the summary counts the levels before the cut; an older overlay counted the rows)
  if (const auto dropped = summaryNumber(*m_overlay, "dropped"); dropped > 0)
  {
    auto listed = std::array<int64_t, 3>{};
    for (const auto& problem : m_overlay->problems)
    {
      ++listed[size_t(std::clamp(problem.level, 0, 2))];
    }
    const auto counts = std::array<int64_t, 3>{
      summaryNumber(*m_overlay, "infos"),
      summaryNumber(*m_overlay, "warnings"),
      summaryNumber(*m_overlay, "errors")};
    const auto names = std::array<QString, 3>{tr("infos"), tr("warnings"), tr("errors")};
    auto parts = QStringList{};
    for (size_t level = 3; level-- > 0;)
    {
      if (counts[level] > listed[level])
      {
        parts << QString{"%1 %2"}
                   .arg(formatCount(uint64_t(counts[level] - listed[level])))
                   .arg(names[level]);
      }
    }
    text += tr("\nThe list holds %1 of %2 problems: the cap dropped %3%4 (each level whole "
               "while it fits, then shared by kind)")
              .arg(formatCount(m_overlay->problems.size()))
              .arg(formatCount(uint64_t(int64_t(m_overlay->problems.size()) + dropped)))
              .arg(formatCount(uint64_t(dropped)))
              .arg(parts.isEmpty() ? QString{} : ", " + parts.join(", "));
  }
  if (m_overlayTime && *m_overlayTime < m_lastEdit)
  {
    text += tr("\nOlder than the last edit: compile again to see the edit");
    setErrorStyle(m_statusLabel);
  }
  if (m_overlayGone)
  {
    text += tr(
      "\nThe file is gone: a compile deleted it (with aas_visFile 1 it writes a new "
      "one)");
    setErrorStyle(m_statusLabel);
  }
  else if (!m_overlayMismatch.empty())
  {
    // the overlay's crc is the map's geometry crc: it proves nothing about the .aas
    text +=
      tr("\nStale: %1; compile again").arg(QString::fromStdString(m_overlayMismatch));
    setErrorStyle(m_statusLabel);
  }
  m_statusLabel->setText(text);
}

void AasPanel::updateOverlayMismatch()
{
  m_overlayMismatch.clear();
  if (m_overlay)
  {
    if (auto header = mdl::readAasOverlayHeader(m_overlay->path); header.is_success())
    {
      m_overlayMismatch = mdl::aasOverlayMismatch(header.value());
    }
  }
}

void AasPanel::updateSummary()
{
  if (!m_overlay)
  {
    m_summaryLabel->clear();
    return;
  }
  // K2's style: one line of key value pairs
  auto parts = QStringList{};
  for (const auto& [key, value] : m_overlay->summary)
  {
    parts << QString::fromStdString(key + " " + value);
  }
  m_summaryLabel->setText(parts.join("  "));
}

void AasPanel::updateCounter()
{
  if (m_headers.empty())
  {
    m_counterLabel->clear();
    m_counterLabel->setVisible(false);
    return;
  }

  // the post-bake counter: areas per type and the RAM estimate against R5's budget, the
  // core's rows (one a type, then the total of the types the game loads); a refused or
  // stale type is listed below the total, not in it
  const auto budget = mdl::aasRamBudgetBytes();
  const auto counted = mdl::aasPostBakeCounter(m_headers, m_headerMismatch);
  auto rows = QString{};
  auto apart = QString{};
  auto reasons = QStringList{};
  for (size_t i = 0; i + 1 < counted.size(); ++i)
  {
    const auto& row = counted[i];
    if (row.excluded.empty())
    {
      rows += QString{"<tr><td>%1</td><td align=right>%2</td><td align=right>%3</td></tr>"}
                .arg(QString::fromStdString(row.type))
                .arg(formatCount(row.areas))
                .arg(formatBytes(row.bytes));
    }
    else
    {
      // the row says refused or stale; the tooltip says why
      const auto why = QString::fromStdString(row.excluded);
      apart += QString{"<tr><td><i>%1</i></td><td align=right><i>%2</i></td>"
                       "<td><i>%3, not in the total</i></td></tr>"}
                 .arg(QString::fromStdString(row.type))
                 .arg(formatCount(row.areas))
                 .arg(why.section(':', 0, 0).toHtmlEscaped());
      reasons << QString::fromStdString(row.type) + ": " + why;
    }
  }
  m_counterLabel->setToolTip(reasons.join("\n"));
  const auto total = counted.empty() ? mdl::AasTypeRam{} : counted.back();
  const auto permille = mdl::aasBudgetPermille(total.bytes);
  m_counterLabel->setText(
    tr("<b>AAS after the bake</b> (estimated RAM against the %1 GB budget)"
       "<table cellspacing=4><tr><th align=left>type</th><th align=right>areas</th>"
       "<th align=right>RAM</th></tr>%2"
       "<tr><td><b>total</b></td><td align=right><b>%3</b></td><td align=right><b>%4</b>"
       "</td></tr>%6</table>%5 % of the budget. Estimate: 1,734 B an area, measured on "
       "R5's om64k hull at 8.8 reaches an area; fewer reaches use less (stock maps, about "
       "5: about half).")
      .arg(double(budget) / 1.0e9, 0, 'f', 0)
      .arg(rows)
      .arg(formatCount(total.areas))
      .arg(formatBytes(total.bytes))
      .arg(QString::number(permille / 10) + "." + QString::number(permille % 10))
      .arg(apart));
  m_counterLabel->setVisible(true);
}

void AasPanel::updateKindChoice()
{
  // K5 fix2 (Fable finding 8): the kinds the list holds, with their rows; the chosen kind
  // stays chosen while the new list has it
  const auto current = m_kindChoice->currentData().toString();
  auto rows = std::map<std::string, size_t>{};
  if (m_overlay)
  {
    for (const auto& problem : m_overlay->problems)
    {
      ++rows[problem.kind];
    }
  }
  m_kindChoice->clear();
  m_kindChoice->addItem(tr("Every kind"), QString{});
  for (const auto& [kind, count] : rows)
  {
    m_kindChoice->addItem(
      QString{"%1 (%2)"}.arg(QString::fromStdString(kind)).arg(formatCount(count)),
      QString::fromStdString(kind));
  }
  m_kindChoice->setCurrentIndex(std::max(m_kindChoice->findData(current), 0));
}

void AasPanel::updateProblemTable()
{
  m_problemTable->setUpdatesEnabled(false);
  // filled unsorted, then sorted once by the header's column (K5 fix2)
  m_problemTable->setSortingEnabled(false);
  m_problemTable->clearContents();
  m_visibleProblems.clear();
  if (m_overlay)
  {
    // one kind: its rows at every level; every kind: INFO only with the Info box
    const auto kind = m_kindChoice->currentData().toString().toStdString();
    const auto showInfo = m_infoCheck->isChecked();
    for (size_t i = 0; i < m_overlay->problems.size(); ++i)
    {
      const auto& problem = m_overlay->problems[i];
      if (kind.empty() ? (showInfo || problem.level > 0) : problem.kind == kind)
      {
        m_visibleProblems.push_back(i);
      }
    }
  }
  m_problemTable->setRowCount(int(m_visibleProblems.size()));
  for (size_t row = 0; row < m_visibleProblems.size(); ++row)
  {
    const auto index = m_visibleProblems[row];
    const auto& problem = m_overlay->problems[index];
    const auto r = int(row);
    auto* rank = new SortItem{QString::number(index + 1), double(index)};
    rank->setData(ProblemIndexRole, qulonglong(index));
    m_problemTable->setItem(r, 0, rank);
    m_problemTable->setItem(
      r, 1, new SortItem{levelName(problem.level), double(problem.level)});
    m_problemTable->setItem(r, 2, new SortItem{QString::fromStdString(problem.kind)});
    // scores are floor u^2 or counts: whole numbers from 100 up
    m_problemTable->setItem(
      r,
      3,
      new SortItem{
        std::abs(problem.score) >= 100.0 ? QString::number(problem.score, 'f', 0)
                                         : QString::number(problem.score, 'g', 4),
        problem.score});
    m_problemTable->setItem(
      r, 4, new SortItem{QString::number(problem.area), double(problem.area)});
    m_problemTable->setItem(r, 5, new SortItem{formatPlace(problem.place)});
    m_problemTable->setItem(r, 6, new SortItem{problemDetail(problem)});
  }
  m_problemTable->setSortingEnabled(true);
  m_problemTable->resizeColumnsToContents();
  m_problemTable->setUpdatesEnabled(true);
  m_currentRow = -1;
  updateFixLabel();
}

std::optional<size_t> AasPanel::problemIndex(const int row) const
{
  const auto* item = row >= 0 ? m_problemTable->item(row, 0) : nullptr;
  if (!m_overlay || !item)
  {
    return std::nullopt;
  }
  const auto index = size_t(item->data(ProblemIndexRole).toULongLong());
  return index < m_overlay->problems.size() ? std::optional{index} : std::nullopt;
}

void AasPanel::updatePointFiles()
{
  m_pointFileList->clear();
  for (const auto& path : m_pointFiles)
  {
    m_pointFileList->addItem(pathAsQString(path.filename()));
  }
  m_pointFileHeader->setVisible(!m_pointFiles.empty());
  m_pointFileList->setVisible(!m_pointFiles.empty());
}

void AasPanel::updateCrosshair()
{
  if (!m_overlay)
  {
    m_crosshairLabel->clear();
    return;
  }
  if (m_crosshairArea == 0 || m_crosshairArea >= m_overlay->areas.size())
  {
    m_crosshairLabel->setText(tr("Crosshair: no AAS floor"));
    return;
  }
  const auto& area = m_overlay->areas[m_crosshairArea];
  m_crosshairLabel->setText(
    tr("Crosshair: area %1, cluster %2, %3 (every reach: %4), out %5, in %6, layer %7, "
       "floor %8 u2, %9")
      .arg(m_crosshairArea)
      .arg(area.cluster)
      .arg(className(area.cls))
      .arg(className(area.clsAll))
      .arg(area.out)
      .arg(area.in)
      .arg(area.layer)
      .arg(double(area.floor), 0, 'f', 0)
      .arg(flagNames(area)));
}

void AasPanel::updateFixLabel()
{
  const auto index = problemIndex(m_currentRow);
  if (!index)
  {
    m_fixLabel->clear();
    return;
  }
  const auto& problem = m_overlay->problems[*index];
  m_fixLabel->setText(QString::fromStdString(
    fmt::format("{}: {}", problem.kind, mdl::aasProblemFix(problem.kind))));
}

void AasPanel::updateRenderer()
{
  auto* renderer = m_document.aasOverlayRenderer();
  if (!m_overlay || !renderer)
  {
    return;
  }

  auto options = render::AasColorOptions{};
  options.mode = render::AasColorMode(m_modeChoice->currentData().toInt());
  options.everyReach = m_everyReachCheck->isChecked();
  if (m_bandCheck->isChecked())
  {
    options.zMin = float(m_bandMinSpin->value());
    options.zMax = float(m_bandMaxSpin->value());
  }
  if (m_clusterSpin->value() >= 0)
  {
    options.cluster = m_clusterSpin->value();
  }
  options.area = uint32_t(m_areaSpin->value());

  auto style = render::AasOverlayStyle{};
  style.alpha = std::clamp(pref(Preferences::AasOverlayAlpha), 0.0f, 1.0f);
  style.edgeColor = pref(Preferences::AasOverlayEdgeColor);
  style.showEdges = m_edgesCheck->isChecked();
  style.showReaches = m_reachesCheck->isChecked();
  style.reachRadius = std::max(pref(Preferences::AasOverlayReachRadius), 0.0f);
  style.filterRadius = float(m_radiusSpin->value());
  style.everyReach = options.everyReach;
  style.showProblems = m_problemsCheck->isChecked();

  renderer->setStyle(style);
  renderer->setAreaColors(render::aasAreaColors(*m_overlay, options));
  notifyViews();
}

void AasPanel::notifyViews()
{
  m_document.aasOverlayDidChangeNotifier();
}

void AasPanel::selectProblemRow(const int row, const bool showPlace)
{
  const auto found = problemIndex(row);
  if (!found)
  {
    return;
  }
  m_currentRow = row;
  const auto index = *found;
  if (m_problemTable->currentRow() != row)
  {
    m_problemTable->setCurrentCell(row, 0);
  }
  if (auto* renderer = m_document.aasOverlayRenderer())
  {
    renderer->setSelectedProblem(int(index));
  }
  updateFixLabel();
  if (showPlace)
  {
    // K5 fix2 (Fable finding 5): back and up by the problem's size (the core's rule)
    const auto& problem = m_overlay->problems[index];
    m_document.requestAasOverlayPlace(
      problem.place, mdl::aasProblemShowDistance(problem));
  }
  notifyViews();
}

void AasPanel::showNextProblem(const int step)
{
  if (m_visibleProblems.empty())
  {
    return;
  }
  const auto count = int(m_visibleProblems.size());
  const auto row = m_currentRow < 0 ? (step > 0 ? 0 : count - 1)
                                    : ((m_currentRow + step) % count + count) % count;
  selectProblemRow(row, true);
}

bool AasPanel::hasProblems() const
{
  return !m_visibleProblems.empty();
}

} // namespace tb::ui
