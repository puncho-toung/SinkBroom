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

#include "ui/QuickCompileDialog.h"

#include <QAbstractSpinBox>
#include <QCheckBox>
#include <QCloseEvent>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QEvent>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPoint>
#include <QPushButton>
#include <QScrollArea>
#include <QSpinBox>
#include <QString>
#include <QStringList>
#include <QTabWidget>
#include <QTextDocument>
#include <QTextEdit>
#include <QTimer>
#include <QVBoxLayout>
#include <QWidget>

#include "base/Error.h"
#include "base/Logger.h"
#include "base/PreferenceManager.h"
#include "el/Interpolate.h"
#include "mdl/GameConfig.h"
#include "mdl/GameEngineProfile.h"
#include "mdl/GameInfo.h"
#include "mdl/GameManager.h"
#include "mdl/Map.h"
#include "ui/AppController.h"
#include "ui/BorderLine.h"
#include "ui/CompilationVariables.h"
#include "ui/CurrentGameIndicator.h"
#include "ui/DialogButtonLayout.h"
#include "ui/FixedWidthFont.h"
#include "ui/FormWithSectionsLayout.h"
#include "ui/GameEngineDialog.h"
#include "ui/GameToolAutoDetect.h"
#include "ui/ImageUtils.h"
#include "ui/LaunchGameEngine.h"
#include "ui/MapDocument.h"
#include "ui/QPathUtils.h"
#include "ui/QStyleUtils.h"
#include "ui/Splitter.h"
#include "ui/TextOutputAdapter.h"
#include "ui/TitledPanel.h"
#include "ui/ViewConstants.h"

#include "kd/contracts.h"
#include "kd/invoke.h"
#include "kd/path_utils.h"
#include "kd/result.h"
#include "kd/string_compare.h"

#include <algorithm>
#include <cstddef>
#include <filesystem>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace tb::ui
{
namespace
{

class WheelFocusGuard : public QObject
{
public:
  using QObject::QObject;

  bool eventFilter(QObject* watched, QEvent* event) override
  {
    if (event->type() == QEvent::Wheel)
    {
      if (const auto* widget = qobject_cast<QWidget*>(watched);
          widget && !widget->hasFocus())
      {
        event->ignore();
        return true;
      }
    }
    return QObject::eventFilter(watched, event);
  }
};

void installWheelGuard(QWidget* root, WheelFocusGuard* guard)
{
  for (auto* spin : root->findChildren<QAbstractSpinBox*>())
  {
    spin->setFocusPolicy(Qt::StrongFocus);
    spin->installEventFilter(guard);
  }
  for (auto* combo : root->findChildren<QComboBox*>())
  {
    combo->setFocusPolicy(Qt::StrongFocus);
    combo->installEventFilter(guard);
  }
}

QWidget* wrapInScrollArea(QWidget* content)
{
  auto* scroll = new QScrollArea{};
  scroll->setWidgetResizable(true);
  scroll->setFrameShape(QFrame::NoFrame);
  scroll->setWidget(content);
  return scroll;
}

QCheckBox* makeCheckBox(
  const QString& label, const QString& tooltip, const QString& objectName = {})
{
  auto* box = new QCheckBox{label};
  box->setToolTip(tooltip);
  if (!objectName.isEmpty())
  {
    box->setObjectName(objectName);
  }
  return box;
}

QSpinBox* makeIntSpin(const int minVal, const int maxVal, const int step = 1)
{
  auto* spin = new QSpinBox{};
  spin->setRange(minVal, maxVal);
  spin->setSingleStep(step);
  spin->setKeyboardTracking(false);
  return spin;
}

QDoubleSpinBox* makeDoubleSpin(
  const double minVal, const double maxVal, const int decimals, const double step)
{
  auto* spin = new QDoubleSpinBox{};
  spin->setRange(minVal, maxVal);
  spin->setDecimals(decimals);
  spin->setSingleStep(step);
  spin->setKeyboardTracking(false);
  return spin;
}

QHBoxLayout* makeInlineRow(const std::vector<QWidget*>& widgets, const int stretchIndex = -1)
{
  auto* layout = new QHBoxLayout{};
  layout->setContentsMargins(0, 0, 0, 0);
  layout->setSpacing(LayoutConstants::MediumHMargin);
  for (size_t i = 0; i < widgets.size(); ++i)
  {
    layout->addWidget(widgets[i], static_cast<int>(i) == stretchIndex ? 1 : 0);
  }
  if (stretchIndex < 0)
  {
    layout->addStretch(1);
  }
  return layout;
}

const mdl::CompilationTool* findTool(
  const mdl::GameInfo& gameInfo, const std::string_view toolName)
{
  const auto it = std::ranges::find_if(
    gameInfo.gameConfig.compilationTools,
    [&](const auto& tool) { return kdl::ci::str_is_equal(tool.name, toolName); });
  return it != gameInfo.gameConfig.compilationTools.end() ? &*it : nullptr;
}

std::filesystem::path toolPathValue(
  const mdl::GameInfo& gameInfo, const std::string_view toolName)
{
  if (const auto* tool = findTool(gameInfo, toolName))
  {
    return PreferenceManager::instance().get(tool->pathPreference);
  }
  return {};
}

bool selectComboData(QComboBox* combo, const int value)
{
  const auto index = combo->findData(value);
  if (index >= 0)
  {
    combo->setCurrentIndex(index);
    return true;
  }
  return false;
}

} // namespace

struct QuickCompileDialog::Controls
{
  CurrentGameIndicator* gameIndicator = nullptr;

  // Warning banner
  QFrame* warningBanner = nullptr;
  QLabel* warningLabel = nullptr;
  QPushButton* useInEngineButton = nullptr;
  QPushButton* fixAcousticsButton = nullptr;
  QPushButton* openPreferencesButton = nullptr;

  Splitter* splitter = nullptr;
  QTabWidget* tabs = nullptr;

  // Tab 1: Map compile (dmap)
  QCheckBox* dmapEnabled = nullptr;
  QWidget* dmapBody = nullptr;
  QComboBox* dmapRunner = nullptr;
  QCheckBox* dmapUseLightCarve = nullptr;
  QComboBox* dmapLightCarveMode = nullptr;
  QCheckBox* dmapUseAasMode = nullptr;
  QComboBox* dmapAasMode = nullptr;
  QLineEdit* dmapAasTypes = nullptr;
  QLabel* dmapAasOverrideHint = nullptr;
  QCheckBox* dmapUseAcousticMode = nullptr;
  QComboBox* dmapAcousticMode = nullptr;
  QLabel* dmapAcousticOverrideHint = nullptr;
  QCheckBox* dmapUseBlockSize = nullptr;
  QSpinBox* dmapBlockSizeX = nullptr;
  QSpinBox* dmapBlockSizeY = nullptr;
  QSpinBox* dmapBlockSizeZ = nullptr;
  QCheckBox* dmapUseChunkGrid = nullptr;
  QComboBox* dmapChunkGrid = nullptr;
  QCheckBox* dmapUseMaxSurfaceVerts = nullptr;
  QSpinBox* dmapMaxSurfaceVerts = nullptr;
  QCheckBox* dmapNoMerge = nullptr;
  QCheckBox* dmapNoFlood = nullptr;
  QCheckBox* dmapNoOpt = nullptr;
  QCheckBox* dmapNoCurves = nullptr;
  QCheckBox* dmapNoModels = nullptr;
  QCheckBox* dmapNoClipSides = nullptr;
  QCheckBox* dmapNoCarve = nullptr;
  QCheckBox* dmapNoTjunc = nullptr;
  QCheckBox* dmapNoCm = nullptr;
  QCheckBox* dmapAltSplit = nullptr;
  QCheckBox* dmapGlView = nullptr;
  QCheckBox* dmapObj = nullptr;
  QCheckBox* dmapAsciiTree = nullptr;
  QCheckBox* dmapVerbose = nullptr;
  QCheckBox* dmapVerboseEntities = nullptr;
  QCheckBox* dmapDraw = nullptr;
  QCheckBox* dmapPhaseTimes = nullptr;
  QCheckBox* dmapAcousticVerbose = nullptr;
  QCheckBox* dmapAcousticDump = nullptr;
  QLineEdit* dmapExtraSwitches = nullptr;

  // Tab 2: AAS
  QCheckBox* aasEnabled = nullptr;
  QWidget* aasBody = nullptr;
  QComboBox* aasCommand = nullptr;
  QCheckBox* aasUseTypeFilter = nullptr;
  QComboBox* aasTypeFilterMode = nullptr;
  QLineEdit* aasTypes = nullptr;
  QCheckBox* aasRouterBake = nullptr;
  QCheckBox* aasUsePatches = nullptr;
  QCheckBox* aasWriteBrushMap = nullptr;
  QCheckBox* aasPlayerFlood = nullptr;
  QCheckBox* aasNoOptimize = nullptr;
  QLineEdit* aasExtraSwitches = nullptr;

  // Tab 3: Acoustics
  QCheckBox* acousticsEnabled = nullptr;
  QWidget* acousticsBody = nullptr;
  QCheckBox* acousticsFast = nullptr;

  // Tab 4: Lighting bakes
  QCheckBox* lightGridEnabled = nullptr;
  QWidget* lightGridBody = nullptr;
  QCheckBox* lightGridUseBackend = nullptr;
  QComboBox* lightGridBackend = nullptr;
  QCheckBox* lightGridUseProjection = nullptr;
  QComboBox* lightGridProjection = nullptr;
  QCheckBox* lightGridUseLimit = nullptr;
  QSpinBox* lightGridLimit = nullptr;
  QCheckBox* lightGridUseBounce = nullptr;
  QSpinBox* lightGridBounce = nullptr;
  QCheckBox* lightGridUseBounceGain = nullptr;
  QDoubleSpinBox* lightGridBounceGain = nullptr;
  QCheckBox* lightGridUseDirGain = nullptr;
  QDoubleSpinBox* lightGridDirGain = nullptr;
  QCheckBox* lightGridUseGrid = nullptr;
  QSpinBox* lightGridX = nullptr;
  QSpinBox* lightGridY = nullptr;
  QSpinBox* lightGridZ = nullptr;
  QCheckBox* lightGridUseThreads = nullptr;
  QSpinBox* lightGridThreads = nullptr;
  QCheckBox* lightGridExactHalf = nullptr;
  QCheckBox* lightGridFastReadback = nullptr;
  QCheckBox* lightGridExactStream = nullptr;

  QWidget* lightGridRaysGroup = nullptr;
  QCheckBox* lightGridUseRayFace = nullptr;
  QComboBox* lightGridRayFace = nullptr;
  QCheckBox* lightGridUseRayBackFaces = nullptr;
  QComboBox* lightGridRayBackFaces = nullptr;
  QCheckBox* lightGridUseRaySub = nullptr;
  QSpinBox* lightGridRaySub = nullptr;
  QCheckBox* lightGridUseLightSetWindow = nullptr;
  QDoubleSpinBox* lightGridLightSetWindow = nullptr;
  QCheckBox* lightGridUseRayBatch = nullptr;
  QSpinBox* lightGridRayBatch = nullptr;
  QCheckBox* lightGridUseRayLights = nullptr;
  QLineEdit* lightGridRayLights = nullptr;
  QCheckBox* lightGridRayBounceBc6h = nullptr;
  QCheckBox* lightGridRayNoShortcut = nullptr;
  QCheckBox* lightGridRayNoFilter = nullptr;
  QCheckBox* lightGridRayNoSky = nullptr;
  QCheckBox* lightGridNoLightSets = nullptr;
  QCheckBox* lightGridRaySeeClosedPortals = nullptr;
  QCheckBox* lightGridRayNearZero = nullptr;
  QCheckBox* lightGridRayValid = nullptr;
  QLineEdit* lightGridExtraSwitches = nullptr;

  QCheckBox* envProbesEnabled = nullptr;
  QWidget* envProbesBody = nullptr;
  QCheckBox* envProbesUseThreads = nullptr;
  QSpinBox* envProbesThreads = nullptr;
  QCheckBox* envProbesNoBounce = nullptr;
  QLineEdit* envProbesExtraSwitches = nullptr;

  // Tab 5: Launch
  QCheckBox* launchEnabled = nullptr;
  QWidget* launchBody = nullptr;
  QCheckBox* launchLoadMap = nullptr;
  QComboBox* launchMapCommand = nullptr;
  QCheckBox* launchTestExport = nullptr;
  QCheckBox* launchInlineBakes = nullptr;
  QComboBox* launchEngineProfile = nullptr;
  QPushButton* launchConfigureEnginesButton = nullptr;
  QLineEdit* launchExtraSwitches = nullptr;

  // Output pane and bottom buttons
  TitledPanel* outputPanel = nullptr;
  QTextEdit* output = nullptr;
  QLabel* statusLabel = nullptr;
  QPushButton* stopButton = nullptr;
  QPushButton* runButton = nullptr;
  QPushButton* closeButton = nullptr;
};

QuickCompileDialog::QuickCompileDialog(
  AppController& appController,
  MapDocument& document,
  CameraProviderFn cameraProvider,
  PrepareForRunFn prepareForRun,
  QWidget* parent)
  : QDialog{parent}
  , m_appController{appController}
  , m_document{document}
  , m_cameraProvider{std::move(cameraProvider)}
  , m_prepareForRun{std::move(prepareForRun)}
  , m_controls{std::make_unique<Controls>()}
  , m_spinSaveTimer{new QTimer{this}}
{
  contract_assert(static_cast<bool>(m_cameraProvider));

  m_spinSaveTimer->setSingleShot(true);
  m_spinSaveTimer->setInterval(250);
  connect(m_spinSaveTimer, &QTimer::timeout, this, [this]() { saveConfig(); });

  setObjectName("QuickCompileDialog");
  createGui();
  connectControls();
  connectObservers();
  loadFromGameInfo();

  setMinimumSize(640, 520);
  resize(780, 720);
}

QuickCompileDialog::~QuickCompileDialog()
{
  if (m_spinSaveTimer)
  {
    m_spinSaveTimer->stop();
  }
  stopCompilation();
}

bool QuickCompileDialog::running() const
{
  return m_run.running();
}

void QuickCompileDialog::startCompileAndLaunch(const bool runPrepareCallback)
{
  if (m_run.running())
  {
    return;
  }

  if (runPrepareCallback && m_prepareForRun && !m_prepareForRun())
  {
    return;
  }

  executeCompileAndLaunch();
}

void QuickCompileDialog::stopCompilation()
{
  if (m_run.running())
  {
    m_stopRequested = true;
    m_pendingLaunch.reset();
    m_run.terminate();
  }
}

void QuickCompileDialog::flushPendingEdits()
{
  commitPendingControlEdits();
  saveConfig();
}

void QuickCompileDialog::reloadForDocument()
{
  stopCompilation();
  m_pendingLaunch.reset();

  const auto& gameInfo = m_document.map().gameInfo();
  auto iconPath = gameInfo.gameConfig.findConfigFile(gameInfo.gameConfig.icon);
  if (iconPath.empty())
  {
    iconPath = std::filesystem::path{"DefaultGameIcon.svg"};
  }
  m_controls->gameIndicator->set(
    QString::fromStdString(gameInfo.gameConfig.name), loadPixmap(iconPath));

  loadFromGameInfo();
}

void QuickCompileDialog::createGui()
{
  setWindowIconTB(this);
  setWindowTitle(tr("Compile and Launch Options"));

  auto& c = *m_controls;

  c.gameIndicator = new CurrentGameIndicator{m_document.map().gameInfo()};

  // Warning banner
  c.warningBanner = new QFrame{};
  c.warningBanner->setObjectName("QuickCompileDialog_WarningBanner");
  c.warningBanner->setFrameShape(QFrame::StyledPanel);
  c.warningBanner->setAutoFillBackground(true);

  c.warningLabel = new QLabel{};
  c.warningLabel->setObjectName("QuickCompileDialog_WarningLabel");
  c.warningLabel->setWordWrap(true);
  setErrorStyle(c.warningLabel);

  c.useInEngineButton = new QPushButton{tr("Use RBDoom3BFG (in engine)")};
  c.useInEngineButton->setObjectName("QuickCompileDialog_UseInEngineButton");

  c.fixAcousticsButton = new QPushButton{tr("Use Stage A only (noAcousticBake)")};
  c.fixAcousticsButton->setObjectName("QuickCompileDialog_FixAcousticsButton");

  c.openPreferencesButton = new QPushButton{tr("Open Preferences...")};
  c.openPreferencesButton->setObjectName("QuickCompileDialog_OpenPreferencesButton");

  auto* bannerButtonLayout = new QHBoxLayout{};
  bannerButtonLayout->setContentsMargins(0, 0, 0, 0);
  bannerButtonLayout->setSpacing(LayoutConstants::MediumHMargin);
  bannerButtonLayout->addWidget(c.useInEngineButton);
  bannerButtonLayout->addWidget(c.fixAcousticsButton);
  bannerButtonLayout->addWidget(c.openPreferencesButton);
  bannerButtonLayout->addStretch(1);

  auto* bannerLayout = new QVBoxLayout{};
  bannerLayout->setContentsMargins(
    LayoutConstants::WideHMargin,
    LayoutConstants::MediumVMargin,
    LayoutConstants::WideHMargin,
    LayoutConstants::MediumVMargin);
  bannerLayout->setSpacing(LayoutConstants::NarrowVMargin);
  bannerLayout->addWidget(c.warningLabel);
  bannerLayout->addLayout(bannerButtonLayout);
  c.warningBanner->setLayout(bannerLayout);
  c.warningBanner->hide();

  // Tabs
  c.tabs = new QTabWidget{};
  c.tabs->setObjectName("QuickCompileDialog_Tabs");
  c.tabs->addTab(createMapCompileTab(), tr("Map compile"));
  c.tabs->addTab(createAasTab(), tr("AAS"));
  c.tabs->addTab(createAcousticsTab(), tr("Acoustics"));
  c.tabs->addTab(createLightingBakesTab(), tr("Lighting bakes"));
  c.tabs->addTab(createLaunchTab(), tr("Launch"));

  installWheelGuard(c.tabs, new WheelFocusGuard{this});

  // Output pane
  c.outputPanel = new TitledPanel{tr("Output")};
  c.output = new QTextEdit{};
  c.output->setObjectName("QuickCompileDialog_Output");
  c.output->setReadOnly(true);
  c.output->setUndoRedoEnabled(false);
  c.output->document()->setMaximumBlockCount(50000);
  c.output->setFont(Fonts::fixedWidthFont());
  c.output->setContextMenuPolicy(Qt::CustomContextMenu);
  connect(
    c.output,
    &QWidget::customContextMenuRequested,
    this,
    &QuickCompileDialog::showOutputContextMenu);

  auto* outputLayout = new QVBoxLayout{};
  outputLayout->setContentsMargins(0, 0, 0, 0);
  outputLayout->setSpacing(0);
  outputLayout->addWidget(c.output);
  c.outputPanel->getPanel()->setLayout(outputLayout);

  c.splitter = new Splitter{Qt::Vertical};
  c.splitter->addWidget(c.tabs);
  c.splitter->addWidget(c.outputPanel);
  c.splitter->setSizes({460, 200});

  // Bottom buttons
  auto* buttonBox = new QDialogButtonBox{};
  c.stopButton = buttonBox->addButton(tr("Stop"), QDialogButtonBox::NoRole);
  c.stopButton->setObjectName("QuickCompileDialog_StopButton");
  c.runButton = buttonBox->addButton(tr("Compile and Launch"), QDialogButtonBox::NoRole);
  c.runButton->setObjectName("QuickCompileDialog_RunButton");
  c.closeButton = buttonBox->addButton(tr("Close"), QDialogButtonBox::RejectRole);
  c.closeButton->setObjectName("QuickCompileDialog_CloseButton");
  c.runButton->setDefault(true);

  c.statusLabel = new QLabel{};
  c.statusLabel->setObjectName("QuickCompileDialog_StatusLabel");
  c.statusLabel->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);

  auto* buttonLayout = new QHBoxLayout{};
  buttonLayout->setContentsMargins(0, 0, 0, 0);
  buttonLayout->setSpacing(LayoutConstants::WideHMargin);
  buttonLayout->addWidget(c.statusLabel, 1, Qt::AlignVCenter);
  buttonLayout->addWidget(buttonBox);

  auto* dialogLayout = new QVBoxLayout{};
  dialogLayout->setContentsMargins(0, 0, 0, 0);
  dialogLayout->setSpacing(0);
  dialogLayout->addWidget(c.gameIndicator);
  dialogLayout->addWidget(new BorderLine{});
  dialogLayout->addWidget(c.warningBanner);
  dialogLayout->addWidget(c.splitter, 1);
  dialogLayout->addLayout(wrapDialogButtonBox(buttonLayout));
  insertTitleBarSeparator(dialogLayout);

  setLayout(dialogLayout);
}

QWidget* QuickCompileDialog::createMapCompileTab()
{
  auto& c = *m_controls;

  c.dmapEnabled = makeCheckBox(
    tr("Run map compile (dmap)"),
    tr("Run dmap to compile the map into .proc, .cm, and (unless disabled) .aas and "
       "acoustic files."),
    "QuickCompileDialog_DmapEnabled");

  c.dmapRunner = new QComboBox{};
  c.dmapRunner->setObjectName("QuickCompileDialog_DmapRunner");
  c.dmapRunner->addItem(
    tr("rbdmap (standalone, -nogui)"), static_cast<int>(mdl::DmapRunner::Rbdmap));
  c.dmapRunner->addItem(
    tr("RBDoom3BFG (in engine)"), static_cast<int>(mdl::DmapRunner::InEngine));
  c.dmapRunner->setToolTip(
    tr("Standalone rbdmap runs headless (-nogui) and skips acoustic Stage B; "
       "in-engine RBDoom3BFG runs +dmap ... +quit and can also run acoustic Stage B."));

  // Exclusive groups
  c.dmapUseLightCarve = makeCheckBox(
    tr("Light carving"),
    tr("Override whether dmap carves brush surfaces against light volumes (engine "
       "default: noLightCarve)."),
    "QuickCompileDialog_DmapUseLightCarve");
  c.dmapLightCarveMode = new QComboBox{};
  c.dmapLightCarveMode->setObjectName("QuickCompileDialog_DmapLightCarveMode");
  c.dmapLightCarveMode->addItem(
    tr("Light carve (lightCarve)"), static_cast<int>(mdl::DmapLightCarveMode::LightCarve));
  c.dmapLightCarveMode->addItem(
    tr("No light carve (noLightCarve)"),
    static_cast<int>(mdl::DmapLightCarveMode::NoLightCarve));

  c.dmapUseAasMode = makeCheckBox(
    tr("AAS in dmap"),
    tr("Override AAS compilation during dmap: skip AAS (noAAS) or build only listed "
       "AAS types (aasTypes)."),
    "QuickCompileDialog_DmapUseAasMode");
  c.dmapAasMode = new QComboBox{};
  c.dmapAasMode->setObjectName("QuickCompileDialog_DmapAasMode");
  c.dmapAasMode->addItem(
    tr("Skip AAS (noAAS)"), static_cast<int>(mdl::DmapAasMode::NoAas));
  c.dmapAasMode->addItem(
    tr("Specific AAS types (aasTypes)"), static_cast<int>(mdl::DmapAasMode::AasTypes));
  c.dmapAasTypes = new QLineEdit{};
  c.dmapAasTypes->setObjectName("QuickCompileDialog_DmapAasTypes");
  c.dmapAasTypes->setPlaceholderText(tr("e.g. aas48 aas96"));
  c.dmapAasTypes->setToolTip(
    tr("Space- or '+'-separated AAS type list passed to dmap aasTypes."));

  c.dmapAasOverrideHint = new QLabel{
    tr("Note: the separate AAS tab is enabled, so dmap will pass noAAS automatically.")};
  c.dmapAasOverrideHint->setWordWrap(true);
  setInfoStyle(c.dmapAasOverrideHint);

  c.dmapUseAcousticMode = makeCheckBox(
    tr("Acoustics in dmap"),
    tr("Override acoustic handling inside dmap: Stage A only (noAcousticBake), fast "
       "Stage B (acousticFast), or skip and delete acoustic files (noAcoustic)."),
    "QuickCompileDialog_DmapUseAcousticMode");
  c.dmapAcousticMode = new QComboBox{};
  c.dmapAcousticMode->setObjectName("QuickCompileDialog_DmapAcousticMode");
  c.dmapAcousticMode->addItem(
    tr("Stage A only (noAcousticBake)"),
    static_cast<int>(mdl::DmapAcousticMode::NoAcousticBake));
  c.dmapAcousticMode->addItem(
    tr("Fast Stage B bake (acousticFast)"),
    static_cast<int>(mdl::DmapAcousticMode::AcousticFast));
  c.dmapAcousticMode->addItem(
    tr("Skip & delete acoustic files (noAcoustic)"),
    static_cast<int>(mdl::DmapAcousticMode::NoAcoustic));

  c.dmapAcousticOverrideHint = new QLabel{
    tr("Note: the separate Acoustics tab is enabled, so dmap will pass noAcousticBake "
       "automatically unless you override acoustics above.")};
  c.dmapAcousticOverrideHint->setWordWrap(true);
  setInfoStyle(c.dmapAcousticOverrideHint);

  // Value options
  c.dmapUseBlockSize = makeCheckBox(
    tr("BSP block size (blockSize)"),
    tr("Set BSP cut grid dimensions X Y Z (default 1024 1024 1024; 0 0 0 disables "
       "block cuts)."),
    "QuickCompileDialog_DmapUseBlockSize");
  c.dmapBlockSizeX = makeIntSpin(0, 65536, 64);
  c.dmapBlockSizeY = makeIntSpin(0, 65536, 64);
  c.dmapBlockSizeZ = makeIntSpin(0, 65536, 64);

  c.dmapUseChunkGrid = makeCheckBox(
    tr("Surface chunk grid (chunkGrid)"),
    tr("Cut world lit surfaces on a grid (128..1024 power of 2, or 0 to disable; "
       "default: worldspawn chunkGrid or 512)."),
    "QuickCompileDialog_DmapUseChunkGrid");
  c.dmapChunkGrid = new QComboBox{};
  c.dmapChunkGrid->setObjectName("QuickCompileDialog_DmapChunkGrid");
  c.dmapChunkGrid->addItem(tr("0 (disabled)"), 0);
  c.dmapChunkGrid->addItem("128", 128);
  c.dmapChunkGrid->addItem("256", 256);
  c.dmapChunkGrid->addItem("512", 512);
  c.dmapChunkGrid->addItem("1024", 1024);

  c.dmapUseMaxSurfaceVerts = makeCheckBox(
    tr("Max surface vertices (dmap_maxSurfaceVerts)"),
    tr("Set cvar dmap_maxSurfaceVerts to cap vertices per compiled surface (3 to 65535; "
       "default 65535)."),
    "QuickCompileDialog_DmapUseMaxSurfaceVerts");
  c.dmapMaxSurfaceVerts =
    makeIntSpin(mdl::MinDmapMaxSurfaceVerts, mdl::MaxDmapMaxSurfaceVerts, 1024);
  c.dmapMaxSurfaceVerts->setObjectName("QuickCompileDialog_DmapMaxSurfaceVerts");

  // Boolean switches
  c.dmapNoMerge = makeCheckBox(
    tr("Skip face merging (noMerge)"), tr("Skip merging coplanar BSP faces."));
  c.dmapNoFlood = makeCheckBox(
    tr("Skip area flood (noFlood)"),
    tr("Skip area flooding; also skips acoustic Stage A."));
  c.dmapNoOpt = makeCheckBox(
    tr("Skip triangle optimization (noOpt)"),
    tr("Skip triangle optimization (redundant when noTjunc is set)."));
  c.dmapNoCurves = makeCheckBox(
    tr("Skip curves (noCurves)"), tr("Skip bezier patch curve processing."));
  c.dmapNoModels = makeCheckBox(
    tr("Skip model brushes (noModels)"),
    tr("Skip model brushes (sets noModelBrushes = true)."));
  c.dmapNoClipSides = makeCheckBox(
    tr("Skip clipping brush sides (noClipSides)"), tr("Skip clipping brush sides."));
  c.dmapNoCarve = makeCheckBox(
    tr("Disable full brush carving (noCarve)"),
    tr("Disable full brush carving (sets fullCarve = false; default true)."));
  c.dmapNoTjunc = makeCheckBox(
    tr("Skip T-junctions (noTjunc)"),
    tr("Skip T-junction fixing; also forces noOpt."));
  c.dmapNoCm = makeCheckBox(
    tr("Skip collision map (noCM)"), tr("Skip building the .cm collision map."));
  c.dmapAltSplit = makeCheckBox(
    tr("Alternate BSP splits (altsplit)"),
    tr("Enable alternate BSP split plane weights."));

  c.dmapVerbose = makeCheckBox(
    tr("Verbose logging (verbose)"),
    tr("Enable verbose dmap logging (sets dmap_verbose 1)."));
  c.dmapVerboseEntities = makeCheckBox(
    tr("Verbose entities (verboseentities)"),
    tr("Log detailed information for each entity during dmap."));
  c.dmapGlView = makeCheckBox(
    tr("Export portal debug .obj (glview)"),
    tr("Export BSP portals and debug details as .obj."));
  c.dmapObj = makeCheckBox(
    tr("Export BSP surfaces .obj (obj)"), tr("Export BSP render surfaces as .obj."));
  c.dmapAsciiTree = makeCheckBox(
    tr("Dump ASCII BSP tree (asciiTree)"), tr("Dump an ASCII representation of the BSP."));
  c.dmapDraw = makeCheckBox(
    tr("Debug draw flag (draw)"), tr("Enable debug drawing flag (drawflag = true)."));
  c.dmapPhaseTimes = makeCheckBox(
    tr("Log phase timings (dmap_phaseTimes)"),
    tr("Log per-phase timing breakdown (default 1; uncheck to set dmap_phaseTimes 0)."));
  c.dmapAcousticVerbose = makeCheckBox(
    tr("Acoustic verbose log (dmap_acousticVerbose)"),
    tr("Enable verbose logging during acoustic Stage A mesh building."));
  c.dmapAcousticDump = makeCheckBox(
    tr("Dump acoustic mesh .obj (dmap_acousticDump)"),
    tr("Dump the Stage A acoustic geometry mesh as .obj."));

  c.dmapExtraSwitches = new QLineEdit{};
  c.dmapExtraSwitches->setObjectName("QuickCompileDialog_DmapExtraSwitches");
  c.dmapExtraSwitches->setPlaceholderText(
    tr("Additional switches passed before the map name"));
  c.dmapExtraSwitches->setToolTip(
    tr("Raw switches appended to dmap before the map name."));

  auto* geomGrid = new QGridLayout{};
  geomGrid->setContentsMargins(0, 0, 0, 0);
  geomGrid->setHorizontalSpacing(LayoutConstants::WideHMargin);
  geomGrid->setVerticalSpacing(LayoutConstants::NarrowVMargin);
  const auto geomChecks = std::vector<QCheckBox*>{
    c.dmapNoMerge,
    c.dmapNoFlood,
    c.dmapNoOpt,
    c.dmapNoCurves,
    c.dmapNoModels,
    c.dmapNoClipSides,
    c.dmapNoCarve,
    c.dmapNoTjunc,
    c.dmapNoCm,
    c.dmapAltSplit,
  };
  for (size_t i = 0; i < geomChecks.size(); ++i)
  {
    geomGrid->addWidget(geomChecks[i], static_cast<int>(i / 2), static_cast<int>(i % 2));
  }

  auto* debugGrid = new QGridLayout{};
  debugGrid->setContentsMargins(0, 0, 0, 0);
  debugGrid->setHorizontalSpacing(LayoutConstants::WideHMargin);
  debugGrid->setVerticalSpacing(LayoutConstants::NarrowVMargin);
  const auto debugChecks = std::vector<QCheckBox*>{
    c.dmapVerbose,
    c.dmapVerboseEntities,
    c.dmapGlView,
    c.dmapObj,
    c.dmapAsciiTree,
    c.dmapDraw,
    c.dmapPhaseTimes,
    c.dmapAcousticVerbose,
    c.dmapAcousticDump,
  };
  for (size_t i = 0; i < debugChecks.size(); ++i)
  {
    debugGrid->addWidget(
      debugChecks[i], static_cast<int>(i / 2), static_cast<int>(i % 2));
  }

  auto* bodyForm = new FormWithSectionsLayout{};
  bodyForm->setContentsMargins(0, 0, 0, 0);
  bodyForm->setVerticalSpacing(LayoutConstants::MediumVMargin);
  bodyForm->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);

  bodyForm->addRow(tr("Compiler"), c.dmapRunner);

  bodyForm->addSection(tr("Exclusive options"));
  bodyForm->addRow(c.dmapUseLightCarve, c.dmapLightCarveMode);
  bodyForm->addRow(
    c.dmapUseAasMode, makeInlineRow({c.dmapAasMode, c.dmapAasTypes}, 1));
  bodyForm->addRow(c.dmapAasOverrideHint);
  bodyForm->addRow(c.dmapUseAcousticMode, c.dmapAcousticMode);
  bodyForm->addRow(c.dmapAcousticOverrideHint);

  bodyForm->addSection(tr("Grid and limits"));
  bodyForm->addRow(
    c.dmapUseBlockSize,
    makeInlineRow(
      {new QLabel{"X"},
       c.dmapBlockSizeX,
       new QLabel{"Y"},
       c.dmapBlockSizeY,
       new QLabel{"Z"},
       c.dmapBlockSizeZ}));
  bodyForm->addRow(c.dmapUseChunkGrid, c.dmapChunkGrid);
  bodyForm->addRow(c.dmapUseMaxSurfaceVerts, c.dmapMaxSurfaceVerts);

  bodyForm->addSection(tr("Geometry and BSP"));
  bodyForm->addRow(geomGrid);

  bodyForm->addSection(tr("Debug and logging"));
  bodyForm->addRow(debugGrid);

  bodyForm->addSection(tr("Extra switches"));
  bodyForm->addRow(tr("Extra switches"), c.dmapExtraSwitches);

  c.dmapBody = new QWidget{};
  c.dmapBody->setLayout(bodyForm);

  auto* outerLayout = new QVBoxLayout{};
  outerLayout->setContentsMargins(
    LayoutConstants::DialogOuterMargin,
    LayoutConstants::WideVMargin,
    LayoutConstants::DialogOuterMargin,
    LayoutConstants::WideVMargin);
  outerLayout->setSpacing(LayoutConstants::WideVMargin);
  outerLayout->addWidget(c.dmapEnabled);
  outerLayout->addWidget(c.dmapBody);
  outerLayout->addStretch(1);

  auto* content = new QWidget{};
  content->setLayout(outerLayout);
  return wrapInScrollArea(content);
}

QWidget* QuickCompileDialog::createAasTab()
{
  auto& c = *m_controls;

  c.aasEnabled = makeCheckBox(
    tr("Run AAS step"),
    tr("Run a dedicated AAS navigation build, reachability pass, or router map bake "
       "after dmap."),
    "QuickCompileDialog_AasEnabled");

  c.aasCommand = new QComboBox{};
  c.aasCommand->setObjectName("QuickCompileDialog_AasCommand");
  c.aasCommand->addItem(
    tr("runAAS (rbdmap)"), static_cast<int>(mdl::AasCommand::RunAasRbdmap));
  c.aasCommand->addItem(
    tr("runAAS (in engine)"), static_cast<int>(mdl::AasCommand::RunAasInEngine));
  c.aasCommand->addItem(
    tr("runReach (in engine)"), static_cast<int>(mdl::AasCommand::RunReachInEngine));
  c.aasCommand->addItem(
    tr("routerMap (rbdmap)"), static_cast<int>(mdl::AasCommand::RouterMapRbdmap));
  c.aasCommand->setToolTip(
    tr("runAAS compiles .aas navigation files; runReach recalculates reachability and "
       "clusters (in engine only); routerMap writes .rtg and bakes .walk.nlw4 (rbdmap "
       "only)."));

  c.aasUseTypeFilter = makeCheckBox(
    tr("Filter AAS types"),
    tr("Restrict runAAS to a single AAS type (-aasType) or a space/'+'-separated list "
       "(-aasTypes)."),
    "QuickCompileDialog_AasUseTypeFilter");
  c.aasTypeFilterMode = new QComboBox{};
  c.aasTypeFilterMode->setObjectName("QuickCompileDialog_AasTypeFilterMode");
  c.aasTypeFilterMode->addItem(
    tr("Single type (-aasType)"), static_cast<int>(mdl::AasTypeFilterMode::SingleType));
  c.aasTypeFilterMode->addItem(
    tr("Multiple types (-aasTypes)"),
    static_cast<int>(mdl::AasTypeFilterMode::MultipleTypes));
  c.aasTypes = new QLineEdit{};
  c.aasTypes->setObjectName("QuickCompileDialog_AasTypes");
  c.aasTypes->setPlaceholderText(tr("e.g. aas48 or aas48 aas96"));
  c.aasTypes->setToolTip(tr("AAS type name(s) passed to -aasType or -aasTypes."));

  c.aasRouterBake = makeCheckBox(
    tr("Bake router lists (aas_routerBake)"),
    tr("Sets aas_routerBake 1 (invokes aasrouterbake from the game folder to bake "
       ".walk.nlw4 router lists) or 0 to skip router baking."),
    "QuickCompileDialog_AasRouterBake");
  c.aasUsePatches = makeCheckBox(
    tr("Include bezier patches (-usePatches)"),
    tr("Include bezier patches in AAS collision geometry."));
  c.aasWriteBrushMap = makeCheckBox(
    tr("Write brush map (-writeBrushMap)"),
    tr("Write a brush map containing the AAS geometry."));
  c.aasPlayerFlood = makeCheckBox(
    tr("Flood from player spawns (-playerFlood)"),
    tr("Use player spawn points as valid AAS flood seeds."));
  c.aasNoOptimize = makeCheckBox(
    tr("Skip AAS optimization (-noOptimize)"), tr("Skip AAS area optimization."));

  c.aasExtraSwitches = new QLineEdit{};
  c.aasExtraSwitches->setObjectName("QuickCompileDialog_AasExtraSwitches");
  c.aasExtraSwitches->setPlaceholderText(
    tr("Additional switches passed before the map name"));
  c.aasExtraSwitches->setToolTip(
    tr("Raw switches appended to the AAS command before the map name."));

  auto* bodyForm = new FormWithSectionsLayout{};
  bodyForm->setContentsMargins(0, 0, 0, 0);
  bodyForm->setVerticalSpacing(LayoutConstants::MediumVMargin);
  bodyForm->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);

  bodyForm->addRow(tr("Command"), c.aasCommand);
  bodyForm->addSection(tr("Options"));
  bodyForm->addRow(
    c.aasUseTypeFilter, makeInlineRow({c.aasTypeFilterMode, c.aasTypes}, 1));
  bodyForm->addRow(c.aasRouterBake);
  bodyForm->addRow(c.aasUsePatches);
  bodyForm->addRow(c.aasWriteBrushMap);
  bodyForm->addRow(c.aasPlayerFlood);
  bodyForm->addRow(c.aasNoOptimize);
  bodyForm->addSection(tr("Extra switches"));
  bodyForm->addRow(tr("Extra switches"), c.aasExtraSwitches);

  c.aasBody = new QWidget{};
  c.aasBody->setLayout(bodyForm);

  auto* outerLayout = new QVBoxLayout{};
  outerLayout->setContentsMargins(
    LayoutConstants::DialogOuterMargin,
    LayoutConstants::WideVMargin,
    LayoutConstants::DialogOuterMargin,
    LayoutConstants::WideVMargin);
  outerLayout->setSpacing(LayoutConstants::WideVMargin);
  outerLayout->addWidget(c.aasEnabled);
  outerLayout->addWidget(c.aasBody);
  outerLayout->addStretch(1);

  auto* content = new QWidget{};
  content->setLayout(outerLayout);
  return wrapInScrollArea(content);
}

QWidget* QuickCompileDialog::createAcousticsTab()
{
  auto& c = *m_controls;

  c.acousticsEnabled = makeCheckBox(
    tr("Run acoustic bake (bakeAcoustics, in engine)"),
    tr("Runs RBDoom3BFG +bakeAcoustics [fast] <map> +quit (Steam Audio Stage B) "
       "without loading the map."),
    "QuickCompileDialog_AcousticsEnabled");

  auto* infoLabel = new QLabel{
    tr("Runs RBDoom3BFG +bakeAcoustics without loading the map. Requires the .sndmesh "
       "file written by dmap Stage A.")};
  infoLabel->setWordWrap(true);
  setInfoStyle(infoLabel);

  c.acousticsFast = makeCheckBox(
    tr("Fast bake preset (fast)"),
    tr("Pass 'fast' to bakeAcoustics to run Steam Audio Stage B with the faster "
       "preset."),
    "QuickCompileDialog_AcousticsFast");

  auto* bodyForm = new FormWithSectionsLayout{};
  bodyForm->setContentsMargins(0, 0, 0, 0);
  bodyForm->setVerticalSpacing(LayoutConstants::MediumVMargin);
  bodyForm->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);

  bodyForm->addRow(infoLabel);
  bodyForm->addRow(c.acousticsFast);

  c.acousticsBody = new QWidget{};
  c.acousticsBody->setLayout(bodyForm);

  auto* outerLayout = new QVBoxLayout{};
  outerLayout->setContentsMargins(
    LayoutConstants::DialogOuterMargin,
    LayoutConstants::WideVMargin,
    LayoutConstants::DialogOuterMargin,
    LayoutConstants::WideVMargin);
  outerLayout->setSpacing(LayoutConstants::WideVMargin);
  outerLayout->addWidget(c.acousticsEnabled);
  outerLayout->addWidget(c.acousticsBody);
  outerLayout->addStretch(1);

  auto* content = new QWidget{};
  content->setLayout(outerLayout);
  return wrapInScrollArea(content);
}

QWidget* QuickCompileDialog::createLightingBakesTab()
{
  auto& c = *m_controls;

  auto* infoLabel = new QLabel{
    tr("Light grids and environment probes require RBDoom3BFG with the map loaded and "
       "an active view. By default they run as a blocking pre-launch pass "
       "(+devmap ... +quit); use the Launch tab to run them inside the launched game "
       "instead.")};
  infoLabel->setWordWrap(true);
  setInfoStyle(infoLabel);

  // Light grids
  c.lightGridEnabled = makeCheckBox(
    tr("Bake light grids (bakeLightGrids)"),
    tr("Run bakeLightGrids in RBDoom3BFG with the map loaded."),
    "QuickCompileDialog_LightGridEnabled");

  c.lightGridUseBackend = makeCheckBox(
    tr("Sampling backend"),
    tr("Choose probe sampling backend: 6 engine renders per probe (capture, default) or "
       "Vulkan ray queries (rays; sets r_bakeRayTracing 1)."),
    "QuickCompileDialog_LightGridUseBackend");
  c.lightGridBackend = new QComboBox{};
  c.lightGridBackend->setObjectName("QuickCompileDialog_LightGridBackend");
  c.lightGridBackend->addItem(
    tr("Capture — 6 renders/probe (capture)"),
    static_cast<int>(mdl::LightGridBackend::Capture));
  c.lightGridBackend->addItem(
    tr("Ray tracing (rays; sets r_bakeRayTracing 1)"),
    static_cast<int>(mdl::LightGridBackend::Rays));

  c.lightGridUseProjection = makeCheckBox(
    tr("Tile projection"),
    tr("Override default direct cosine projection with L4 spherical harmonics "
       "(harmonics) or per-sample exact SH (exactSh; requires rayFace256 with rays)."),
    "QuickCompileDialog_LightGridUseProjection");
  c.lightGridProjection = new QComboBox{};
  c.lightGridProjection->setObjectName("QuickCompileDialog_LightGridProjection");
  c.lightGridProjection->addItem(
    tr("L4 spherical harmonics (harmonics)"),
    static_cast<int>(mdl::LightGridProjection::Harmonics));
  c.lightGridProjection->addItem(
    tr("Per-sample exact SH (exactSh)"),
    static_cast<int>(mdl::LightGridProjection::ExactSh));

  c.lightGridUseLimit = makeCheckBox(
    tr("Max probes per area (limit)"),
    tr("Cap maximum probes per area (at least 1000; engine default "
       "MAX_AREA_LIGHTGRID_POINTS)."));
  c.lightGridLimit = makeIntSpin(1000, 10000000, 1000);

  c.lightGridUseBounce = makeCheckBox(
    tr("Indirect bounces (bounce)"),
    tr("Set indirect bounce count (1 to 8; default r_lightGridBounces = 3)."));
  c.lightGridBounce = makeIntSpin(1, 8, 1);

  c.lightGridUseBounceGain = makeCheckBox(
    tr("Bounce gain (bounceGain)"),
    tr("Set indirect bounce gain multiplier (>= 0; default 1.0)."));
  c.lightGridBounceGain = makeDoubleSpin(0.0, 10.0, 2, 0.1);

  c.lightGridUseDirGain = makeCheckBox(
    tr("Directional gain (dirGain)"),
    tr("Set directional contrast gain (>= 1.0; default r_lightGridDirGain = 1.5)."));
  c.lightGridDirGain = makeDoubleSpin(1.0, 10.0, 2, 0.1);

  c.lightGridUseGrid = makeCheckBox(
    tr("Probe grid spacing (grid)"),
    tr("Set probe spacing vector X Y Z (default 64 64 128)."),
    "QuickCompileDialog_LightGridUseGrid");
  c.lightGridX = makeIntSpin(1, 4096, 8);
  c.lightGridY = makeIntSpin(1, 4096, 8);
  c.lightGridZ = makeIntSpin(1, 4096, 8);

  c.lightGridUseThreads = makeCheckBox(
    tr("Worker threads (mt)"),
    tr("Set worker thread count for bakeLightGrids (default: all CPU cores)."));
  c.lightGridThreads = makeIntSpin(1, 256, 1);

  c.lightGridExactHalf = makeCheckBox(
    tr("Half-res exact capture (exactHalf)"),
    tr("Use half-resolution exact capture pass."));
  c.lightGridFastReadback = makeCheckBox(
    tr("Fast GPU readback (fastReadback)"),
    tr("Use fast GPU readback path during capture."));
  c.lightGridExactStream = makeCheckBox(
    tr("Stream exact samples (exactStream)"),
    tr("Stream exact capture samples instead of buffering."));

  // Ray-only controls
  c.lightGridUseRayFace = makeCheckBox(
    tr("Ray face resolution (rayFace)"),
    tr("Set ray-query face size (32, 64, 128, or 256; default 64). Requires rays "
       "backend."));
  c.lightGridRayFace = new QComboBox{};
  c.lightGridRayFace->addItem("32 (rayFace32)", 32);
  c.lightGridRayFace->addItem("64 (rayFace64)", 64);
  c.lightGridRayFace->addItem("128 (rayFace128)", 128);
  c.lightGridRayFace->addItem("256 (rayFace256)", 256);

  c.lightGridUseRayBackFaces = makeCheckBox(
    tr("Ray back-faces"),
    tr("Allow rays to see world back-faces (raySeeWorldBackFaces) or all back-faces "
       "(rayWorldBackAll). Requires rays backend."));
  c.lightGridRayBackFaces = new QComboBox{};
  c.lightGridRayBackFaces->addItem(
    tr("World back-faces (raySeeWorldBackFaces)"),
    static_cast<int>(mdl::LightGridRayBackFaces::WorldBackFaces));
  c.lightGridRayBackFaces->addItem(
    tr("All back-faces (rayWorldBackAll)"),
    static_cast<int>(mdl::LightGridRayBackFaces::AllBackFaces));

  c.lightGridUseRaySub = makeCheckBox(
    tr("Ray sub-samples (raySub)"),
    tr("Set ray sub-samples per texel (1 to 8; default max(1, 256/rayFace)). Requires "
       "rays backend."));
  c.lightGridRaySub = makeIntSpin(1, 8, 1);

  c.lightGridUseLightSetWindow = makeCheckBox(
    tr("Light-set window (lightSetWindow)"),
    tr("Set light-set pruning window threshold (0.0 to 1.0). Requires rays backend."));
  c.lightGridLightSetWindow = makeDoubleSpin(0.0, 1.0, 3, 0.05);

  c.lightGridUseRayBatch = makeCheckBox(
    tr("Ray batch size (rayBatch)"),
    tr("Set number of probes dispatched per ray batch. Requires rays backend."));
  c.lightGridRayBatch = makeIntSpin(1, 65536, 16);

  c.lightGridUseRayLights = makeCheckBox(
    tr("Specific lights (rayLight)"),
    tr("Restrict ray baking to listed light indices (space-separated; emits "
       "rayLight<N> for each). Requires rays backend."));
  c.lightGridRayLights = new QLineEdit{};
  c.lightGridRayLights->setPlaceholderText(tr("e.g. 0 3 7"));

  c.lightGridRayBounceBc6h = makeCheckBox(
    tr("BC6H bounce format (rayBounceBC6H)"),
    tr("Store ray bounce data in BC6H format. Requires rays backend."));
  c.lightGridRayNoShortcut = makeCheckBox(
    tr("Disable bounce shortcut (rayNoShortcut)"),
    tr("Disable ray bounce shortcut optimization. Requires rays backend."));
  c.lightGridRayNoFilter = makeCheckBox(
    tr("Disable ray filtering (rayNoFilter)"),
    tr("Disable ray sample filtering. Requires rays backend."));
  c.lightGridRayNoSky = makeCheckBox(
    tr("Exclude sky (rayNoSky)"),
    tr("Exclude sky contribution during ray tracing. Requires rays backend."));
  c.lightGridNoLightSets = makeCheckBox(
    tr("Disable light sets (noLightSets)"),
    tr("Disable light-set pruning during ray baking. Requires rays backend."));
  c.lightGridRaySeeClosedPortals = makeCheckBox(
    tr("See closed portals (raySeeClosedPortals)"),
    tr("Allow rays to pass through closed area portals. Requires rays backend."));
  c.lightGridRayNearZero = makeCheckBox(
    tr("Include near-zero lights (rayNearZero)"),
    tr("Include near-zero light contributions in ray evaluation. Requires rays "
       "backend."));
  c.lightGridRayValid = makeCheckBox(
    tr("Validate ray probes (rayValid)"),
    tr("Validate ray-traced probe results. Requires rays backend."));

  auto* raysCheckGrid = new QGridLayout{};
  raysCheckGrid->setContentsMargins(0, 0, 0, 0);
  raysCheckGrid->setHorizontalSpacing(LayoutConstants::WideHMargin);
  raysCheckGrid->setVerticalSpacing(LayoutConstants::NarrowVMargin);
  const auto rayChecks = std::vector<QCheckBox*>{
    c.lightGridRayBounceBc6h,
    c.lightGridRayNoShortcut,
    c.lightGridRayNoFilter,
    c.lightGridRayNoSky,
    c.lightGridNoLightSets,
    c.lightGridRaySeeClosedPortals,
    c.lightGridRayNearZero,
    c.lightGridRayValid,
  };
  for (size_t i = 0; i < rayChecks.size(); ++i)
  {
    raysCheckGrid->addWidget(
      rayChecks[i], static_cast<int>(i / 2), static_cast<int>(i % 2));
  }

  auto* raysForm = new FormWithSectionsLayout{};
  raysForm->setContentsMargins(0, 0, 0, 0);
  raysForm->setVerticalSpacing(LayoutConstants::MediumVMargin);
  raysForm->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);
  raysForm->addSection(tr("Ray tracing options (rays backend)"));
  raysForm->addRow(c.lightGridUseRayFace, c.lightGridRayFace);
  raysForm->addRow(c.lightGridUseRayBackFaces, c.lightGridRayBackFaces);
  raysForm->addRow(c.lightGridUseRaySub, c.lightGridRaySub);
  raysForm->addRow(c.lightGridUseLightSetWindow, c.lightGridLightSetWindow);
  raysForm->addRow(c.lightGridUseRayBatch, c.lightGridRayBatch);
  raysForm->addRow(c.lightGridUseRayLights, c.lightGridRayLights);
  raysForm->addRow(raysCheckGrid);

  c.lightGridRaysGroup = new QWidget{};
  c.lightGridRaysGroup->setLayout(raysForm);

  c.lightGridExtraSwitches = new QLineEdit{};
  c.lightGridExtraSwitches->setObjectName("QuickCompileDialog_LightGridExtraSwitches");
  c.lightGridExtraSwitches->setPlaceholderText(
    tr("Additional bakeLightGrids switches"));
  c.lightGridExtraSwitches->setToolTip(
    tr("Raw switches appended to bakeLightGrids."));

  auto* lgForm = new FormWithSectionsLayout{};
  lgForm->setContentsMargins(0, 0, 0, 0);
  lgForm->setVerticalSpacing(LayoutConstants::MediumVMargin);
  lgForm->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);
  lgForm->addRow(c.lightGridUseBackend, c.lightGridBackend);
  lgForm->addRow(c.lightGridUseProjection, c.lightGridProjection);
  lgForm->addRow(c.lightGridUseLimit, c.lightGridLimit);
  lgForm->addRow(c.lightGridUseBounce, c.lightGridBounce);
  lgForm->addRow(c.lightGridUseBounceGain, c.lightGridBounceGain);
  lgForm->addRow(c.lightGridUseDirGain, c.lightGridDirGain);
  lgForm->addRow(
    c.lightGridUseGrid,
    makeInlineRow(
      {new QLabel{"X"},
       c.lightGridX,
       new QLabel{"Y"},
       c.lightGridY,
       new QLabel{"Z"},
       c.lightGridZ}));
  lgForm->addRow(c.lightGridUseThreads, c.lightGridThreads);
  lgForm->addRow(
    makeInlineRow(
      {c.lightGridExactHalf, c.lightGridFastReadback, c.lightGridExactStream}));
  lgForm->addRow(c.lightGridRaysGroup);
  lgForm->addRow(tr("Extra switches"), c.lightGridExtraSwitches);

  c.lightGridBody = new QWidget{};
  c.lightGridBody->setLayout(lgForm);

  // Environment probes
  c.envProbesEnabled = makeCheckBox(
    tr("Bake environment probes (bakeEnvironmentProbes)"),
    tr("Run bakeEnvironmentProbes in RBDoom3BFG with the map loaded."),
    "QuickCompileDialog_EnvProbesEnabled");

  c.envProbesUseThreads = makeCheckBox(
    tr("Worker threads (mt)"),
    tr("Set worker thread count for bakeEnvironmentProbes (default: all CPU cores)."),
    "QuickCompileDialog_EnvProbesUseThreads");
  c.envProbesThreads = makeIntSpin(1, 256, 1);
  c.envProbesThreads->setObjectName("QuickCompileDialog_EnvProbesThreads");

  c.envProbesNoBounce = makeCheckBox(
    tr("Skip bounce pass (noBounce)"),
    tr("Bake environment probes without the indirect bounce pass."),
    "QuickCompileDialog_EnvProbesNoBounce");

  c.envProbesExtraSwitches = new QLineEdit{};
  c.envProbesExtraSwitches->setObjectName("QuickCompileDialog_EnvProbesExtraSwitches");
  c.envProbesExtraSwitches->setPlaceholderText(
    tr("Additional bakeEnvironmentProbes switches"));
  c.envProbesExtraSwitches->setToolTip(
    tr("Raw switches appended to bakeEnvironmentProbes."));

  auto* envForm = new FormWithSectionsLayout{};
  envForm->setContentsMargins(0, 0, 0, 0);
  envForm->setVerticalSpacing(LayoutConstants::MediumVMargin);
  envForm->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);
  envForm->addRow(c.envProbesUseThreads, c.envProbesThreads);
  envForm->addRow(c.envProbesNoBounce);
  envForm->addRow(tr("Extra switches"), c.envProbesExtraSwitches);

  c.envProbesBody = new QWidget{};
  c.envProbesBody->setLayout(envForm);

  auto* outerLayout = new QVBoxLayout{};
  outerLayout->setContentsMargins(
    LayoutConstants::DialogOuterMargin,
    LayoutConstants::WideVMargin,
    LayoutConstants::DialogOuterMargin,
    LayoutConstants::WideVMargin);
  outerLayout->setSpacing(LayoutConstants::WideVMargin);
  outerLayout->addWidget(infoLabel);
  outerLayout->addWidget(c.lightGridEnabled);
  outerLayout->addWidget(c.lightGridBody);
  outerLayout->addWidget(new BorderLine{});
  outerLayout->addWidget(c.envProbesEnabled);
  outerLayout->addWidget(c.envProbesBody);
  outerLayout->addStretch(1);

  auto* content = new QWidget{};
  content->setLayout(outerLayout);
  return wrapInScrollArea(content);
}

QWidget* QuickCompileDialog::createLaunchTab()
{
  auto& c = *m_controls;

  c.launchEnabled = makeCheckBox(
    tr("Launch game after compile"),
    tr("Launch the game engine automatically once all enabled compile and bake steps "
       "succeed."),
    "QuickCompileDialog_LaunchEnabled");

  c.launchLoadMap = makeCheckBox(
    tr("Load map on launch"),
    tr("Pass +devmap (cheats / developer mode) or +map (normal mode) to load the map "
       "immediately on launch."),
    "QuickCompileDialog_LaunchLoadMap");
  c.launchMapCommand = new QComboBox{};
  c.launchMapCommand->setObjectName("QuickCompileDialog_LaunchMapCommand");
  c.launchMapCommand->addItem(
    tr("devmap (cheats / dev)"), static_cast<int>(mdl::LaunchMapCommand::DevMap));
  c.launchMapCommand->addItem(
    tr("map (normal)"), static_cast<int>(mdl::LaunchMapCommand::Map));

  c.launchTestExport = makeCheckBox(
    tr("Test export at camera (_test/<map> with info_player_start at camera)"),
    tr("Export to maps/_test/<map>.map, strip existing info_player_start entities, and "
       "insert one at the current 3D camera position."),
    "QuickCompileDialog_LaunchTestExport");

  c.launchInlineBakes = makeCheckBox(
    tr("Run lighting bakes inside the launched game"),
    tr("When checked, run bakeLightGrids and bakeEnvironmentProbes inside the launched "
       "session instead of a separate blocking +quit pass beforehand."),
    "QuickCompileDialog_LaunchInlineBakes");

  c.launchEngineProfile = new QComboBox{};
  c.launchEngineProfile->setObjectName("QuickCompileDialog_LaunchEngineProfile");
  c.launchEngineProfile->setToolTip(
    tr("Game engine profile providing the executable to launch."));

  c.launchConfigureEnginesButton = new QPushButton{tr("Configure engines...")};

  c.launchExtraSwitches = new QLineEdit{};
  c.launchExtraSwitches->setObjectName("QuickCompileDialog_LaunchExtraSwitches");
  c.launchExtraSwitches->setPlaceholderText(
    tr("Additional engine arguments (e.g. +set r_fullscreen 0)"));
  c.launchExtraSwitches->setToolTip(
    tr("Raw arguments appended to the game launch command line."));

  auto* bodyForm = new FormWithSectionsLayout{};
  bodyForm->setContentsMargins(0, 0, 0, 0);
  bodyForm->setVerticalSpacing(LayoutConstants::MediumVMargin);
  bodyForm->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);

  bodyForm->addRow(c.launchLoadMap, c.launchMapCommand);
  bodyForm->addRow(c.launchTestExport);
  bodyForm->addRow(c.launchInlineBakes);
  bodyForm->addSection(tr("Engine"));
  bodyForm->addRow(
    tr("Engine profile"),
    makeInlineRow({c.launchEngineProfile, c.launchConfigureEnginesButton}, 0));
  auto* profileParamsNote = new QLabel{
    tr("The profile's own parameters are not used here: the line is built from this "
       "window. Add what you need under Extra switches.")};
  profileParamsNote->setObjectName("QuickCompileDialog_LaunchProfileParamsNote");
  profileParamsNote->setWordWrap(true);
  setInfoStyle(profileParamsNote);
  bodyForm->addRow(QString{}, profileParamsNote);
  bodyForm->addSection(tr("Extra switches"));
  bodyForm->addRow(tr("Extra switches"), c.launchExtraSwitches);

  c.launchBody = new QWidget{};
  c.launchBody->setLayout(bodyForm);

  auto* outerLayout = new QVBoxLayout{};
  outerLayout->setContentsMargins(
    LayoutConstants::DialogOuterMargin,
    LayoutConstants::WideVMargin,
    LayoutConstants::DialogOuterMargin,
    LayoutConstants::WideVMargin);
  outerLayout->setSpacing(LayoutConstants::WideVMargin);
  outerLayout->addWidget(c.launchEnabled);
  outerLayout->addWidget(c.launchBody);
  outerLayout->addStretch(1);

  auto* content = new QWidget{};
  content->setLayout(outerLayout);
  return wrapInScrollArea(content);
}

void QuickCompileDialog::connectControls()
{
  auto& c = *m_controls;

  const auto onEdited = [this](const auto& mutate) {
    if (m_updatingControls)
    {
      return;
    }
    mutate(m_config);
    updateEnabledStates();
    updateWarningBanner();
    updateRunButtons();
    saveConfig();
  };

  const auto onSpinEdited = [this](const auto& mutate) {
    if (m_updatingControls)
    {
      return;
    }
    mutate(m_config);
    updateEnabledStates();
    updateWarningBanner();
    updateRunButtons();
    m_spinSaveTimer->start();
  };

  const auto bindCheck = [&](QCheckBox* box, auto fieldPtr) {
    connect(box, &QCheckBox::toggled, this, [onEdited, fieldPtr](const bool checked) {
      onEdited([&](mdl::QuickCompileConfig& cfg) { fieldPtr(cfg) = checked; });
    });
  };
  const auto bindIntSpin = [&](QSpinBox* spin, auto fieldPtr) {
    connect(spin, &QSpinBox::valueChanged, this, [onSpinEdited, fieldPtr](const int value) {
      onSpinEdited([&](mdl::QuickCompileConfig& cfg) { fieldPtr(cfg) = value; });
    });
    connect(spin, &QAbstractSpinBox::editingFinished, this, [onEdited, spin, fieldPtr]() {
      onEdited([&](mdl::QuickCompileConfig& cfg) { fieldPtr(cfg) = spin->value(); });
    });
  };
  const auto bindDoubleSpin = [&](QDoubleSpinBox* spin, auto fieldPtr) {
    connect(
      spin,
      &QDoubleSpinBox::valueChanged,
      this,
      [onSpinEdited, fieldPtr](const double value) {
        onSpinEdited([&](mdl::QuickCompileConfig& cfg) { fieldPtr(cfg) = value; });
      });
    connect(spin, &QAbstractSpinBox::editingFinished, this, [onEdited, spin, fieldPtr]() {
      onEdited([&](mdl::QuickCompileConfig& cfg) { fieldPtr(cfg) = spin->value(); });
    });
  };
  const auto bindLineEdit = [&](QLineEdit* edit, auto fieldPtr) {
    connect(edit, &QLineEdit::editingFinished, this, [onEdited, edit, fieldPtr]() {
      onEdited(
        [&](mdl::QuickCompileConfig& cfg) { fieldPtr(cfg) = edit->text().toStdString(); });
    });
  };
  const auto bindIntCombo = [&](QComboBox* combo, auto setter) {
    connect(
      combo,
      &QComboBox::currentIndexChanged,
      this,
      [onEdited, combo, setter](const int index) {
        if (index >= 0)
        {
          const auto data = combo->itemData(index).toInt();
          onEdited([&](mdl::QuickCompileConfig& cfg) { setter(cfg, data); });
        }
      });
  };

  // Map compile
  bindCheck(c.dmapEnabled, [](auto& cfg) -> bool& { return cfg.dmap.enabled; });
  bindIntCombo(c.dmapRunner, [](auto& cfg, const int v) {
    cfg.dmap.runner = static_cast<mdl::DmapRunner>(v);
  });
  bindCheck(
    c.dmapUseLightCarve, [](auto& cfg) -> bool& { return cfg.dmap.useLightCarveMode; });
  bindIntCombo(c.dmapLightCarveMode, [](auto& cfg, const int v) {
    cfg.dmap.lightCarveMode = static_cast<mdl::DmapLightCarveMode>(v);
  });
  bindCheck(c.dmapUseAasMode, [](auto& cfg) -> bool& { return cfg.dmap.useAasMode; });
  bindIntCombo(c.dmapAasMode, [](auto& cfg, const int v) {
    cfg.dmap.aasMode = static_cast<mdl::DmapAasMode>(v);
  });
  bindLineEdit(
    c.dmapAasTypes, [](auto& cfg) -> std::string& { return cfg.dmap.aasTypes; });
  bindCheck(
    c.dmapUseAcousticMode, [](auto& cfg) -> bool& { return cfg.dmap.useAcousticMode; });
  bindIntCombo(c.dmapAcousticMode, [](auto& cfg, const int v) {
    cfg.dmap.acousticMode = static_cast<mdl::DmapAcousticMode>(v);
  });
  bindCheck(
    c.dmapUseBlockSize, [](auto& cfg) -> bool& { return cfg.dmap.useBlockSize; });
  bindIntSpin(c.dmapBlockSizeX, [](auto& cfg) -> int& { return cfg.dmap.blockSizeX; });
  bindIntSpin(c.dmapBlockSizeY, [](auto& cfg) -> int& { return cfg.dmap.blockSizeY; });
  bindIntSpin(c.dmapBlockSizeZ, [](auto& cfg) -> int& { return cfg.dmap.blockSizeZ; });
  bindCheck(
    c.dmapUseChunkGrid, [](auto& cfg) -> bool& { return cfg.dmap.useChunkGrid; });
  bindIntCombo(c.dmapChunkGrid, [](auto& cfg, const int v) { cfg.dmap.chunkGrid = v; });
  bindCheck(
    c.dmapUseMaxSurfaceVerts,
    [](auto& cfg) -> bool& { return cfg.dmap.useMaxSurfaceVerts; });
  bindIntSpin(
    c.dmapMaxSurfaceVerts, [](auto& cfg) -> int& { return cfg.dmap.maxSurfaceVerts; });
  bindCheck(c.dmapNoMerge, [](auto& cfg) -> bool& { return cfg.dmap.noMerge; });
  bindCheck(c.dmapNoFlood, [](auto& cfg) -> bool& { return cfg.dmap.noFlood; });
  bindCheck(c.dmapNoOpt, [](auto& cfg) -> bool& { return cfg.dmap.noOpt; });
  bindCheck(c.dmapNoCurves, [](auto& cfg) -> bool& { return cfg.dmap.noCurves; });
  bindCheck(c.dmapNoModels, [](auto& cfg) -> bool& { return cfg.dmap.noModels; });
  bindCheck(c.dmapNoClipSides, [](auto& cfg) -> bool& { return cfg.dmap.noClipSides; });
  bindCheck(c.dmapNoCarve, [](auto& cfg) -> bool& { return cfg.dmap.noCarve; });
  bindCheck(c.dmapNoTjunc, [](auto& cfg) -> bool& { return cfg.dmap.noTjunc; });
  bindCheck(c.dmapNoCm, [](auto& cfg) -> bool& { return cfg.dmap.noCm; });
  bindCheck(c.dmapAltSplit, [](auto& cfg) -> bool& { return cfg.dmap.altSplit; });
  bindCheck(c.dmapGlView, [](auto& cfg) -> bool& { return cfg.dmap.glView; });
  bindCheck(c.dmapObj, [](auto& cfg) -> bool& { return cfg.dmap.obj; });
  bindCheck(c.dmapAsciiTree, [](auto& cfg) -> bool& { return cfg.dmap.asciiTree; });
  bindCheck(c.dmapVerbose, [](auto& cfg) -> bool& { return cfg.dmap.verbose; });
  bindCheck(
    c.dmapVerboseEntities, [](auto& cfg) -> bool& { return cfg.dmap.verboseEntities; });
  bindCheck(c.dmapDraw, [](auto& cfg) -> bool& { return cfg.dmap.draw; });
  bindCheck(c.dmapPhaseTimes, [](auto& cfg) -> bool& { return cfg.dmap.phaseTimes; });
  bindCheck(
    c.dmapAcousticVerbose, [](auto& cfg) -> bool& { return cfg.dmap.acousticVerbose; });
  bindCheck(
    c.dmapAcousticDump, [](auto& cfg) -> bool& { return cfg.dmap.acousticDump; });
  bindLineEdit(
    c.dmapExtraSwitches,
    [](auto& cfg) -> std::string& { return cfg.dmap.extraSwitches; });

  // AAS
  bindCheck(c.aasEnabled, [](auto& cfg) -> bool& { return cfg.aas.enabled; });
  bindIntCombo(c.aasCommand, [](auto& cfg, const int v) {
    cfg.aas.command = static_cast<mdl::AasCommand>(v);
  });
  bindCheck(c.aasUseTypeFilter, [](auto& cfg) -> bool& { return cfg.aas.useTypeFilter; });
  bindIntCombo(c.aasTypeFilterMode, [](auto& cfg, const int v) {
    cfg.aas.typeFilterMode = static_cast<mdl::AasTypeFilterMode>(v);
  });
  bindLineEdit(c.aasTypes, [](auto& cfg) -> std::string& { return cfg.aas.aasTypes; });
  bindCheck(c.aasRouterBake, [](auto& cfg) -> bool& { return cfg.aas.routerBake; });
  bindCheck(c.aasUsePatches, [](auto& cfg) -> bool& { return cfg.aas.usePatches; });
  bindCheck(c.aasWriteBrushMap, [](auto& cfg) -> bool& { return cfg.aas.writeBrushMap; });
  bindCheck(c.aasPlayerFlood, [](auto& cfg) -> bool& { return cfg.aas.playerFlood; });
  bindCheck(c.aasNoOptimize, [](auto& cfg) -> bool& { return cfg.aas.noOptimize; });
  bindLineEdit(
    c.aasExtraSwitches, [](auto& cfg) -> std::string& { return cfg.aas.extraSwitches; });

  // Acoustics
  bindCheck(c.acousticsEnabled, [](auto& cfg) -> bool& { return cfg.acoustics.enabled; });
  bindCheck(c.acousticsFast, [](auto& cfg) -> bool& { return cfg.acoustics.fast; });

  // Light grids
  bindCheck(c.lightGridEnabled, [](auto& cfg) -> bool& { return cfg.lightGrid.enabled; });
  bindCheck(
    c.lightGridUseBackend, [](auto& cfg) -> bool& { return cfg.lightGrid.useBackend; });
  bindIntCombo(c.lightGridBackend, [](auto& cfg, const int v) {
    cfg.lightGrid.backend = static_cast<mdl::LightGridBackend>(v);
  });
  bindCheck(
    c.lightGridUseProjection,
    [](auto& cfg) -> bool& { return cfg.lightGrid.useProjection; });
  bindIntCombo(c.lightGridProjection, [](auto& cfg, const int v) {
    cfg.lightGrid.projection = static_cast<mdl::LightGridProjection>(v);
  });
  bindCheck(
    c.lightGridUseLimit, [](auto& cfg) -> bool& { return cfg.lightGrid.useLimit; });
  bindIntSpin(c.lightGridLimit, [](auto& cfg) -> int& { return cfg.lightGrid.limit; });
  bindCheck(
    c.lightGridUseBounce, [](auto& cfg) -> bool& { return cfg.lightGrid.useBounce; });
  bindIntSpin(c.lightGridBounce, [](auto& cfg) -> int& { return cfg.lightGrid.bounce; });
  bindCheck(
    c.lightGridUseBounceGain,
    [](auto& cfg) -> bool& { return cfg.lightGrid.useBounceGain; });
  bindDoubleSpin(
    c.lightGridBounceGain, [](auto& cfg) -> double& { return cfg.lightGrid.bounceGain; });
  bindCheck(
    c.lightGridUseDirGain, [](auto& cfg) -> bool& { return cfg.lightGrid.useDirGain; });
  bindDoubleSpin(
    c.lightGridDirGain, [](auto& cfg) -> double& { return cfg.lightGrid.dirGain; });
  bindCheck(c.lightGridUseGrid, [](auto& cfg) -> bool& { return cfg.lightGrid.useGrid; });
  bindIntSpin(c.lightGridX, [](auto& cfg) -> int& { return cfg.lightGrid.gridX; });
  bindIntSpin(c.lightGridY, [](auto& cfg) -> int& { return cfg.lightGrid.gridY; });
  bindIntSpin(c.lightGridZ, [](auto& cfg) -> int& { return cfg.lightGrid.gridZ; });
  bindCheck(
    c.lightGridUseThreads, [](auto& cfg) -> bool& { return cfg.lightGrid.useThreads; });
  bindIntSpin(
    c.lightGridThreads, [](auto& cfg) -> int& { return cfg.lightGrid.threads; });
  bindCheck(
    c.lightGridExactHalf, [](auto& cfg) -> bool& { return cfg.lightGrid.exactHalf; });
  bindCheck(
    c.lightGridFastReadback,
    [](auto& cfg) -> bool& { return cfg.lightGrid.fastReadback; });
  bindCheck(
    c.lightGridExactStream, [](auto& cfg) -> bool& { return cfg.lightGrid.exactStream; });

  bindCheck(
    c.lightGridUseRayFace, [](auto& cfg) -> bool& { return cfg.lightGrid.useRayFace; });
  bindIntCombo(
    c.lightGridRayFace, [](auto& cfg, const int v) { cfg.lightGrid.rayFace = v; });
  bindCheck(
    c.lightGridUseRayBackFaces,
    [](auto& cfg) -> bool& { return cfg.lightGrid.useRayBackFaces; });
  bindIntCombo(c.lightGridRayBackFaces, [](auto& cfg, const int v) {
    cfg.lightGrid.rayBackFaces = static_cast<mdl::LightGridRayBackFaces>(v);
  });
  bindCheck(
    c.lightGridUseRaySub, [](auto& cfg) -> bool& { return cfg.lightGrid.useRaySub; });
  bindIntSpin(c.lightGridRaySub, [](auto& cfg) -> int& { return cfg.lightGrid.raySub; });
  bindCheck(
    c.lightGridUseLightSetWindow,
    [](auto& cfg) -> bool& { return cfg.lightGrid.useLightSetWindow; });
  bindDoubleSpin(
    c.lightGridLightSetWindow,
    [](auto& cfg) -> double& { return cfg.lightGrid.lightSetWindow; });
  bindCheck(
    c.lightGridUseRayBatch, [](auto& cfg) -> bool& { return cfg.lightGrid.useRayBatch; });
  bindIntSpin(
    c.lightGridRayBatch, [](auto& cfg) -> int& { return cfg.lightGrid.rayBatch; });
  bindCheck(
    c.lightGridUseRayLights,
    [](auto& cfg) -> bool& { return cfg.lightGrid.useRayLights; });
  bindLineEdit(
    c.lightGridRayLights,
    [](auto& cfg) -> std::string& { return cfg.lightGrid.rayLights; });
  bindCheck(
    c.lightGridRayBounceBc6h,
    [](auto& cfg) -> bool& { return cfg.lightGrid.rayBounceBc6h; });
  bindCheck(
    c.lightGridRayNoShortcut,
    [](auto& cfg) -> bool& { return cfg.lightGrid.rayNoShortcut; });
  bindCheck(
    c.lightGridRayNoFilter,
    [](auto& cfg) -> bool& { return cfg.lightGrid.rayNoFilter; });
  bindCheck(
    c.lightGridRayNoSky, [](auto& cfg) -> bool& { return cfg.lightGrid.rayNoSky; });
  bindCheck(
    c.lightGridNoLightSets, [](auto& cfg) -> bool& { return cfg.lightGrid.noLightSets; });
  bindCheck(
    c.lightGridRaySeeClosedPortals,
    [](auto& cfg) -> bool& { return cfg.lightGrid.raySeeClosedPortals; });
  bindCheck(
    c.lightGridRayNearZero, [](auto& cfg) -> bool& { return cfg.lightGrid.rayNearZero; });
  bindCheck(
    c.lightGridRayValid, [](auto& cfg) -> bool& { return cfg.lightGrid.rayValid; });
  bindLineEdit(
    c.lightGridExtraSwitches,
    [](auto& cfg) -> std::string& { return cfg.lightGrid.extraSwitches; });

  // Environment probes
  bindCheck(c.envProbesEnabled, [](auto& cfg) -> bool& { return cfg.envProbes.enabled; });
  bindCheck(
    c.envProbesUseThreads, [](auto& cfg) -> bool& { return cfg.envProbes.useThreads; });
  bindIntSpin(
    c.envProbesThreads, [](auto& cfg) -> int& { return cfg.envProbes.threads; });
  bindCheck(
    c.envProbesNoBounce, [](auto& cfg) -> bool& { return cfg.envProbes.noBounce; });
  bindLineEdit(
    c.envProbesExtraSwitches,
    [](auto& cfg) -> std::string& { return cfg.envProbes.extraSwitches; });

  // Launch
  bindCheck(c.launchEnabled, [](auto& cfg) -> bool& { return cfg.launch.enabled; });
  bindCheck(c.launchLoadMap, [](auto& cfg) -> bool& { return cfg.launch.loadMap; });
  bindIntCombo(c.launchMapCommand, [](auto& cfg, const int v) {
    cfg.launch.mapCommand = static_cast<mdl::LaunchMapCommand>(v);
  });
  bindCheck(
    c.launchTestExport, [](auto& cfg) -> bool& { return cfg.launch.testExportAtCamera; });
  bindCheck(
    c.launchInlineBakes,
    [](auto& cfg) -> bool& { return cfg.launch.runLightingBakesInLaunchSession; });
  connect(
    c.launchEngineProfile,
    &QComboBox::currentIndexChanged,
    this,
    [this, onEdited](const int index) {
      if (index >= 0)
      {
        const auto profileId =
          m_controls->launchEngineProfile->itemData(index).toString().toStdString();
        onEdited([&](mdl::QuickCompileConfig& cfg) {
          cfg.launch.engineProfileId = profileId;
        });
      }
    });
  bindLineEdit(
    c.launchExtraSwitches,
    [](auto& cfg) -> std::string& { return cfg.launch.extraSwitches; });

  connect(c.launchConfigureEnginesButton, &QPushButton::clicked, this, [this]() {
    auto dialog = GameEngineDialog{
      m_appController, m_document.map().gameInfo(), m_document.logger(), this};
    dialog.exec();
    updateEngineProfileCombo();
    updateWarningBanner();
  });

  // Warning banner actions
  connect(c.useInEngineButton, &QPushButton::clicked, this, [this]() {
    if (m_config.dmap.enabled && m_config.dmap.runner == mdl::DmapRunner::Rbdmap)
    {
      m_config.dmap.runner = mdl::DmapRunner::InEngine;
    }
    if (m_config.aas.enabled && m_config.aas.command == mdl::AasCommand::RunAasRbdmap)
    {
      m_config.aas.command = mdl::AasCommand::RunAasInEngine;
    }
    syncControlsFromConfig();
    saveConfig();
  });

  connect(c.fixAcousticsButton, &QPushButton::clicked, this, [this]() {
    m_config.dmap.useAcousticMode = true;
    m_config.dmap.acousticMode = mdl::DmapAcousticMode::NoAcousticBake;
    syncControlsFromConfig();
    saveConfig();
  });

  connect(c.openPreferencesButton, &QPushButton::clicked, this, [this]() {
    m_appController.showPreferences();
    updateEngineProfileCombo();
    updateWarningBanner();
  });

  // Run / Stop / Close
  connect(
    &m_run,
    &CompilationRun::compilationStarted,
    this,
    &QuickCompileDialog::compilationStarted);
  connect(
    &m_run,
    &CompilationRun::compilationEnded,
    this,
    &QuickCompileDialog::compilationEnded);

  connect(c.runButton, &QPushButton::clicked, this, [this]() {
    startCompileAndLaunch(true);
  });
  connect(c.stopButton, &QPushButton::clicked, this, [this]() { stopCompilation(); });
  connect(c.closeButton, &QPushButton::clicked, this, &QuickCompileDialog::close);
}

void QuickCompileDialog::connectObservers()
{
  auto& prefs = PreferenceManager::instance();
  m_notifierConnection += prefs.preferenceDidChangeNotifier.connect(
    [this](const std::filesystem::path& prefPath) {
      const auto& gameInfo = m_document.map().gameInfo();
      const auto isRelevant =
        prefPath == gameInfo.gamePathPreference.path
        || std::ranges::any_of(
          gameInfo.gameConfig.compilationTools,
          [&](const auto& tool) { return prefPath == tool.pathPreference.path; });
      if (isRelevant)
      {
        updateWarningBanner();
        updateRunButtons();
      }
    });

  auto& gameManager = m_appController.gameManager();
  m_notifierConnection +=
    gameManager.gameEngineConfigDidChangeNotifier.connect([this](const mdl::GameInfo& info) {
      if (info.gameConfig.name == m_document.map().gameInfo().gameConfig.name)
      {
        updateEngineProfileCombo();
        updateWarningBanner();
      }
    });

  m_notifierConnection += gameManager.quickCompileConfigDidChangeNotifier.connect(
    [this](const mdl::GameInfo& info) {
      if (
        !m_committing
        && info.gameConfig.name == m_document.map().gameInfo().gameConfig.name)
      {
        m_spinSaveTimer->stop();
        m_config = info.quickCompileConfig;
        syncControlsFromConfig();
      }
    });
}

void QuickCompileDialog::loadFromGameInfo()
{
  m_spinSaveTimer->stop();
  const auto& mapGameInfo = m_document.map().gameInfo();
  m_loadedGameName = mapGameInfo.gameConfig.name;
  if (
    const auto* managedInfo =
      m_appController.gameManager().gameInfo(mapGameInfo.gameConfig.name))
  {
    m_config = managedInfo->quickCompileConfig;
  }
  else
  {
    m_config = mapGameInfo.quickCompileConfig;
  }
  syncControlsFromConfig();
}

void QuickCompileDialog::syncControlsFromConfig()
{
  m_updatingControls = true;
  auto& c = *m_controls;

  // Map compile
  c.dmapEnabled->setChecked(m_config.dmap.enabled);
  selectComboData(c.dmapRunner, static_cast<int>(m_config.dmap.runner));
  c.dmapUseLightCarve->setChecked(m_config.dmap.useLightCarveMode);
  selectComboData(c.dmapLightCarveMode, static_cast<int>(m_config.dmap.lightCarveMode));
  c.dmapUseAasMode->setChecked(m_config.dmap.useAasMode);
  selectComboData(c.dmapAasMode, static_cast<int>(m_config.dmap.aasMode));
  c.dmapAasTypes->setText(QString::fromStdString(m_config.dmap.aasTypes));
  c.dmapUseAcousticMode->setChecked(m_config.dmap.useAcousticMode);
  selectComboData(c.dmapAcousticMode, static_cast<int>(m_config.dmap.acousticMode));
  c.dmapUseBlockSize->setChecked(m_config.dmap.useBlockSize);
  c.dmapBlockSizeX->setValue(m_config.dmap.blockSizeX);
  c.dmapBlockSizeY->setValue(m_config.dmap.blockSizeY);
  c.dmapBlockSizeZ->setValue(m_config.dmap.blockSizeZ);
  c.dmapUseChunkGrid->setChecked(m_config.dmap.useChunkGrid);
  if (!selectComboData(c.dmapChunkGrid, m_config.dmap.chunkGrid))
  {
    selectComboData(c.dmapChunkGrid, 512);
  }
  c.dmapUseMaxSurfaceVerts->setChecked(m_config.dmap.useMaxSurfaceVerts);
  c.dmapMaxSurfaceVerts->setValue(m_config.dmap.maxSurfaceVerts);
  c.dmapNoMerge->setChecked(m_config.dmap.noMerge);
  c.dmapNoFlood->setChecked(m_config.dmap.noFlood);
  c.dmapNoOpt->setChecked(m_config.dmap.noOpt);
  c.dmapNoCurves->setChecked(m_config.dmap.noCurves);
  c.dmapNoModels->setChecked(m_config.dmap.noModels);
  c.dmapNoClipSides->setChecked(m_config.dmap.noClipSides);
  c.dmapNoCarve->setChecked(m_config.dmap.noCarve);
  c.dmapNoTjunc->setChecked(m_config.dmap.noTjunc);
  c.dmapNoCm->setChecked(m_config.dmap.noCm);
  c.dmapAltSplit->setChecked(m_config.dmap.altSplit);
  c.dmapGlView->setChecked(m_config.dmap.glView);
  c.dmapObj->setChecked(m_config.dmap.obj);
  c.dmapAsciiTree->setChecked(m_config.dmap.asciiTree);
  c.dmapVerbose->setChecked(m_config.dmap.verbose);
  c.dmapVerboseEntities->setChecked(m_config.dmap.verboseEntities);
  c.dmapDraw->setChecked(m_config.dmap.draw);
  c.dmapPhaseTimes->setChecked(m_config.dmap.phaseTimes);
  c.dmapAcousticVerbose->setChecked(m_config.dmap.acousticVerbose);
  c.dmapAcousticDump->setChecked(m_config.dmap.acousticDump);
  c.dmapExtraSwitches->setText(QString::fromStdString(m_config.dmap.extraSwitches));

  // AAS
  c.aasEnabled->setChecked(m_config.aas.enabled);
  selectComboData(c.aasCommand, static_cast<int>(m_config.aas.command));
  c.aasUseTypeFilter->setChecked(m_config.aas.useTypeFilter);
  selectComboData(c.aasTypeFilterMode, static_cast<int>(m_config.aas.typeFilterMode));
  c.aasTypes->setText(QString::fromStdString(m_config.aas.aasTypes));
  c.aasRouterBake->setChecked(m_config.aas.routerBake);
  c.aasUsePatches->setChecked(m_config.aas.usePatches);
  c.aasWriteBrushMap->setChecked(m_config.aas.writeBrushMap);
  c.aasPlayerFlood->setChecked(m_config.aas.playerFlood);
  c.aasNoOptimize->setChecked(m_config.aas.noOptimize);
  c.aasExtraSwitches->setText(QString::fromStdString(m_config.aas.extraSwitches));

  // Acoustics
  c.acousticsEnabled->setChecked(m_config.acoustics.enabled);
  c.acousticsFast->setChecked(m_config.acoustics.fast);

  // Light grids
  c.lightGridEnabled->setChecked(m_config.lightGrid.enabled);
  c.lightGridUseBackend->setChecked(m_config.lightGrid.useBackend);
  selectComboData(c.lightGridBackend, static_cast<int>(m_config.lightGrid.backend));
  c.lightGridUseProjection->setChecked(m_config.lightGrid.useProjection);
  selectComboData(
    c.lightGridProjection, static_cast<int>(m_config.lightGrid.projection));
  c.lightGridUseLimit->setChecked(m_config.lightGrid.useLimit);
  c.lightGridLimit->setValue(m_config.lightGrid.limit);
  c.lightGridUseBounce->setChecked(m_config.lightGrid.useBounce);
  c.lightGridBounce->setValue(m_config.lightGrid.bounce);
  c.lightGridUseBounceGain->setChecked(m_config.lightGrid.useBounceGain);
  c.lightGridBounceGain->setValue(m_config.lightGrid.bounceGain);
  c.lightGridUseDirGain->setChecked(m_config.lightGrid.useDirGain);
  c.lightGridDirGain->setValue(m_config.lightGrid.dirGain);
  c.lightGridUseGrid->setChecked(m_config.lightGrid.useGrid);
  c.lightGridX->setValue(m_config.lightGrid.gridX);
  c.lightGridY->setValue(m_config.lightGrid.gridY);
  c.lightGridZ->setValue(m_config.lightGrid.gridZ);
  c.lightGridUseThreads->setChecked(m_config.lightGrid.useThreads);
  c.lightGridThreads->setValue(m_config.lightGrid.threads);
  c.lightGridExactHalf->setChecked(m_config.lightGrid.exactHalf);
  c.lightGridFastReadback->setChecked(m_config.lightGrid.fastReadback);
  c.lightGridExactStream->setChecked(m_config.lightGrid.exactStream);

  c.lightGridUseRayFace->setChecked(m_config.lightGrid.useRayFace);
  if (!selectComboData(c.lightGridRayFace, m_config.lightGrid.rayFace))
  {
    selectComboData(c.lightGridRayFace, 64);
  }
  c.lightGridUseRayBackFaces->setChecked(m_config.lightGrid.useRayBackFaces);
  selectComboData(
    c.lightGridRayBackFaces, static_cast<int>(m_config.lightGrid.rayBackFaces));
  c.lightGridUseRaySub->setChecked(m_config.lightGrid.useRaySub);
  c.lightGridRaySub->setValue(m_config.lightGrid.raySub);
  c.lightGridUseLightSetWindow->setChecked(m_config.lightGrid.useLightSetWindow);
  c.lightGridLightSetWindow->setValue(m_config.lightGrid.lightSetWindow);
  c.lightGridUseRayBatch->setChecked(m_config.lightGrid.useRayBatch);
  c.lightGridRayBatch->setValue(m_config.lightGrid.rayBatch);
  c.lightGridUseRayLights->setChecked(m_config.lightGrid.useRayLights);
  c.lightGridRayLights->setText(QString::fromStdString(m_config.lightGrid.rayLights));
  c.lightGridRayBounceBc6h->setChecked(m_config.lightGrid.rayBounceBc6h);
  c.lightGridRayNoShortcut->setChecked(m_config.lightGrid.rayNoShortcut);
  c.lightGridRayNoFilter->setChecked(m_config.lightGrid.rayNoFilter);
  c.lightGridRayNoSky->setChecked(m_config.lightGrid.rayNoSky);
  c.lightGridNoLightSets->setChecked(m_config.lightGrid.noLightSets);
  c.lightGridRaySeeClosedPortals->setChecked(m_config.lightGrid.raySeeClosedPortals);
  c.lightGridRayNearZero->setChecked(m_config.lightGrid.rayNearZero);
  c.lightGridRayValid->setChecked(m_config.lightGrid.rayValid);
  c.lightGridExtraSwitches->setText(
    QString::fromStdString(m_config.lightGrid.extraSwitches));

  // Environment probes
  c.envProbesEnabled->setChecked(m_config.envProbes.enabled);
  c.envProbesUseThreads->setChecked(m_config.envProbes.useThreads);
  c.envProbesThreads->setValue(m_config.envProbes.threads);
  c.envProbesNoBounce->setChecked(m_config.envProbes.noBounce);
  c.envProbesExtraSwitches->setText(
    QString::fromStdString(m_config.envProbes.extraSwitches));

  // Launch
  c.launchEnabled->setChecked(m_config.launch.enabled);
  c.launchLoadMap->setChecked(m_config.launch.loadMap);
  selectComboData(c.launchMapCommand, static_cast<int>(m_config.launch.mapCommand));
  c.launchTestExport->setChecked(m_config.launch.testExportAtCamera);
  c.launchInlineBakes->setChecked(m_config.launch.runLightingBakesInLaunchSession);
  c.launchExtraSwitches->setText(QString::fromStdString(m_config.launch.extraSwitches));

  updateEngineProfileCombo();
  m_updatingControls = false;

  updateEnabledStates();
  updateWarningBanner();
  updateRunButtons();
}

void QuickCompileDialog::updateEngineProfileCombo()
{
  const auto prevUpdating = m_updatingControls;
  m_updatingControls = true;

  auto* combo = m_controls->launchEngineProfile;
  combo->clear();

  const auto& profiles = m_document.map().gameInfo().gameEngineConfig.profiles;
  combo->addItem(tr("(Automatic)"), QString{});
  for (const auto& profile : profiles)
  {
    const auto label = profile.path.empty()
                         ? tr("%1 (path not set)").arg(QString::fromStdString(profile.name))
                         : QString::fromStdString(profile.name);
    combo->addItem(label, QString::fromStdString(profile.id));
  }

  const auto targetId = QString::fromStdString(m_config.launch.engineProfileId);
  const auto idx = combo->findData(targetId);
  combo->setCurrentIndex(idx >= 0 ? idx : 0);

  m_updatingControls = prevUpdating;
}

void QuickCompileDialog::updateEnabledStates()
{
  auto& c = *m_controls;

  // Map compile
  c.dmapBody->setEnabled(m_config.dmap.enabled);
  c.dmapLightCarveMode->setEnabled(m_config.dmap.useLightCarveMode);
  const auto aasOverriddenByTab = m_config.aas.enabled;
  c.dmapUseAasMode->setEnabled(!aasOverriddenByTab);
  c.dmapAasMode->setEnabled(!aasOverriddenByTab && m_config.dmap.useAasMode);
  c.dmapAasTypes->setEnabled(
    !aasOverriddenByTab && m_config.dmap.useAasMode
    && m_config.dmap.aasMode == mdl::DmapAasMode::AasTypes);
  c.dmapAasOverrideHint->setVisible(aasOverriddenByTab);
  c.dmapAcousticMode->setEnabled(m_config.dmap.useAcousticMode);
  c.dmapAcousticOverrideHint->setVisible(
    m_config.acoustics.enabled && !m_config.dmap.useAcousticMode);
  c.dmapBlockSizeX->setEnabled(m_config.dmap.useBlockSize);
  c.dmapBlockSizeY->setEnabled(m_config.dmap.useBlockSize);
  c.dmapBlockSizeZ->setEnabled(m_config.dmap.useBlockSize);
  c.dmapChunkGrid->setEnabled(m_config.dmap.useChunkGrid);
  c.dmapMaxSurfaceVerts->setEnabled(m_config.dmap.useMaxSurfaceVerts);

  // AAS
  c.aasBody->setEnabled(m_config.aas.enabled);
  const auto isRunAas = m_config.aas.command == mdl::AasCommand::RunAasRbdmap
                        || m_config.aas.command == mdl::AasCommand::RunAasInEngine;
  const auto isRouterMap = m_config.aas.command == mdl::AasCommand::RouterMapRbdmap;
  c.aasUseTypeFilter->setEnabled(isRunAas);
  c.aasTypeFilterMode->setEnabled(isRunAas && m_config.aas.useTypeFilter);
  c.aasTypes->setEnabled(isRunAas && m_config.aas.useTypeFilter);
  c.aasUsePatches->setEnabled(!isRouterMap);
  c.aasWriteBrushMap->setEnabled(!isRouterMap);
  c.aasPlayerFlood->setEnabled(!isRouterMap);
  c.aasNoOptimize->setEnabled(!isRouterMap);
  c.aasExtraSwitches->setEnabled(!isRouterMap);
  c.aasExtraSwitches->setToolTip(
    isRouterMap
      ? tr("Disabled for routerMap: rbdmap reads the word immediately after routerMap as "
           "the map name and accepts no extra switches.")
      : tr("Raw switches appended to the AAS command before the map name."));

  // Acoustics
  c.acousticsBody->setEnabled(m_config.acoustics.enabled);

  // Light grids
  c.lightGridBody->setEnabled(m_config.lightGrid.enabled);
  c.lightGridBackend->setEnabled(m_config.lightGrid.useBackend);
  c.lightGridProjection->setEnabled(m_config.lightGrid.useProjection);
  c.lightGridLimit->setEnabled(m_config.lightGrid.useLimit);
  c.lightGridBounce->setEnabled(m_config.lightGrid.useBounce);
  c.lightGridBounceGain->setEnabled(m_config.lightGrid.useBounceGain);
  c.lightGridDirGain->setEnabled(m_config.lightGrid.useDirGain);
  c.lightGridX->setEnabled(m_config.lightGrid.useGrid);
  c.lightGridY->setEnabled(m_config.lightGrid.useGrid);
  c.lightGridZ->setEnabled(m_config.lightGrid.useGrid);
  c.lightGridThreads->setEnabled(m_config.lightGrid.useThreads);

  const auto raysActive =
    m_config.lightGrid.useBackend && m_config.lightGrid.backend == mdl::LightGridBackend::Rays;
  c.lightGridRaysGroup->setEnabled(raysActive);
  c.lightGridRayFace->setEnabled(raysActive && m_config.lightGrid.useRayFace);
  c.lightGridRayBackFaces->setEnabled(raysActive && m_config.lightGrid.useRayBackFaces);
  c.lightGridRaySub->setEnabled(raysActive && m_config.lightGrid.useRaySub);
  c.lightGridLightSetWindow->setEnabled(
    raysActive && m_config.lightGrid.useLightSetWindow);
  c.lightGridRayBatch->setEnabled(raysActive && m_config.lightGrid.useRayBatch);
  c.lightGridRayLights->setEnabled(raysActive && m_config.lightGrid.useRayLights);

  // Environment probes
  c.envProbesBody->setEnabled(m_config.envProbes.enabled);
  c.envProbesThreads->setEnabled(m_config.envProbes.useThreads);

  // Launch
  c.launchBody->setEnabled(m_config.launch.enabled);
  c.launchMapCommand->setEnabled(m_config.launch.loadMap);
  c.launchTestExport->setEnabled(m_config.dmap.enabled);
  c.launchTestExport->setToolTip(
    m_config.dmap.enabled
      ? tr("Export to maps/_test/<map>.map, strip existing info_player_start entities, "
           "and insert one at the current 3D camera position.")
      : tr("Disabled while Map compile (dmap) is off: _test/<map> requires dmap to "
           "build or update _test/<map>.proc and .cm."));
  c.launchInlineBakes->setEnabled(
    m_config.lightGrid.enabled || m_config.envProbes.enabled);
}

void QuickCompileDialog::updateWarningBanner()
{
  auto& c = *m_controls;
  const auto& gameInfo = m_document.map().gameInfo();
  const auto gamePath = PreferenceManager::instance().get(gameInfo.gamePathPreference);
  const auto rbdmapPath = toolPathValue(gameInfo, "rbdmap");
  const auto engineToolPath = toolPathValue(gameInfo, "rbdoom3bfg");

  const auto hasAnyEngineProfilePath = std::ranges::any_of(
    gameInfo.gameEngineConfig.profiles,
    [](const auto& profile) { return !profile.path.empty(); });
  const auto hasEngine = !engineToolPath.empty() || hasAnyEngineProfilePath;

  const auto switchableNeedsRbdmap =
    (m_config.dmap.enabled && m_config.dmap.runner == mdl::DmapRunner::Rbdmap)
    || (m_config.aas.enabled && m_config.aas.command == mdl::AasCommand::RunAasRbdmap);
  const auto routerMapNeedsRbdmap =
    m_config.aas.enabled && m_config.aas.command == mdl::AasCommand::RouterMapRbdmap;

  const auto needsEngineTool =
    (m_config.dmap.enabled && m_config.dmap.runner == mdl::DmapRunner::InEngine)
    || (m_config.aas.enabled
        && (m_config.aas.command == mdl::AasCommand::RunAasInEngine
            || m_config.aas.command == mdl::AasCommand::RunReachInEngine))
    || m_config.acoustics.enabled
    || ((m_config.lightGrid.enabled || m_config.envProbes.enabled)
        && !(m_config.launch.enabled && m_config.launch.runLightingBakesInLaunchSession));

  const auto acousticConflict =
    m_config.dmap.enabled && m_config.dmap.useAcousticMode
    && m_config.dmap.acousticMode == mdl::DmapAcousticMode::NoAcoustic
    && m_config.acoustics.enabled;

  auto warnings = QStringList{};
  auto showUseInEngine = false;
  auto showFixAcoustics = false;
  auto showOpenPrefs = false;

  if (gamePath.empty())
  {
    warnings << tr("Game Path is not set for %1.")
                  .arg(QString::fromStdString(gameInfo.gameConfig.name));
    showOpenPrefs = true;
  }

  if (switchableNeedsRbdmap && rbdmapPath.empty())
  {
    if (!engineToolPath.empty())
    {
      warnings << tr("rbdmap was not found, but RBDoom3BFG is configured. You can run "
                     "compile steps in the engine instead, or set the rbdmap path in "
                     "Preferences.");
      showUseInEngine = true;
    }
    else
    {
      warnings << tr("rbdmap path is empty. Set the Game Path or rbdmap tool path in "
                     "Preferences.");
    }
    showOpenPrefs = true;
  }

  if (routerMapNeedsRbdmap && rbdmapPath.empty())
  {
    warnings << tr("routerMap needs rbdmap (it cannot run in RBDoom3BFG). Set the rbdmap "
                   "path in Preferences or choose another AAS command.");
    showOpenPrefs = true;
  }

  if (needsEngineTool && engineToolPath.empty())
  {
    warnings << tr("RBDoom3BFG tool path (rbdoom3bfg) is empty. Set it in Preferences "
                   "to run in-engine compile or bake steps.");
    showOpenPrefs = true;
  }

  if (m_config.launch.enabled && !hasEngine)
  {
    warnings << tr("No game engine executable is configured for Launch. Set the Game "
                   "Path or configure an engine profile in Preferences.");
    showOpenPrefs = true;
  }

  if (
    m_config.aas.enabled && m_config.aas.routerBake
    && findTool(gameInfo, "aasrouterbake") != nullptr
    && !findToolExecutable(gamePath, "aasrouterbake").has_value())
  {
    warnings << tr("aasrouterbake was not found in the game folder; router list baking "
                   "(aas_routerBake 1) may fail unless aasrouterbake is present.");
    showOpenPrefs = true;
  }

  if (acousticConflict)
  {
    warnings << tr("dmap is set to noAcoustic (which deletes .sndmesh), so "
                   "bakeAcoustics will have no input.");
    showFixAcoustics = true;
  }

  const auto overlongSteps = mdl::findOverlongEngineCommandLines(
    m_config, CompilationVariables{m_document.map(), gamePath.string()});
  for (const auto& step : overlongSteps)
  {
    warnings << tr("%1 has %2 words (engine limit is %3). The engine drops words past %3 "
                   "without a message and may stay open without running +quit.")
                  .arg(QString::fromStdString(step.stepName))
                  .arg(static_cast<qulonglong>(step.wordCount))
                  .arg(static_cast<qulonglong>(mdl::EngineCommandLineWordLimit));
  }

  if (warnings.isEmpty())
  {
    c.warningBanner->hide();
  }
  else
  {
    c.warningLabel->setText(warnings.join("\n"));
    c.useInEngineButton->setVisible(showUseInEngine);
    c.fixAcousticsButton->setVisible(showFixAcoustics);
    c.openPreferencesButton->setVisible(showOpenPrefs);
    c.warningBanner->show();
  }
}

void QuickCompileDialog::updateRunButtons()
{
  auto& c = *m_controls;
  const auto anyStepEnabled = m_config.dmap.enabled || m_config.aas.enabled
                              || m_config.acoustics.enabled || m_config.lightGrid.enabled
                              || m_config.envProbes.enabled || m_config.launch.enabled;

  c.runButton->setEnabled(!m_run.running() && anyStepEnabled);
  c.stopButton->setEnabled(m_run.running());
}

void QuickCompileDialog::ensureOutputVisible()
{
  auto sizes = m_controls->splitter->sizes();
  if (sizes.size() == 2 && sizes[1] < 80)
  {
    const auto total = std::max(sizes[0] + sizes[1], 500);
    m_controls->splitter->setSizes({total * 2 / 3, total / 3});
  }
}

void QuickCompileDialog::commitPendingControlEdits()
{
  if (m_updatingControls)
  {
    return;
  }

  const auto prevUpdating = m_updatingControls;
  const auto restoreUpdating =
    kdl::invoke_later{[&]() { m_updatingControls = prevUpdating; }};
  m_updatingControls = true;

  auto& c = *m_controls;

  const auto commitIntSpin = [](QSpinBox* spin, int& dst) {
    spin->interpretText();
    dst = spin->value();
  };
  const auto commitDoubleSpin = [](QDoubleSpinBox* spin, double& dst) {
    spin->interpretText();
    dst = spin->value();
  };

  m_config.dmap.aasTypes = c.dmapAasTypes->text().toStdString();
  commitIntSpin(c.dmapBlockSizeX, m_config.dmap.blockSizeX);
  commitIntSpin(c.dmapBlockSizeY, m_config.dmap.blockSizeY);
  commitIntSpin(c.dmapBlockSizeZ, m_config.dmap.blockSizeZ);
  commitIntSpin(c.dmapMaxSurfaceVerts, m_config.dmap.maxSurfaceVerts);
  m_config.dmap.extraSwitches = c.dmapExtraSwitches->text().toStdString();

  m_config.aas.aasTypes = c.aasTypes->text().toStdString();
  m_config.aas.extraSwitches = c.aasExtraSwitches->text().toStdString();

  commitIntSpin(c.lightGridLimit, m_config.lightGrid.limit);
  commitIntSpin(c.lightGridBounce, m_config.lightGrid.bounce);
  commitDoubleSpin(c.lightGridBounceGain, m_config.lightGrid.bounceGain);
  commitDoubleSpin(c.lightGridDirGain, m_config.lightGrid.dirGain);
  commitIntSpin(c.lightGridX, m_config.lightGrid.gridX);
  commitIntSpin(c.lightGridY, m_config.lightGrid.gridY);
  commitIntSpin(c.lightGridZ, m_config.lightGrid.gridZ);
  commitIntSpin(c.lightGridThreads, m_config.lightGrid.threads);
  commitIntSpin(c.lightGridRaySub, m_config.lightGrid.raySub);
  commitDoubleSpin(c.lightGridLightSetWindow, m_config.lightGrid.lightSetWindow);
  commitIntSpin(c.lightGridRayBatch, m_config.lightGrid.rayBatch);
  m_config.lightGrid.rayLights = c.lightGridRayLights->text().toStdString();
  m_config.lightGrid.extraSwitches = c.lightGridExtraSwitches->text().toStdString();

  commitIntSpin(c.envProbesThreads, m_config.envProbes.threads);
  m_config.envProbes.extraSwitches = c.envProbesExtraSwitches->text().toStdString();

  m_config.launch.extraSwitches = c.launchExtraSwitches->text().toStdString();
}

void QuickCompileDialog::saveConfig()
{
  if (m_spinSaveTimer)
  {
    m_spinSaveTimer->stop();
  }

  const auto& gameName = m_loadedGameName.empty()
                           ? m_document.map().gameInfo().gameConfig.name
                           : m_loadedGameName;

  auto& gameManager = m_appController.gameManager();
  const auto resetCommitting = kdl::invoke_later{[&]() { m_committing = false; }};
  m_committing = true;
  gameManager.updateQuickCompileConfig(gameName, m_config, m_document.logger())
    | kdl::transform_error([&](const auto& e) { m_document.logger().error() << e.msg; });
}

void QuickCompileDialog::executeCompileAndLaunch()
{
  commitPendingControlEdits();
  saveConfig();
  updateEnabledStates();
  updateWarningBanner();
  updateRunButtons();
  ensureOutputVisible();

  if (const auto saveRes = m_document.map().waitForPendingSaves(); !saveRes)
  {
    m_controls->output->setText(
      tr("Compile and Launch aborted: pending save failed (%1)")
        .arg(QString::fromStdString(std::get<Error>(saveRes.error()).msg)));
    m_controls->statusLabel->setText(tr("Aborted"));
    return;
  }

  const auto& map = m_document.map();
  const auto gamePath =
    PreferenceManager::instance().get(map.gameInfo().gamePathPreference);
  const auto overlongSteps = mdl::findOverlongEngineCommandLines(
    m_config, CompilationVariables{map, gamePath.string()});
  if (!overlongSteps.empty())
  {
    auto lines = QStringList{
      tr("#### Compile and Launch aborted: engine command line exceeds %1 words.")
        .arg(static_cast<qulonglong>(mdl::EngineCommandLineWordLimit))};
    for (const auto& step : overlongSteps)
    {
      lines << tr("#### %1 has %2 words (limit %3).")
                 .arg(QString::fromStdString(step.stepName))
                 .arg(static_cast<qulonglong>(step.wordCount))
                 .arg(static_cast<qulonglong>(mdl::EngineCommandLineWordLimit));
    }
    m_controls->output->setText(lines.join("\n"));
    m_controls->statusLabel->setText(
      tr("Blocked: command line exceeds %1 words")
        .arg(static_cast<qulonglong>(mdl::EngineCommandLineWordLimit)));
    return;
  }

  const auto plan = mdl::buildQuickCompilePlan(m_config, map.gameInfo());

  if (plan.profile.tasks.empty() && !plan.launch)
  {
    m_controls->output->setText(
      tr("Nothing to run: enable at least one step in the options tabs."));
    m_controls->statusLabel->setText(tr("Nothing to run"));
    return;
  }

  m_stopRequested = false;
  m_pendingLaunch = plan.launch;

  if (!plan.profile.tasks.empty())
  {
    m_run.run(plan.profile, map, m_cameraProvider(), m_controls->output)
      | kdl::transform_error([&](const auto& e) {
          m_pendingLaunch.reset();
          m_controls->output->setText(
            tr("Compile and Launch failed: %1").arg(QString::fromStdString(e.msg)));
          m_controls->statusLabel->setText(tr("Failed"));
          updateRunButtons();
          emit runEnded(false);
        });
  }
  else if (m_pendingLaunch)
  {
    emit runStarted();
    m_controls->output->setText("");
    const auto launchCmd = std::exchange(m_pendingLaunch, std::nullopt);
    const auto launched = launchEngine(*launchCmd);
    updateRunButtons();
    emit runEnded(launched);
  }
}

bool QuickCompileDialog::launchEngine(const mdl::QuickCompileLaunchCommand& command)
{
  const auto& map = m_document.map();
  const auto& gameInfo = map.gameInfo();
  auto output = TextOutputAdapter{m_controls->output};

  auto launchName = std::string{"Engine"};
  auto launchPath = std::filesystem::path{};

  const auto& profiles = gameInfo.gameEngineConfig.profiles;
  if (!command.engineProfileId.empty())
  {
    if (const auto it = std::ranges::find_if(
          profiles,
          [&](const auto& profile) { return profile.id == command.engineProfileId; });
        it != profiles.end() && !it->path.empty())
    {
      launchName = it->name;
      launchPath = it->path;
    }
  }

  if (launchPath.empty())
  {
    if (const auto it = std::ranges::find_if(
          profiles, [](const auto& profile) { return !profile.path.empty(); });
        it != profiles.end())
    {
      launchName = it->name;
      launchPath = it->path;
    }
  }

  const auto variables = LaunchGameEngineVariables{map};
  if (launchPath.empty() && !command.fallbackToolSpec.empty())
  {
    if (const auto interpolated = el::interpolate(variables, command.fallbackToolSpec);
        interpolated.is_success() && !interpolated.value().empty())
    {
      launchName = "RBDoom3BFG";
      launchPath = kdl::parse_path(interpolated.value());
    }
  }

  if (launchPath.empty())
  {
    output << "#### Launch failed: no game engine executable is configured.\n";
    m_controls->statusLabel->setText(tr("Launch failed"));
    return false;
  }

  const auto launchProfile = mdl::GameEngineProfile{
    .id = command.engineProfileId,
    .name = launchName,
    .path = launchPath,
    .parameterSpec = command.parameterSpec,
  };

  output << "#### Launching '" << QString::fromStdString(launchName) << "' at '"
         << pathAsQString(launchPath) << "'\n";
  if (const auto interpolatedArgs = el::interpolate(variables, command.parameterSpec);
      interpolatedArgs.is_success())
  {
    output << "#### Parameters: " << QString::fromStdString(interpolatedArgs.value())
           << "\n";
  }

  const auto result = launchGameEngineProfile(launchProfile, variables);
  if (result.is_success())
  {
    output << "#### Launched\n";
    m_controls->statusLabel->setText(tr("Launched"));
    return true;
  }

  output << "#### Launch failed: "
         << QString::fromStdString(std::get<Error>(result.error()).msg) << "\n";
  m_controls->statusLabel->setText(tr("Launch failed"));
  return false;
}

void QuickCompileDialog::keyPressEvent(QKeyEvent* event)
{
  // Modeless window: Esc does not close windows; use Close button or window X.
  if (event->key() == Qt::Key_Escape)
  {
    event->accept();
    return;
  }
  QDialog::keyPressEvent(event);
}

void QuickCompileDialog::closeEvent(QCloseEvent* event)
{
  if (m_run.running())
  {
    const auto result = QMessageBox::warning(
      this,
      tr("Warning"),
      tr("Closing this dialog will stop the running compile or bake. Are you sure?"),
      QMessageBox::Yes | QMessageBox::No,
      QMessageBox::Yes);

    if (result != QMessageBox::Yes)
    {
      event->ignore();
      return;
    }

    stopCompilation();
  }

  commitPendingControlEdits();
  saveConfig();
  event->accept();
}

void QuickCompileDialog::compilationStarted()
{
  emit runStarted();
  m_controls->statusLabel->setText(tr("Running Compile and Launch..."));
  m_controls->output->setText("");
  updateRunButtons();
}

void QuickCompileDialog::compilationEnded()
{
  const auto pendingLaunch = std::exchange(m_pendingLaunch, std::nullopt);
  const auto compileSucceeded = m_run.lastRunSucceeded();
  auto overallSuccess = compileSucceeded;

  if (compileSucceeded)
  {
    if (pendingLaunch)
    {
      overallSuccess = launchEngine(*pendingLaunch);
    }
    else
    {
      m_controls->statusLabel->setText(tr("Finished"));
    }
  }
  else
  {
    if (pendingLaunch)
    {
      auto output = TextOutputAdapter{m_controls->output};
      output << "#### Compile step failed or was stopped; skipping game launch.\n";
    }
    m_controls->statusLabel->setText(m_stopRequested ? tr("Stopped") : tr("Failed"));
  }

  m_stopRequested = false;
  updateRunButtons();
  emit runEnded(overallSuccess);
}

void QuickCompileDialog::showOutputContextMenu(const QPoint& pos)
{
  auto* menu = m_controls->output->createStandardContextMenu();
  menu->setAttribute(Qt::WA_DeleteOnClose);
  menu->addSeparator();
  menu->addAction(tr("Clear"), m_controls->output, &QTextEdit::clear);
  menu->popup(m_controls->output->mapToGlobal(pos));
}

} // namespace tb::ui
