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

#include "ui/HotspotSheetEditorWidget.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QProgressBar>
#include <QPushButton>
#include <QScreen>
#include <QScrollArea>
#include <QShowEvent>
#include <QSignalBlocker>
#include <QSlider>
#include <QSpinBox>
#include <QSplitter>
#include <QUndoCommand>
#include <QUndoStack>
#include <QVBoxLayout>
#include <QVariantAnimation>

#include "gl/Material.h"
#include "gl/MaterialManager.h"
#include "gl/Texture.h"
#include "img/Image.h"
#include "mdl/GameConfig.h"
#include "mdl/GameFileSystem.h"
#include "mdl/GameInfo.h"
#include "mdl/HotspotAtlasBaker.h"
#include "mdl/HotspotLibrary.h"
#include "mdl/Map.h"
#include "mdl/Map_Assets.h"
#include "ui/AppController.h"
#include "ui/CollapsibleBlade.h"
#include "ui/HotspotEditorRegistry.h"
#include "ui/HotspotLibraryController.h"
#include "ui/HotspotSheetCanvas.h"
#include "ui/HotspotUiUtils.h"
#include "ui/MapDocument.h"
#include "ui/MaterialBrowser.h"
#include "ui/MaterialBrowserScope.h"
#include "ui/QPathUtils.h"
#include "ui/SaveHotspotDialog.h"
#include "ui/ViewConstants.h"
#include "ui/WidgetState.h"

#include "kd/string_compare.h"
#include "kd/string_format.h"
#include "kd/string_utils.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <functional>

namespace tb::ui
{
namespace
{

class HotspotSheetUndoCommand : public QUndoCommand
{
private:
  std::function<void(const mdl::HotspotSheet&)> m_apply;
  mdl::HotspotSheet m_before;
  mdl::HotspotSheet m_after;

public:
  HotspotSheetUndoCommand(
    std::function<void(const mdl::HotspotSheet&)> apply,
    mdl::HotspotSheet before,
    mdl::HotspotSheet after,
    const QString& text)
    : QUndoCommand{text}
    , m_apply{std::move(apply)}
    , m_before{std::move(before)}
    , m_after{std::move(after)}
  {
  }

  void undo() override { m_apply(m_before); }
  void redo() override { m_apply(m_after); }
};

QImage toQImage(const img::Image& img)
{
  return hotspotImgToQImage(img);
}

std::string channelName(const HotspotPreviewChannel ch)
{
  switch (ch)
  {
  case HotspotPreviewChannel::Colour:
    return "colour";
  case HotspotPreviewChannel::Normal:
    return "normal";
  case HotspotPreviewChannel::Rmao:
    return "rmao";
  }
  return "colour";
}

QString joinMaterials(const std::vector<std::string>& mats)
{
  auto out = QString{};
  for (size_t i = 0; i < mats.size(); ++i)
  {
    if (i > 0)
    {
      out += "; ";
    }
    out += QString::fromStdString(mats[i]);
  }
  return out;
}

std::string sanitizeAtlasStem(std::string_view raw)
{
  auto out = std::string{};
  out.reserve(raw.size());
  for (const unsigned char ch : raw)
  {
    if (std::isalnum(ch) || ch == '_' || ch == '-')
    {
      out.push_back(static_cast<char>(std::tolower(ch)));
    }
    else if (ch == ' ' || ch == '.' || ch == '/' || ch == '\\')
    {
      if (!out.empty() && out.back() != '_')
      {
        out.push_back('_');
      }
    }
  }
  while (!out.empty() && out.front() == '_')
  {
    out.erase(out.begin());
  }
  while (!out.empty() && out.back() == '_')
  {
    out.pop_back();
  }
  return out.empty() ? std::string{"hotspot_atlas"} : out;
}

void pruneUnusedLooseMaterials(mdl::HotspotSheet& sheet)
{
  if (!sheet.looseMode)
  {
    return;
  }
  auto kept = std::vector<std::string>{};
  auto seen = std::unordered_set<std::string>{};
  for (const auto& isl : sheet.islands)
  {
    if (isl.sourceMaterial.empty())
    {
      continue;
    }
    const auto key = kdl::str_to_lower(isl.sourceMaterial);
    if (seen.insert(key).second)
    {
      kept.push_back(isl.sourceMaterial);
    }
  }
  sheet.materials = std::move(kept);
}

constexpr int CustomLayoutPresetData = -1;

} // namespace

HotspotSheetEditorWidget::HotspotSheetEditorWidget(
  AppController& appController,
  MapDocument& document,
  HotspotLibraryController* libraryController,
  QWidget* parent)
  : QWidget{parent}
  , m_appController{appController}
  , m_document{document}
  , m_libraryController{libraryController}
  , m_undoStack{new QUndoStack{this}}
{
  createGui();
  connectObservers();
  connect(m_undoStack, &QUndoStack::cleanChanged, this, [this](const bool clean) {
    setDirty(!clean);
  });
}

HotspotSheetEditorWidget::~HotspotSheetEditorWidget()
{
  if (m_stateRestored && m_splitter)
  {
    const auto sizes = m_splitter->sizes();
    if (sizes.size() >= 2 && (sizes[0] + sizes[1]) > 0)
    {
      saveSplitterState();
    }
  }
  if (m_undoStack)
  {
    m_undoStack->disconnect(this);
    m_undoStack->clear();
  }
  if (m_multiSourceBrowserWindow)
  {
    delete m_multiSourceBrowserWindow;
  }
}

void HotspotSheetEditorWidget::showEvent(QShowEvent* event)
{
  QWidget::showEvent(event);
  if (!m_stateRestored)
  {
    restoreSplitterState();
  }
}

CollapsibleBladePane* HotspotSheetEditorWidget::rightBladePane() const
{
  return m_rightBladePane;
}

void HotspotSheetEditorWidget::saveSplitterState() const
{
  if (m_rightBladePane)
  {
    m_rightBladePane->saveCollapsedState();
  }
  if (m_splitter && (!m_rightBladePane || !m_rightBladePane->isCollapsed()))
  {
    const auto sizes = m_splitter->sizes();
    if (sizes.size() >= 2 && (sizes[0] + sizes[1]) > 0)
    {
      saveWidgetState(m_splitter);
    }
  }
}

void HotspotSheetEditorWidget::restoreSplitterState()
{
  m_stateRestored = true;
  if (m_splitter)
  {
    restoreWidgetState(m_splitter);
  }
  if (m_rightBladePane)
  {
    m_rightBladePane->restoreCollapsedState();
  }
}

void HotspotSheetEditorWidget::createGui()
{
  // Top toolbar
  m_drawIslandBtn = new QPushButton{tr("Draw Island")};
  m_drawIslandBtn->setObjectName("HotspotSheetEditor_DrawIslandButton");
  m_drawIslandBtn->setCheckable(true);
  m_drawIslandBtn->setToolTip(tr("Click and drag on the canvas to draw a new snapped region"));

  m_drawPolygonBtn = new QPushButton{tr("Draw Polygon")};
  m_drawPolygonBtn->setObjectName("HotspotSheetEditor_DrawPolygonButton");
  m_drawPolygonBtn->setCheckable(true);
  m_drawPolygonBtn->setToolTip(tr(
    "Click grid-snapped vertices point-by-point to outline an irregular polygon region "
    "(triangles, hexagons, etc.). Click the first vertex, double-click, or press Enter "
    "to close; Backspace removes the last vertex; Esc cancels."));

  m_splitBtn = new QPushButton{tr("Split...")};
  m_splitBtn->setToolTip(tr("Split the selected region into rows and columns"));

  m_deleteBtn = new QPushButton{tr("Delete")};
  m_deleteBtn->setToolTip(tr("Delete selected regions"));

  auto* fitBtn = new QPushButton{tr("Zoom to Fit")};
  fitBtn->setToolTip(tr("Fit sheet in canvas (Home)"));

  m_multiSourceBtn = new QPushButton{tr("Multi-Source Browser...")};
  m_multiSourceBtn->setToolTip(
    tr("Open a companion Material Browser to add textures as packed regions"));

  m_repackBtn = new QPushButton{tr("Re-pack All")};
  m_repackBtn->setToolTip(
    tr("Re-pack all loose regions top-to-bottom on the snap grid"));

  m_channelCombo = new QComboBox{};
  m_channelCombo->addItem(tr("Colour"), static_cast<int>(HotspotPreviewChannel::Colour));
  m_channelCombo->addItem(tr("Normal"), static_cast<int>(HotspotPreviewChannel::Normal));
  m_channelCombo->addItem(tr("RMAO"), static_cast<int>(HotspotPreviewChannel::Rmao));

  m_mipSlider = new QSlider{Qt::Horizontal};
  m_mipSlider->setRange(0, 4);
  m_mipSlider->setFixedWidth(72);
  m_mipLabel = new QLabel{tr("Mip 0")};

  auto* toolbarLayout = new QHBoxLayout{};
  toolbarLayout->setContentsMargins(4, 4, 4, 4);
  toolbarLayout->addWidget(m_drawIslandBtn);
  toolbarLayout->addWidget(m_drawPolygonBtn);
  toolbarLayout->addWidget(m_splitBtn);
  toolbarLayout->addWidget(m_deleteBtn);
  toolbarLayout->addWidget(fitBtn);
  toolbarLayout->addWidget(m_multiSourceBtn);
  toolbarLayout->addWidget(m_repackBtn);
  toolbarLayout->addStretch();
  toolbarLayout->addWidget(new QLabel{tr("Channel:")});
  toolbarLayout->addWidget(m_channelCombo);
  toolbarLayout->addWidget(m_mipLabel);
  toolbarLayout->addWidget(m_mipSlider);

  // Canvas
  m_canvas = new HotspotSheetCanvas{};

  // Right inspector scroll area
  auto* rightContent = new QWidget{};
  auto* rightLayout = new QVBoxLayout{rightContent};
  rightLayout->setContentsMargins(6, 6, 6, 6);
  rightLayout->setSpacing(8);

  // 1. Islands list
  auto* listGroup = new QGroupBox{tr("Regions (Islands & Trims)")};
  auto* listLayout = new QVBoxLayout{listGroup};
  m_islandList = new QListWidget{};
  m_islandList->setSelectionMode(QAbstractItemView::ExtendedSelection);
  m_islandList->setMinimumHeight(110);
  listLayout->addWidget(m_islandList);
  rightLayout->addWidget(listGroup);

  // 2. Selected region properties
  auto* islandGroup = new QGroupBox{tr("Selected Region")};
  auto* islandForm = new QFormLayout{islandGroup};

  m_islandName = new QLineEdit{};
  m_islandTag = new QLineEdit{};
  m_islandX = new QSpinBox{};
  m_islandX->setRange(0, 8192);
  m_islandX->setSingleStep(mdl::HotspotDefaultSnap);
  m_islandY = new QSpinBox{};
  m_islandY->setRange(0, 8192);
  m_islandY->setSingleStep(mdl::HotspotDefaultSnap);
  m_islandW = new QSpinBox{};
  m_islandW->setRange(1, 8192);
  m_islandW->setSingleStep(mdl::HotspotDefaultSnap);
  m_islandH = new QSpinBox{};
  m_islandH->setRange(1, 8192);
  m_islandH->setSingleStep(mdl::HotspotDefaultSnap);

  m_islandWorldW = new QDoubleSpinBox{};
  m_islandWorldW->setRange(0.0, 65536.0);
  m_islandWorldW->setSpecialValueText(tr("Auto"));
  m_islandWorldH = new QDoubleSpinBox{};
  m_islandWorldH->setRange(0.0, 65536.0);
  m_islandWorldH->setSpecialValueText(tr("Auto"));

  m_islandKind = new QComboBox{};
  m_islandKind->addItem(tr("Island"), static_cast<int>(mdl::HotspotIslandKind::Island));
  m_islandKind->addItem(tr("Trim U (Horizontal)"), static_cast<int>(mdl::HotspotIslandKind::TrimU));
  m_islandKind->addItem(tr("Trim V (Vertical)"), static_cast<int>(mdl::HotspotIslandKind::TrimV));

  m_islandTurns = new QCheckBox{tr("Allow 90° turns")};
  m_islandMirror = new QCheckBox{tr("Allow mirror")};
  m_islandWeight = new QDoubleSpinBox{};
  m_islandWeight->setRange(0.01, 100.0);
  m_islandWeight->setSingleStep(0.25);

  m_islandSeed = new QSpinBox{};
  m_islandSeed->setObjectName("HotspotSheetEditor_IslandSeedSpin");
  m_islandSeed->setRange(0, 2147483647);
  m_islandSeed->setSpecialValueText(tr("Auto"));
  m_islandSeed->setToolTip(tr(
    "Per-region randomized seed used for sliding application weights during Apply Hotspot"));
  m_islandShuffleSeedBtn = new QPushButton{tr("Shuffle")};
  m_islandShuffleSeedBtn->setToolTip(tr("Assign a fresh random seed to the selected region(s)"));
  auto* seedRow = new QHBoxLayout{};
  seedRow->addWidget(m_islandSeed, 1);
  seedRow->addWidget(m_islandShuffleSeedBtn);

  m_islandSourceMatLabel = new QLabel{tr("—")};
  m_islandSourceMatLabel->setWordWrap(true);
  m_islandFitLabel = new QLabel{tr("—")};
  m_islandFitLabel->setWordWrap(true);

  auto* xyRow = new QHBoxLayout{};
  xyRow->addWidget(m_islandX);
  xyRow->addWidget(m_islandY);
  auto* whRow = new QHBoxLayout{};
  whRow->addWidget(m_islandW);
  whRow->addWidget(m_islandH);
  auto* worldRow = new QHBoxLayout{};
  worldRow->addWidget(m_islandWorldW);
  worldRow->addWidget(m_islandWorldH);

  islandForm->addRow(tr("Name"), m_islandName);
  islandForm->addRow(tr("Tag"), m_islandTag);
  islandForm->addRow(tr("Pos (X, Y)"), xyRow);
  islandForm->addRow(tr("Size (W, H)"), whRow);
  islandForm->addRow(tr("World (W, H)"), worldRow);
  islandForm->addRow(tr("Kind"), m_islandKind);
  islandForm->addRow(tr("Weight"), m_islandWeight);
  islandForm->addRow(tr("Seed"), seedRow);
  islandForm->addRow("", m_islandTurns);
  islandForm->addRow("", m_islandMirror);
  islandForm->addRow(tr("Source"), m_islandSourceMatLabel);
  islandForm->addRow(tr("Fit"), m_islandFitLabel);
  rightLayout->addWidget(islandGroup);

  // 3. Sheet properties
  auto* sheetGroup = new QGroupBox{tr("Sheet Settings")};
  auto* sheetForm = new QFormLayout{sheetGroup};

  m_materialsEdit = new QLineEdit{};
  m_addCurrentMatBtn = new QPushButton{tr("+ Current")};
  m_addCurrentMatBtn->setToolTip(tr("Add the Material Browser's current material to this sheet"));
  auto* matRow = new QHBoxLayout{};
  matRow->addWidget(m_materialsEdit, 1);
  matRow->addWidget(m_addCurrentMatBtn);

  // Unified layout & resolution picker (D28 bake-flow ruling)
  m_layoutCombo = new QComboBox{};
  for (const auto preset : {
         mdl::HotspotLayoutPreset::L2048x2048,
         mdl::HotspotLayoutPreset::L2048x1024,
         mdl::HotspotLayoutPreset::L1024x2048,
         mdl::HotspotLayoutPreset::L4096x4096,
         mdl::HotspotLayoutPreset::L4096x2048,
         mdl::HotspotLayoutPreset::L2048x4096})
  {
    m_layoutCombo->addItem(
      QString::fromStdString(mdl::hotspotLayoutLabel(preset)), static_cast<int>(preset));
  }

  m_densitySpin = new QDoubleSpinBox{};
  m_densitySpin->setRange(0.25, 128.0);
  m_densitySpin->setSingleStep(1.0);
  m_densitySpin->setSuffix(tr(" px/in"));

  m_toleranceSpin = new QDoubleSpinBox{};
  m_toleranceSpin->setRange(1.00, mdl::HotspotMaxStretchRatio);
  m_toleranceSpin->setSingleStep(0.02);
  m_toleranceSpin->setDecimals(2);
  m_toleranceSpin->setToolTip(tr(
    "Maximum UV stretch factor relative to chosen texel density (capped at 1.10 = +10% "
    "stretch; regions may compress down to 25% with at most 10% aspect distortion)."));

  m_snapSpin = new QSpinBox{};
  m_snapSpin->setRange(1, 512);
  m_snapSpin->setSingleStep(64);
  m_snapSpin->setSuffix(tr(" px"));

  m_insetSpin = new QSpinBox{};
  m_insetSpin->setRange(0, 32);
  m_insetSpin->setSuffix(tr(" px"));

  sheetForm->addRow(tr("Materials"), matRow);
  sheetForm->addRow(tr("Layout & Size"), m_layoutCombo);
  sheetForm->addRow(tr("Density"), m_densitySpin);
  sheetForm->addRow(tr("Tolerance"), m_toleranceSpin);
  sheetForm->addRow(tr("Snap Step"), m_snapSpin);
  sheetForm->addRow(tr("Inset"), m_insetSpin);
  rightLayout->addWidget(sheetGroup);

  // 4. Validation & Output Buttons (D28: two output buttons + 1 s completion pulse bar)
  const bool lightSurface = palette().color(QPalette::Window).lightness() >= 128;
  m_validationLabel = new QLabel{};
  m_validationLabel->setWordWrap(true);
  m_validationLabel->setStyleSheet(
    lightSurface ? QStringLiteral("color: #9B1C26; padding: 4px;")
                 : QStringLiteral("color: #e06c75; padding: 4px;"));
  m_validationLabel->setVisible(false);
  rightLayout->addWidget(m_validationLabel);

  m_saveLooseBtn = new QPushButton{tr("Loose-texture hotspot sheet")};
  m_saveLooseBtn->setToolTip(tr(
    "Save a loose-texture .hotspot sheet where each region stays its own full-resolution\n"
    "source texture (zero engine changes, no baked atlas file)."));

  m_bakeAtlasBtn = new QPushButton{tr("Bake as unified atlas")};
  m_bakeAtlasBtn->setToolTip(tr(
    "Stitch all regions and all PBR components (Basecolor, _local Normal, _rmao/_rmaod)\n"
    "into a single combined atlas texture and .mtr material (one bind, self-contained)."));

  m_bakePulseBar = new QProgressBar{};
  m_bakePulseBar->setRange(0, 100);
  m_bakePulseBar->setValue(0);
  m_bakePulseBar->setTextVisible(true);
  m_bakePulseBar->setFormat(tr("Atlas bake complete"));
  m_bakePulseBar->setFixedHeight(16);
  m_bakePulseBar->setVisible(false);

  m_bakePulseAnim = new QVariantAnimation{this};
  m_bakePulseAnim->setDuration(1000); // Gentle 1 s completion pulse (D28)
  m_bakePulseAnim->setStartValue(0.0);
  m_bakePulseAnim->setEndValue(1.0);
  connect(m_bakePulseAnim, &QVariantAnimation::valueChanged, this, [this](const QVariant& v) {
    const double t = v.toDouble();
    const double pulse = std::sin(t * 3.14159265358979323846);
    const int alpha = static_cast<int>(120 + 135 * pulse);
    m_bakePulseBar->setStyleSheet(QStringLiteral(
      "QProgressBar { background-color: #1E261F; color: #F0F6F0; "
      "border: 1px solid #3c763d; border-radius: 3px; text-align: center; }"
      "QProgressBar::chunk { background-color: rgba(46, 125, 50, %1); }")
                                    .arg(alpha));
  });
  connect(m_bakePulseAnim, &QVariantAnimation::finished, this, [this]() {
    m_bakePulseBar->setVisible(false);
  });

  rightLayout->addWidget(m_saveLooseBtn);
  rightLayout->addWidget(m_bakeAtlasBtn);
  rightLayout->addWidget(m_bakePulseBar);
  rightLayout->addStretch();

  auto* scrollArea = new QScrollArea{};
  scrollArea->setWidgetResizable(true);
  scrollArea->setWidget(rightContent);
  scrollArea->setMinimumWidth(0);

  m_splitter = new QSplitter{Qt::Horizontal, this};
  m_splitter->setObjectName("HotspotSheetEditor_Splitter");
  m_splitter->setChildrenCollapsible(false);

  m_rightBladePane = new CollapsibleBladePane{
    tr("Hotspot Properties"), scrollArea, BladeEdge::Right, 290, m_splitter};
  m_rightBladePane->setObjectName("HotspotSheetEditor_RightBladePane");

  m_splitter->addWidget(m_canvas);
  m_splitter->addWidget(m_rightBladePane);
  m_splitter->setStretchFactor(0, 3);
  m_splitter->setStretchFactor(1, 1);
  m_rightBladePane->attachToSplitter(
    m_splitter, 1, 0, 310, QStringLiteral("HotspotSheetEditor/RightBladeCollapsed"));

  auto* rootLayout = new QVBoxLayout{this};
  rootLayout->setContentsMargins(0, 0, 0, 0);
  rootLayout->setSpacing(0);
  rootLayout->addLayout(toolbarLayout);
  rootLayout->addWidget(m_splitter, 1);

  // Wire signals
  connect(m_drawIslandBtn, &QPushButton::toggled, this, [this](const bool checked) {
    if (checked)
    {
      m_canvas->setDrawTool(HotspotSheetCanvas::DrawTool::DrawRect);
    }
    else if (m_canvas->drawTool() == HotspotSheetCanvas::DrawTool::DrawRect)
    {
      m_canvas->setDrawTool(HotspotSheetCanvas::DrawTool::Select);
    }
  });
  connect(m_drawPolygonBtn, &QPushButton::toggled, this, [this](const bool checked) {
    if (checked)
    {
      m_canvas->setDrawTool(HotspotSheetCanvas::DrawTool::DrawPolygon);
    }
    else if (m_canvas->drawTool() == HotspotSheetCanvas::DrawTool::DrawPolygon)
    {
      m_canvas->setDrawTool(HotspotSheetCanvas::DrawTool::Select);
    }
  });
  connect(
    m_canvas,
    &HotspotSheetCanvas::drawToolChanged,
    this,
    [this](const HotspotSheetCanvas::DrawTool tool) {
      const auto b1 = QSignalBlocker{m_drawIslandBtn};
      const auto b2 = QSignalBlocker{m_drawPolygonBtn};
      m_drawIslandBtn->setChecked(tool == HotspotSheetCanvas::DrawTool::DrawRect);
      m_drawPolygonBtn->setChecked(tool == HotspotSheetCanvas::DrawTool::DrawPolygon);
    });
  connect(m_splitBtn, &QPushButton::clicked, this, &HotspotSheetEditorWidget::splitSelectedIsland);
  connect(m_deleteBtn, &QPushButton::clicked, this, &HotspotSheetEditorWidget::deleteSelectedIslands);
  connect(fitBtn, &QPushButton::clicked, m_canvas, &HotspotSheetCanvas::zoomToFit);
  connect(m_multiSourceBtn, &QPushButton::clicked, this, &HotspotSheetEditorWidget::openMultiSourceBrowser);
  connect(m_repackBtn, &QPushButton::clicked, this, &HotspotSheetEditorWidget::repackAllLooseRegions);

  connect(m_channelCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
    m_canvas->setPreviewChannel(
      static_cast<HotspotPreviewChannel>(m_channelCombo->currentData().toInt()));
    reloadPreviewImages();
  });
  connect(m_mipSlider, &QSlider::valueChanged, this, [this](const int v) {
    m_mipLabel->setText(tr("Mip %1").arg(v));
    m_canvas->setMipLevel(v);
  });

  connect(
    m_canvas,
    &HotspotSheetCanvas::selectionChanged,
    this,
    [this](const std::unordered_set<uint32_t>&) {
      syncIslandList();
      syncIslandPropertyFields();
    });
  connect(
    m_canvas,
    &HotspotSheetCanvas::islandCreated,
    this,
    [this](const mdl::HotspotIsland& island) {
      auto next = m_sheet;
      auto created = island;
      created.id = next.nextIslandId++;
      next.islands.push_back(created);
      pushSheetEdit(next, tr("Draw Region"));
      m_canvas->setSelectedIslandIds({created.id});
      syncIslandList();
      syncIslandPropertyFields();
    });
  connect(
    m_canvas,
    &HotspotSheetCanvas::islandsCommitted,
    this,
    [this](const std::vector<mdl::HotspotIsland>& islands, const QString& desc) {
      auto next = m_sheet;
      next.islands = islands;
      uint32_t maxId = 0;
      for (const auto& is : next.islands)
      {
        maxId = std::max(maxId, is.id);
      }
      next.nextIslandId = std::max(next.nextIslandId, maxId + 1u);
      pushSheetEdit(next, desc);
    });
  connect(m_canvas, &HotspotSheetCanvas::duplicateRequested, this, &HotspotSheetEditorWidget::duplicateSelectedIslands);
  connect(m_canvas, &HotspotSheetCanvas::deleteRequested, this, &HotspotSheetEditorWidget::deleteSelectedIslands);
  connect(m_canvas, &HotspotSheetCanvas::splitRequested, this, &HotspotSheetEditorWidget::splitSelectedIsland);
  connect(m_canvas, &HotspotSheetCanvas::setKindRequested, this, &HotspotSheetEditorWidget::onSetSelectedKind);
  connect(m_canvas, &HotspotSheetCanvas::nudgeRequested, this, &HotspotSheetEditorWidget::onNudgeIslands);
  connect(m_canvas, &HotspotSheetCanvas::materialDropped, this, [this](const QString& mat) {
    addMaterialAsPackedRegion(mat.toStdString());
  });
  connect(
    m_canvas,
    &HotspotSheetCanvas::materialDroppedOnIsland,
    this,
    [this](const uint32_t islandId, const QString& mat) {
      assignMaterialToIsland(islandId, mat.toStdString());
    });

  connect(m_islandList, &QListWidget::itemSelectionChanged, this, [this]() {
    auto ids = std::unordered_set<uint32_t>{};
    for (const auto* item : m_islandList->selectedItems())
    {
      ids.insert(item->data(Qt::UserRole).toUInt());
    }
    m_canvas->setSelectedIslandIds(ids);
    syncIslandPropertyFields();
  });
  connect(m_islandList, &QListWidget::itemChanged, this, [this](QListWidgetItem* item) {
    if (!item)
    {
      return;
    }
    const auto id = item->data(Qt::UserRole).toUInt();
    auto next = m_sheet;
    for (auto& island : next.islands)
    {
      if (island.id == id && island.name != item->text().toStdString())
      {
        island.name = item->text().toStdString();
        pushSheetEdit(next, tr("Rename Region"));
        return;
      }
    }
  });

  const auto editSelectedField =
    [this](const QString& label, const auto& mutator) {
      const auto& sel = m_canvas->selectedIslandIds();
      if (sel.empty())
      {
        return;
      }
      auto next = m_sheet;
      for (auto& island : next.islands)
      {
        if (sel.contains(island.id))
        {
          mutator(next, island, sel.size() == 1u);
        }
      }
      pushSheetEdit(next, label);
    };

  connect(m_islandName, &QLineEdit::editingFinished, this, [this, editSelectedField]() {
    const auto text = m_islandName->text().toStdString();
    editSelectedField(tr("Edit Region Name"), [&](mdl::HotspotSheet&, mdl::HotspotIsland& isl, const bool single) {
      if (single || !text.empty())
      {
        isl.name = text;
      }
    });
  });
  connect(m_islandTag, &QLineEdit::editingFinished, this, [this, editSelectedField]() {
    const auto text = m_islandTag->text().toStdString();
    editSelectedField(tr("Edit Region Tag"), [&](mdl::HotspotSheet&, mdl::HotspotIsland& isl, const bool single) {
      if (single || !text.empty())
      {
        isl.tag = text;
      }
    });
  });
  connect(m_islandX, &QSpinBox::editingFinished, this, [this, editSelectedField]() {
    editSelectedField(tr("Edit Region Position"), [&](mdl::HotspotSheet& sheet, mdl::HotspotIsland& isl, const bool single) {
      if (!single)
      {
        return;
      }
      const int snap = std::max(1, sheet.snap);
      const int newX = std::clamp(
        mdl::snapTexelCoord(m_islandX->value(), snap),
        0,
        std::max(0, sheet.imageWidth - isl.width));
      translateHotspotIsland(isl, newX, isl.y);
    });
  });
  connect(m_islandY, &QSpinBox::editingFinished, this, [this, editSelectedField]() {
    editSelectedField(tr("Edit Region Position"), [&](mdl::HotspotSheet& sheet, mdl::HotspotIsland& isl, const bool single) {
      if (!single)
      {
        return;
      }
      const int snap = std::max(1, sheet.snap);
      const int newY = std::clamp(
        mdl::snapTexelCoord(m_islandY->value(), snap),
        0,
        std::max(0, sheet.imageHeight - isl.height));
      translateHotspotIsland(isl, isl.x, newY);
    });
  });
  connect(m_islandW, &QSpinBox::editingFinished, this, [this, editSelectedField]() {
    editSelectedField(tr("Edit Region Size"), [&](mdl::HotspotSheet& sheet, mdl::HotspotIsland& isl, const bool single) {
      if (!single || isl.isPolygon())
      {
        return;
      }
      const int snap = std::max(1, sheet.snap);
      isl.width = std::clamp(mdl::snapTexelCoord(m_islandW->value(), snap), snap, std::max(snap, sheet.imageWidth));
      isl.x = std::clamp(isl.x, 0, std::max(0, sheet.imageWidth - isl.width));
    });
  });
  connect(m_islandH, &QSpinBox::editingFinished, this, [this, editSelectedField]() {
    editSelectedField(tr("Edit Region Size"), [&](mdl::HotspotSheet& sheet, mdl::HotspotIsland& isl, const bool single) {
      if (!single || isl.isPolygon())
      {
        return;
      }
      const int snap = std::max(1, sheet.snap);
      isl.height = std::clamp(mdl::snapTexelCoord(m_islandH->value(), snap), snap, std::max(snap, sheet.imageHeight));
      isl.y = std::clamp(isl.y, 0, std::max(0, sheet.imageHeight - isl.height));
    });
  });
  connect(m_islandWorldW, &QDoubleSpinBox::editingFinished, this, [this, editSelectedField]() {
    editSelectedField(tr("Edit Region World Size"), [&](mdl::HotspotSheet&, mdl::HotspotIsland& isl, const bool single) {
      if (single)
      {
        isl.worldWidth = m_islandWorldW->value();
      }
    });
  });
  connect(m_islandWorldH, &QDoubleSpinBox::editingFinished, this, [this, editSelectedField]() {
    editSelectedField(tr("Edit Region World Size"), [&](mdl::HotspotSheet&, mdl::HotspotIsland& isl, const bool single) {
      if (single)
      {
        isl.worldHeight = m_islandWorldH->value();
      }
    });
  });
  connect(m_islandKind, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this, editSelectedField](int) {
    const auto kind = static_cast<mdl::HotspotIslandKind>(m_islandKind->currentData().toInt());
    editSelectedField(tr("Set Region Kind"), [&](mdl::HotspotSheet& sheet, mdl::HotspotIsland& isl, const bool) {
      if (isl.isPolygon())
      {
        isl.kind = mdl::HotspotIslandKind::Island;
        return;
      }
      isl.kind = kind;
      if (kind == mdl::HotspotIslandKind::TrimU)
      {
        isl.x = 0;
        isl.width = sheet.imageWidth;
      }
      else if (kind == mdl::HotspotIslandKind::TrimV)
      {
        isl.y = 0;
        isl.height = sheet.imageHeight;
      }
    });
  });
  connect(m_islandTurns, &QCheckBox::toggled, this, [this, editSelectedField](const bool checked) {
    editSelectedField(tr("Edit Region Turns"), [&](mdl::HotspotSheet&, mdl::HotspotIsland& isl, const bool) {
      isl.allowTurns = checked;
    });
  });
  connect(m_islandMirror, &QCheckBox::toggled, this, [this, editSelectedField](const bool checked) {
    editSelectedField(tr("Edit Region Mirror"), [&](mdl::HotspotSheet&, mdl::HotspotIsland& isl, const bool) {
      isl.allowMirror = checked;
    });
  });
  connect(m_islandWeight, &QDoubleSpinBox::editingFinished, this, [this, editSelectedField]() {
    const double w = m_islandWeight->value();
    editSelectedField(tr("Edit Region Weight"), [&](mdl::HotspotSheet&, mdl::HotspotIsland& isl, const bool) {
      isl.weight = w;
    });
  });
  connect(m_islandSeed, QOverload<int>::of(&QSpinBox::valueChanged), this, [this](int) {
    m_seedEdited = true;
  });
  connect(m_islandSeed, &QSpinBox::editingFinished, this, [this, editSelectedField]() {
    if (!m_seedEdited)
    {
      return;
    }
    m_seedEdited = false;
    const auto s = static_cast<uint32_t>(std::max(0, m_islandSeed->value()));
    editSelectedField(tr("Edit Region Seed"), [&](mdl::HotspotSheet&, mdl::HotspotIsland& isl, const bool single) {
      if (single)
      {
        isl.seed = s;
      }
    });
  });
  connect(m_islandShuffleSeedBtn, &QPushButton::clicked, this, [this, editSelectedField]() {
    m_seedEdited = false;
    editSelectedField(tr("Shuffle Region Seed"), [&](mdl::HotspotSheet&, mdl::HotspotIsland& isl, const bool) {
      isl.seed = mdl::generateRandomHotspotSeed();
    });
  });

  connect(m_materialsEdit, &QLineEdit::editingFinished, this, &HotspotSheetEditorWidget::onSheetPropertyEdited);
  connect(m_addCurrentMatBtn, &QPushButton::clicked, this, [this]() {
    const auto cur = m_document.map().currentMaterialName();
    if (cur.empty())
    {
      return;
    }
    auto next = m_sheet;
    if (std::ranges::find(next.materials, cur) == next.materials.end())
    {
      next.materials.push_back(cur);
      pushSheetEdit(next, tr("Add Material"));
    }
  });
  connect(m_layoutCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &HotspotSheetEditorWidget::onSheetPropertyEdited);
  connect(m_densitySpin, &QDoubleSpinBox::editingFinished, this, &HotspotSheetEditorWidget::onSheetPropertyEdited);
  connect(m_toleranceSpin, &QDoubleSpinBox::editingFinished, this, &HotspotSheetEditorWidget::onSheetPropertyEdited);
  connect(m_snapSpin, &QSpinBox::editingFinished, this, &HotspotSheetEditorWidget::onSheetPropertyEdited);
  connect(m_insetSpin, &QSpinBox::editingFinished, this, &HotspotSheetEditorWidget::onSheetPropertyEdited);

  connect(m_saveLooseBtn, &QPushButton::clicked, this, [this]() { saveLooseSheet(false); });
  connect(m_bakeAtlasBtn, &QPushButton::clicked, this, [this]() { bakeUnifiedAtlas(); });
}

void HotspotSheetEditorWidget::loadSheet(
  const mdl::HotspotSheet& sheet, const std::filesystem::path& filePath)
{
  if (!m_filePath.empty() && m_filePath != filePath)
  {
    HotspotEditorRegistry::instance().unregisterOpenSheet(m_filePath, window());
  }
  m_filePath = filePath;
  m_undoStack->clear();
  prunePreviewCacheForSheet(sheet);
  m_lastPreviewSignature.clear();
  applySheetSnapshot(sheet);
  m_undoStack->setClean();
  setDirty(false);
  m_canvas->zoomToFit();
  emit filePathChanged(m_filePath);
  emit sheetTitleChanged(
    m_sheet.name.empty() ? tr("Untitled") : QString::fromStdString(m_sheet.name));
}

const mdl::HotspotSheet& HotspotSheetEditorWidget::sheet() const
{
  return m_sheet;
}

const std::filesystem::path& HotspotSheetEditorWidget::filePath() const
{
  return m_filePath;
}

bool HotspotSheetEditorWidget::isDirty() const
{
  return m_dirty;
}

QUndoStack* HotspotSheetEditorWidget::undoStack() const
{
  return m_undoStack;
}

HotspotSheetCanvas* HotspotSheetEditorWidget::canvas() const
{
  return m_canvas;
}

QListWidget* HotspotSheetEditorWidget::islandList() const
{
  return m_islandList;
}

void HotspotSheetEditorWidget::pushSheetEdit(
  const mdl::HotspotSheet& nextSheet, const QString& label)
{
  if (nextSheet == m_sheet)
  {
    return;
  }
  const auto before = m_sheet;
  m_undoStack->push(new HotspotSheetUndoCommand{
    [this](const mdl::HotspotSheet& snap) {
      auto merged = snap;
      merged.name = m_sheet.name;
      merged.tags = m_sheet.tags;
      merged.description = m_sheet.description;
      applySheetSnapshot(merged);
    },
    before,
    nextSheet,
    label});
}

void HotspotSheetEditorWidget::applySheetSnapshot(const mdl::HotspotSheet& sheet)
{
  m_sheet = sheet;
  m_canvas->setSheet(m_sheet);
  reloadPreviewImages();
  syncSheetPropertyFields();
  syncIslandList();
  syncIslandPropertyFields();
  updateValidationBanner();
}

void HotspotSheetEditorWidget::connectObservers()
{
  m_notifierConnection += m_document.documentWasLoadedNotifier.connect([this]() {
    invalidatePreviewCache();
    reloadPreviewImages();
  });
  m_notifierConnection += m_document.materialCollectionsDidChangeNotifier.connect([this]() {
    invalidatePreviewCache();
    reloadPreviewImages();
  });
}

void HotspotSheetEditorWidget::invalidatePreviewCache()
{
  m_previewImageCache.clear();
  m_previewCacheLru.clear();
  m_previewCacheBytes = 0;
  m_lastPreviewSignature.clear();
  m_cachedPalette.reset();
  m_paletteLoaded = false;
}

void HotspotSheetEditorWidget::prunePreviewCacheForSheet(const mdl::HotspotSheet& sheet)
{
  if (m_previewImageCache.empty())
  {
    return;
  }
  auto referenced = std::unordered_set<std::string>{};
  for (const auto& mat : sheet.materials)
  {
    if (!mat.empty())
    {
      referenced.insert(kdl::str_to_lower(mat));
    }
  }
  for (const auto& isl : sheet.islands)
  {
    if (!isl.sourceMaterial.empty())
    {
      referenced.insert(kdl::str_to_lower(isl.sourceMaterial));
    }
  }

  for (auto it = m_previewImageCache.begin(); it != m_previewImageCache.end();)
  {
    const auto sep = it->first.find('|');
    const auto matLower =
      (sep != std::string::npos) ? it->first.substr(sep + 1u) : it->first;
    if (!referenced.contains(matLower))
    {
      m_previewCacheBytes -= std::min(m_previewCacheBytes, it->second.byteSize);
      m_previewCacheLru.erase(it->second.lruIt);
      it = m_previewImageCache.erase(it);
    }
    else
    {
      ++it;
    }
  }
}

const std::optional<mdl::Palette>& HotspotSheetEditorWidget::cachedPalette()
{
  if (!m_paletteLoaded)
  {
    const auto& map = m_document.map();
    m_cachedPalette =
      mdl::loadGamePalette(map.gameFileSystem(), map.gameInfo().gameConfig.materialConfig);
    m_paletteLoaded = true;
  }
  return m_cachedPalette;
}

HotspotSheetEditorWidget::LoadedPreviewImage
HotspotSheetEditorWidget::loadCachedPreviewImage(
  const std::string& materialName, const std::string& chStr)
{
  if (materialName.empty())
  {
    return {};
  }
  const auto cacheKey = chStr + "|" + kdl::str_to_lower(materialName);
  if (const auto it = m_previewImageCache.find(cacheKey); it != m_previewImageCache.end())
  {
    m_previewCacheLru.splice(m_previewCacheLru.begin(), m_previewCacheLru, it->second.lruIt);
    return LoadedPreviewImage{
      it->second.image, it->second.nativeWidth, it->second.nativeHeight};
  }

  constexpr int MaxPreviewDim = 2048;
  constexpr size_t MaxPreviewCacheBytes = 128u * 1024u * 1024u;
  constexpr size_t MaxPreviewCacheEntries = 64u;

  auto result = QImage{};
  int nativeW = 0;
  int nativeH = 0;
  const auto& map = m_document.map();
  const auto& matMgr = map.materialManager();
  if (const auto* mat = matMgr.material(materialName))
  {
    const auto& matCfg = map.gameInfo().gameConfig.materialConfig;
    if (const auto loaded = mdl::loadMaterialPbrChannelImage(
          *mat, map.gameFileSystem(), chStr, &matCfg, cachedPalette()))
    {
      nativeW = static_cast<int>(loaded->width);
      nativeH = static_cast<int>(loaded->height);
      result = toQImage(*loaded);
      if (
        !result.isNull()
        && (result.width() > MaxPreviewDim || result.height() > MaxPreviewDim))
      {
        result = result.scaled(
          MaxPreviewDim, MaxPreviewDim, Qt::KeepAspectRatio, Qt::SmoothTransformation);
      }
    }
  }

  const size_t entryBytes =
    result.isNull() ? 0u : static_cast<size_t>(std::max<qsizetype>(0, result.sizeInBytes()));
  m_previewCacheLru.push_front(cacheKey);
  m_previewImageCache.emplace(
    cacheKey,
    CachedPreviewEntry{result, nativeW, nativeH, entryBytes, m_previewCacheLru.begin()});
  m_previewCacheBytes += entryBytes;

  const auto needsEvict = [&]() {
    return m_previewImageCache.size() > MaxPreviewCacheEntries
           || (m_previewCacheBytes > MaxPreviewCacheBytes && m_previewImageCache.size() > 1u);
  };
  if (needsEvict())
  {
    // Pin materials referenced by the currently open sheet on this channel so loose
    // sheets with many large sources do not thrash cache entries held by the canvas.
    auto activeKeys = std::unordered_set<std::string>{cacheKey};
    for (const auto& m : m_sheet.materials)
    {
      if (!m.empty())
      {
        activeKeys.insert(chStr + "|" + kdl::str_to_lower(m));
      }
    }
    if (m_sheet.looseMode)
    {
      for (const auto& isl : m_sheet.islands)
      {
        if (!isl.sourceMaterial.empty())
        {
          activeKeys.insert(chStr + "|" + kdl::str_to_lower(isl.sourceMaterial));
        }
      }
    }

    auto it = m_previewCacheLru.end();
    while (it != m_previewCacheLru.begin() && needsEvict())
    {
      --it;
      if (activeKeys.contains(*it))
      {
        continue;
      }
      if (const auto evIt = m_previewImageCache.find(*it);
          evIt != m_previewImageCache.end())
      {
        m_previewCacheBytes -= std::min(m_previewCacheBytes, evIt->second.byteSize);
        m_previewImageCache.erase(evIt);
      }
      it = m_previewCacheLru.erase(it);
    }
  }

  return LoadedPreviewImage{std::move(result), nativeW, nativeH};
}

void HotspotSheetEditorWidget::reloadPreviewImages()
{
  const auto channel =
    static_cast<HotspotPreviewChannel>(m_channelCombo->currentData().toInt());
  const auto chStr = channelName(channel);

  // Build preview signature so micro-edits (move/resize/tag/weight/seed) that do not
  // alter referenced materials or channel skip redundant image reloads and repaints.
  auto signature = chStr;
  signature += m_sheet.looseMode ? "|L|" : "|A|";
  auto uniqueLooseMats = std::vector<std::string>{};
  if (!m_sheet.looseMode)
  {
    if (!m_sheet.materials.empty())
    {
      signature += kdl::str_to_lower(m_sheet.materials.front());
    }
  }
  else
  {
    auto seen = std::unordered_set<std::string>{};
    for (const auto& island : m_sheet.islands)
    {
      if (!island.sourceMaterial.empty() && seen.insert(island.sourceMaterial).second)
      {
        uniqueLooseMats.push_back(island.sourceMaterial);
      }
    }
    auto sortedMats = uniqueLooseMats;
    std::ranges::sort(sortedMats);
    for (const auto& mat : sortedMats)
    {
      signature += mat;
      signature.push_back('\n');
    }
  }

  if (signature == m_lastPreviewSignature)
  {
    return;
  }
  m_lastPreviewSignature = std::move(signature);

  // Only load and draw a full-sheet base image for single-source or baked atlas sheets.
  // Loose multi-source sheets render only per-region sourceMaterial images so deleting a
  // region never leaves a stretched base texture across the entire sheet.
  auto baseLoaded = LoadedPreviewImage{};
  if (!m_sheet.looseMode && !m_sheet.materials.empty())
  {
    baseLoaded = loadCachedPreviewImage(m_sheet.materials.front(), chStr);
  }
  m_canvas->setBaseImage(
    baseLoaded.image, QSize{baseLoaded.nativeWidth, baseLoaded.nativeHeight});

  auto regionImages = std::unordered_map<std::string, QImage>{};
  auto regionNativeSizes = std::unordered_map<std::string, QSize>{};
  if (m_sheet.looseMode)
  {
    for (const auto& matName : uniqueLooseMats)
    {
      if (auto loaded = loadCachedPreviewImage(matName, chStr); !loaded.image.isNull())
      {
        regionNativeSizes.emplace(matName, QSize{loaded.nativeWidth, loaded.nativeHeight});
        regionImages.emplace(matName, std::move(loaded.image));
      }
    }
  }
  m_canvas->setRegionImages(std::move(regionImages), std::move(regionNativeSizes));
}

void HotspotSheetEditorWidget::syncIslandList()
{
  const auto blocker = QSignalBlocker{m_islandList};
  const auto& sel = m_canvas->selectedIslandIds();

  bool sameOrder = m_islandList->count() == static_cast<int>(m_sheet.islands.size());
  if (sameOrder)
  {
    for (size_t i = 0; i < m_sheet.islands.size(); ++i)
    {
      const auto* item = m_islandList->item(static_cast<int>(i));
      if (!item || item->data(Qt::UserRole).toUInt() != m_sheet.islands[i].id)
      {
        sameOrder = false;
        break;
      }
    }
  }

  if (sameOrder)
  {
    for (size_t i = 0; i < m_sheet.islands.size(); ++i)
    {
      const auto& island = m_sheet.islands[i];
      auto* item = m_islandList->item(static_cast<int>(i));
      const auto text = !island.name.empty()
                          ? QString::fromStdString(island.name)
                          : QString{"Region %1"}.arg(island.id);
      if (item->text() != text)
      {
        item->setText(text);
      }
      const bool shouldSelect = sel.contains(island.id);
      if (item->isSelected() != shouldSelect)
      {
        item->setSelected(shouldSelect);
      }
    }
    return;
  }

  m_islandList->clear();
  for (const auto& island : m_sheet.islands)
  {
    const auto text = !island.name.empty()
                        ? QString::fromStdString(island.name)
                        : QString{"Region %1"}.arg(island.id);
    auto* item = new QListWidgetItem{text};
    item->setFlags(item->flags() | Qt::ItemIsEditable);
    item->setData(Qt::UserRole, static_cast<unsigned int>(island.id));
    m_islandList->addItem(item);
    if (sel.contains(island.id))
    {
      item->setSelected(true);
    }
  }
}

void HotspotSheetEditorWidget::syncIslandPropertyFields()
{
  const auto& sel = m_canvas->selectedIslandIds();
  auto selected = std::vector<const mdl::HotspotIsland*>{};
  for (const auto& island : m_sheet.islands)
  {
    if (sel.contains(island.id))
    {
      selected.push_back(&island);
    }
  }

  const bool hasSel = !selected.empty();
  const bool single = selected.size() == 1u;
  const bool anyPolygon = std::ranges::any_of(
    selected, [](const auto* isl) { return isl->isPolygon(); });
  m_deleteBtn->setEnabled(hasSel);
  m_splitBtn->setEnabled(single && !anyPolygon);

  m_islandName->setEnabled(hasSel);
  m_islandTag->setEnabled(hasSel);
  m_islandX->setEnabled(single);
  m_islandY->setEnabled(single);
  m_islandW->setEnabled(single && !anyPolygon);
  m_islandH->setEnabled(single && !anyPolygon);
  m_islandWorldW->setEnabled(single);
  m_islandWorldH->setEnabled(single);
  m_islandKind->setEnabled(hasSel && !anyPolygon);
  m_islandTurns->setEnabled(hasSel);
  m_islandMirror->setEnabled(hasSel);
  m_islandWeight->setEnabled(hasSel);
  m_islandSeed->setEnabled(single);
  m_islandShuffleSeedBtn->setEnabled(hasSel);
  m_seedEdited = false;

  if (!hasSel)
  {
    m_islandSourceMatLabel->setText(tr("—"));
    m_islandFitLabel->setText(tr("—"));
    return;
  }

  const auto b1 = QSignalBlocker{m_islandName};
  const auto b2 = QSignalBlocker{m_islandTag};
  const auto b3 = QSignalBlocker{m_islandX};
  const auto b4 = QSignalBlocker{m_islandY};
  const auto b5 = QSignalBlocker{m_islandW};
  const auto b6 = QSignalBlocker{m_islandH};
  const auto b7 = QSignalBlocker{m_islandWorldW};
  const auto b8 = QSignalBlocker{m_islandWorldH};
  const auto b9 = QSignalBlocker{m_islandKind};
  const auto b10 = QSignalBlocker{m_islandTurns};
  const auto b11 = QSignalBlocker{m_islandMirror};
  const auto b12 = QSignalBlocker{m_islandWeight};
  const auto b13 = QSignalBlocker{m_islandSeed};

  const auto* first = selected.front();
  const bool sameName = std::ranges::all_of(
    selected, [&](const auto* is) { return is->name == first->name; });
  const bool sameTag = std::ranges::all_of(
    selected, [&](const auto* is) { return is->tag == first->tag; });

  m_islandName->setText(sameName ? QString::fromStdString(first->name) : QString{});
  m_islandName->setPlaceholderText(sameName ? QString{} : tr("*multi*"));
  m_islandTag->setText(sameTag ? QString::fromStdString(first->tag) : QString{});
  m_islandTag->setPlaceholderText(sameTag ? QString{} : tr("*multi*"));

  m_islandX->setValue(first->x);
  m_islandY->setValue(first->y);
  m_islandW->setValue(first->width);
  m_islandH->setValue(first->height);
  m_islandWorldW->setValue(first->worldWidth);
  m_islandWorldH->setValue(first->worldHeight);
  m_islandKind->setCurrentIndex(
    m_islandKind->findData(static_cast<int>(first->kind)));
  m_islandTurns->setChecked(first->allowTurns);
  m_islandMirror->setChecked(first->allowMirror);
  m_islandWeight->setValue(first->weight);
  m_islandSeed->setValue(
    static_cast<int>(std::min<uint32_t>(first->seed, 0x7FFFFFFFu)));

  // Source material & fit indicator (D28: mapper assigns textures that fit; surface fit status)
  const auto& srcMatName = !first->sourceMaterial.empty() ? first->sourceMaterial
                           : !m_sheet.materials.empty()   ? m_sheet.materials.front()
                                                          : std::string{};
  m_islandSourceMatLabel->setText(
    srcMatName.empty() ? tr("(none)") : QString::fromStdString(srcMatName));

  if (const auto* mat = m_document.map().materialManager().material(srcMatName);
      mat && mat->texture())
  {
    const auto sz = mat->texture()->sizef();
    const int tw = static_cast<int>(std::lround(sz.x()));
    const int th = static_cast<int>(std::lround(sz.y()));
    const bool lightSurface = palette().color(QPalette::Window).lightness() >= 128;
    const auto fit = mdl::checkRegionImageFit(*first, tw, th);
    if (fit == mdl::HotspotRegionFit::ExceedsRegion)
    {
      m_islandFitLabel->setText(
        tr("Exceeds region (%1x%2 > %3x%4) — not resized").arg(tw).arg(th).arg(first->width).arg(first->height));
      m_islandFitLabel->setStyleSheet(
        lightSurface ? QStringLiteral("color: #7A4C00;") : QStringLiteral("color: #e5c07b;"));
    }
    else if (fit == mdl::HotspotRegionFit::SmallerThanRegion)
    {
      m_islandFitLabel->setText(tr("Fits (%1x%2 inside %3x%4)").arg(tw).arg(th).arg(first->width).arg(first->height));
      m_islandFitLabel->setStyleSheet(
        lightSurface ? QStringLiteral("color: #1B662A;") : QStringLiteral("color: #98c379;"));
    }
    else
    {
      m_islandFitLabel->setText(tr("Exact fit (%1x%2)").arg(tw).arg(th));
      m_islandFitLabel->setStyleSheet(
        lightSurface ? QStringLiteral("color: #1B662A;") : QStringLiteral("color: #98c379;"));
    }
  }
  else
  {
    m_islandFitLabel->setText(tr("—"));
    m_islandFitLabel->setStyleSheet("");
  }
}

void HotspotSheetEditorWidget::syncSheetPropertyFields()
{
  const auto b1 = QSignalBlocker{m_materialsEdit};
  const auto b2 = QSignalBlocker{m_layoutCombo};
  const auto b3 = QSignalBlocker{m_densitySpin};
  const auto b4 = QSignalBlocker{m_toleranceSpin};
  const auto b5 = QSignalBlocker{m_snapSpin};
  const auto b6 = QSignalBlocker{m_insetSpin};

  m_materialsEdit->setText(joinMaterials(m_sheet.materials));

  const int customIdx = m_layoutCombo->findData(CustomLayoutPresetData);
  if (const auto preset = mdl::hotspotLayoutPresetForSize(m_sheet.imageWidth, m_sheet.imageHeight))
  {
    if (customIdx >= 0)
    {
      m_layoutCombo->removeItem(customIdx);
    }
    m_layoutCombo->setCurrentIndex(m_layoutCombo->findData(static_cast<int>(*preset)));
  }
  else
  {
    const auto customLabel =
      tr("Custom (%1 x %2)").arg(m_sheet.imageWidth).arg(m_sheet.imageHeight);
    if (customIdx >= 0)
    {
      m_layoutCombo->setItemText(customIdx, customLabel);
      m_layoutCombo->setCurrentIndex(customIdx);
    }
    else
    {
      m_layoutCombo->insertItem(0, customLabel, CustomLayoutPresetData);
      m_layoutCombo->setCurrentIndex(0);
    }
  }

  m_densitySpin->setValue(m_sheet.density);
  m_toleranceSpin->setValue(m_sheet.tolerance);
  m_snapSpin->setValue(m_sheet.snap);
  m_insetSpin->setValue(m_sheet.inset);

  {
    const auto bx = QSignalBlocker{m_islandX};
    const auto by = QSignalBlocker{m_islandY};
    const auto bw = QSignalBlocker{m_islandW};
    const auto bh = QSignalBlocker{m_islandH};
    m_islandX->setMaximum(std::max(0, m_sheet.imageWidth - 1));
    m_islandY->setMaximum(std::max(0, m_sheet.imageHeight - 1));
    m_islandW->setMaximum(std::max(1, m_sheet.imageWidth));
    m_islandH->setMaximum(std::max(1, m_sheet.imageHeight));
  }

  m_saveLooseBtn->setText(
    m_sheet.looseMode ? tr("Save Loose Sheet") : tr("Save Sheet"));
  m_repackBtn->setVisible(m_sheet.looseMode);
  m_repackBtn->setEnabled(m_sheet.looseMode && !m_sheet.islands.empty());
}

void HotspotSheetEditorWidget::updateValidationBanner()
{
  const auto errors =
    mdl::validateHotspotSheet(m_sheet, &m_document.map().materialManager());
  if (errors.empty())
  {
    m_validationLabel->clear();
    m_validationLabel->setVisible(false);
  }
  else
  {
    auto joined = QString{};
    for (size_t i = 0; i < errors.size(); ++i)
    {
      if (i > 0)
      {
        joined += "\n";
      }
      joined += "• " + QString::fromStdString(errors[i]);
    }
    m_validationLabel->setText(joined);
    m_validationLabel->setVisible(true);
  }
}

void HotspotSheetEditorWidget::setDirty(const bool dirty)
{
  if (m_dirty != dirty)
  {
    m_dirty = dirty;
    emit dirtyStateChanged(m_dirty);
  }
}

void HotspotSheetEditorWidget::triggerBakeCompletionPulse()
{
  m_bakePulseBar->setValue(100);
  m_bakePulseBar->setVisible(true);
  m_bakePulseAnim->stop();
  m_bakePulseAnim->start();
}

void HotspotSheetEditorWidget::onIslandPropertyEdited()
{
  const auto& sel = m_canvas->selectedIslandIds();
  if (sel.empty())
  {
    return;
  }

  auto next = m_sheet;
  const int snap = std::max(1, next.snap);
  for (auto& island : next.islands)
  {
    if (!sel.contains(island.id))
    {
      continue;
    }
    if (!m_islandName->text().isEmpty())
    {
      island.name = m_islandName->text().toStdString();
    }
    if (sel.size() == 1u || !m_islandTag->text().isEmpty())
    {
      island.tag = m_islandTag->text().toStdString();
    }
    if (sel.size() == 1u)
    {
      const int newX = std::clamp(
        mdl::snapTexelCoord(m_islandX->value(), snap),
        0,
        std::max(0, next.imageWidth - island.width));
      const int newY = std::clamp(
        mdl::snapTexelCoord(m_islandY->value(), snap),
        0,
        std::max(0, next.imageHeight - island.height));
      translateHotspotIsland(island, newX, newY);
      if (!island.isPolygon())
      {
        island.width = std::max(snap, mdl::snapTexelCoord(m_islandW->value(), snap));
        island.height = std::max(snap, mdl::snapTexelCoord(m_islandH->value(), snap));
      }
      island.worldWidth = m_islandWorldW->value();
      island.worldHeight = m_islandWorldH->value();
    }
    if (!island.isPolygon())
    {
      island.kind = static_cast<mdl::HotspotIslandKind>(m_islandKind->currentData().toInt());
    }
    island.allowTurns = m_islandTurns->isChecked();
    island.allowMirror = m_islandMirror->isChecked();
    island.weight = m_islandWeight->value();
  }
  pushSheetEdit(next, tr("Edit Region Properties"));
}

void HotspotSheetEditorWidget::onSheetPropertyEdited()
{
  auto next = m_sheet;
  next.materials.clear();
  for (const auto& raw : kdl::str_split(m_materialsEdit->text().toStdString(), ";"))
  {
    auto trimmed = kdl::str_trim(raw);
    if (!trimmed.empty())
    {
      next.materials.push_back(std::move(trimmed));
    }
  }
  const int layoutData = m_layoutCombo->currentData().toInt();
  if (layoutData >= 0)
  {
    const auto preset = static_cast<mdl::HotspotLayoutPreset>(layoutData);
    const auto dims = mdl::hotspotLayoutDimensions(preset);
    next.imageWidth = dims.x();
    next.imageHeight = dims.y();
  }
  next.density = m_densitySpin->value();
  next.tolerance = m_toleranceSpin->value();
  next.snap = std::max(1, m_snapSpin->value());
  next.inset = std::max(0, m_insetSpin->value());
  pushSheetEdit(next, tr("Edit Sheet Settings"));
}

void HotspotSheetEditorWidget::onNudgeIslands(
  const int dx, const int dy, const bool duplicate)
{
  const auto& sel = m_canvas->selectedIslandIds();
  if (sel.empty())
  {
    return;
  }

  auto next = m_sheet;
  auto newSel = std::unordered_set<uint32_t>{};
  if (duplicate)
  {
    for (const auto& orig : m_sheet.islands)
    {
      if (!sel.contains(orig.id))
      {
        continue;
      }
      auto copy = orig;
      copy.id = next.nextIslandId++;
      copy.seed = mdl::generateRandomHotspotSeed();
      const int newX =
        std::clamp(orig.x + dx, 0, std::max(0, next.imageWidth - orig.width));
      const int newY =
        std::clamp(orig.y + dy, 0, std::max(0, next.imageHeight - orig.height));
      translateHotspotIsland(copy, newX, newY);
      newSel.insert(copy.id);
      next.islands.push_back(std::move(copy));
    }
    pushSheetEdit(next, tr("Duplicate & Nudge Regions"));
    m_canvas->setSelectedIslandIds(newSel);
    syncIslandList();
    syncIslandPropertyFields();
  }
  else
  {
    for (auto& island : next.islands)
    {
      if (!sel.contains(island.id))
      {
        continue;
      }
      const int newX =
        std::clamp(island.x + dx, 0, std::max(0, next.imageWidth - island.width));
      const int newY =
        std::clamp(island.y + dy, 0, std::max(0, next.imageHeight - island.height));
      translateHotspotIsland(island, newX, newY);
    }
    pushSheetEdit(next, tr("Nudge Regions"));
  }
}

void HotspotSheetEditorWidget::onSetSelectedKind(const mdl::HotspotIslandKind kind)
{
  const auto& sel = m_canvas->selectedIslandIds();
  if (sel.empty())
  {
    return;
  }
  auto next = m_sheet;
  for (auto& island : next.islands)
  {
    if (!sel.contains(island.id) || island.isPolygon())
    {
      continue;
    }
    island.kind = kind;
    if (kind == mdl::HotspotIslandKind::TrimU)
    {
      island.x = 0;
      island.width = next.imageWidth;
    }
    else if (kind == mdl::HotspotIslandKind::TrimV)
    {
      island.y = 0;
      island.height = next.imageHeight;
    }
  }
  pushSheetEdit(next, tr("Set Region Kind"));
}

void HotspotSheetEditorWidget::duplicateSelectedIslands()
{
  onNudgeIslands(m_sheet.snap, m_sheet.snap, true);
}

void HotspotSheetEditorWidget::deleteSelectedIslands()
{
  const auto& sel = m_canvas->selectedIslandIds();
  if (sel.empty())
  {
    return;
  }
  auto next = m_sheet;
  std::erase_if(next.islands, [&](const auto& is) { return sel.contains(is.id); });
  pruneUnusedLooseMaterials(next);
  pushSheetEdit(next, tr("Delete Regions"));
  m_canvas->setSelectedIslandIds({});
  syncIslandList();
  syncIslandPropertyFields();
}

void HotspotSheetEditorWidget::splitSelectedIsland()
{
  const auto& sel = m_canvas->selectedIslandIds();
  if (sel.size() != 1u)
  {
    return;
  }
  const uint32_t targetId = *sel.begin();
  const auto it = std::ranges::find_if(
    m_sheet.islands, [&](const auto& is) { return is.id == targetId; });
  if (it == m_sheet.islands.end() || it->isPolygon())
  {
    return;
  }

  const auto origPreview = *it;
  const int previewSnap = std::max(1, m_sheet.snap);
  const int maxCols = std::min(32, std::max(1, origPreview.width / previewSnap));
  const int maxRows = std::min(32, std::max(1, origPreview.height / previewSnap));
  if (maxCols * maxRows <= 1)
  {
    QMessageBox::information(
      this,
      tr("Split Region"),
      tr("This region is too small to split at the current grid snap (%1 px).")
        .arg(previewSnap));
    return;
  }

  auto* dlg = new QDialog{this};
  const auto dlgGuard = QPointer<QDialog>{dlg};
  dlg->setWindowTitle(tr("Split Region into Rows & Columns"));
  auto* rowsSpin = new QSpinBox{};
  rowsSpin->setRange(1, maxRows);
  rowsSpin->setValue(std::min(2, maxRows));
  const auto rowsGuard = QPointer<QSpinBox>{rowsSpin};
  auto* colsSpin = new QSpinBox{};
  colsSpin->setRange(1, maxCols);
  colsSpin->setValue(std::min(2, maxCols));
  const auto colsGuard = QPointer<QSpinBox>{colsSpin};
  auto* form = new QFormLayout{};
  form->addRow(tr("Rows"), rowsSpin);
  form->addRow(tr("Columns"), colsSpin);
  auto* btns = new QDialogButtonBox{QDialogButtonBox::Ok | QDialogButtonBox::Cancel};
  connect(btns, &QDialogButtonBox::accepted, dlg, &QDialog::accept);
  connect(btns, &QDialogButtonBox::rejected, dlg, &QDialog::reject);
  auto* lay = new QVBoxLayout{dlg};
  lay->addLayout(form);
  lay->addWidget(btns);
  const auto self = QPointer<HotspotSheetEditorWidget>{this};
  const int res = dlg->exec();
  int rows = 0;
  int cols = 0;
  const bool accepted =
    res == QDialog::Accepted && dlgGuard && self && rowsGuard && colsGuard;
  if (accepted)
  {
    rows = rowsGuard->value();
    cols = colsGuard->value();
  }
  if (dlgGuard)
  {
    delete dlgGuard.data();
  }
  if (!accepted)
  {
    return;
  }

  if (rows * cols <= 1)
  {
    return;
  }

  const auto freshIt = std::ranges::find_if(
    m_sheet.islands, [&](const auto& is) { return is.id == targetId; });
  if (freshIt == m_sheet.islands.end() || freshIt->isPolygon())
  {
    return;
  }

  const auto orig = *freshIt;
  const int snap = std::max(1, m_sheet.snap);
  const int effCols = std::min(cols, std::max(1, orig.width / snap));
  const int effRows = std::min(rows, std::max(1, orig.height / snap));
  if (effCols * effRows <= 1)
  {
    return;
  }

  auto xs = std::vector<int>(static_cast<size_t>(effCols + 1), orig.x);
  const int unitsX = orig.width / snap;
  for (int c = 0; c < effCols; ++c)
  {
    xs[static_cast<size_t>(c)] = orig.x + (unitsX * c / effCols) * snap;
  }
  xs[static_cast<size_t>(effCols)] = orig.x + orig.width;

  auto ys = std::vector<int>(static_cast<size_t>(effRows + 1), orig.y);
  const int unitsY = orig.height / snap;
  for (int r = 0; r < effRows; ++r)
  {
    ys[static_cast<size_t>(r)] = orig.y + (unitsY * r / effRows) * snap;
  }
  ys[static_cast<size_t>(effRows)] = orig.y + orig.height;

  auto next = m_sheet;
  uint32_t maxExistingId = 0u;
  for (const auto& is : next.islands)
  {
    maxExistingId = std::max(maxExistingId, is.id);
  }
  next.nextIslandId = std::max(next.nextIslandId, maxExistingId + 1u);
  std::erase_if(next.islands, [&](const auto& is) { return is.id == targetId; });
  auto newSel = std::unordered_set<uint32_t>{};

  for (int r = 0; r < effRows; ++r)
  {
    const int y = ys[static_cast<size_t>(r)];
    const int h = ys[static_cast<size_t>(r + 1)] - y;
    for (int c = 0; c < effCols; ++c)
    {
      const int x = xs[static_cast<size_t>(c)];
      const int w = xs[static_cast<size_t>(c + 1)] - x;
      if (
        w <= 0 || h <= 0 || x < orig.x || y < orig.y || x + w > orig.x + orig.width
        || y + h > orig.y + orig.height || x + w > next.imageWidth
        || y + h > next.imageHeight)
      {
        continue;
      }
      auto child = orig;
      child.id = next.nextIslandId++;
      child.seed = mdl::generateRandomHotspotSeed();
      child.x = x;
      child.y = y;
      child.width = w;
      child.height = h;
      child.worldWidth = 0.0;
      child.worldHeight = 0.0;
      child.name = orig.name + "_" + std::to_string(r + 1) + "_" + std::to_string(c + 1);
      newSel.insert(child.id);
      next.islands.push_back(std::move(child));
    }
  }

  if (newSel.empty())
  {
    return;
  }

  pushSheetEdit(next, tr("Split Region"));
  m_canvas->setSelectedIslandIds(newSel);
  syncIslandList();
  syncIslandPropertyFields();
}

void HotspotSheetEditorWidget::zoomToFit()
{
  m_canvas->zoomToFit();
}

void HotspotSheetEditorWidget::closeMultiSourceBrowser()
{
  if (m_multiSourceBrowserWindow)
  {
    delete m_multiSourceBrowserWindow.data();
    m_multiSourceBrowserWindow = nullptr;
  }
}

void HotspotSheetEditorWidget::openMultiSourceBrowser()
{
  if (m_multiSourceBrowserWindow)
  {
    m_multiSourceBrowserWindow->show();
    m_multiSourceBrowserWindow->raise();
    m_multiSourceBrowserWindow->activateWindow();
    return;
  }

  auto* pickerWin = new QWidget{nullptr, Qt::Window};
  pickerWin->setAttribute(Qt::WA_DeleteOnClose);
  pickerWin->setWindowTitle(tr("Multi-Source Material Picker"));
  constexpr int PickerW = 440;
  constexpr int PickerH = 580;
  pickerWin->resize(PickerW, PickerH);

  auto* layout = new QVBoxLayout{pickerWin};
  auto* hint = new QLabel{tr(
    "Double-click a material, drag it onto the canvas, or click '+ Add Selected' to add "
    "it into the next open 64-texel snapped slot.")};
  hint->setWordWrap(true);
  auto* browser =
    new MaterialBrowser{m_appController, m_document, MaterialBrowserScope::Regular};
  browser->setDndEnabled(true);

  auto* addSelectedBtn = new QPushButton{tr("+ Add Selected")};
  addSelectedBtn->setEnabled(browser->selectedMaterial() != nullptr);
  connect(
    browser,
    &MaterialBrowser::materialSelected,
    addSelectedBtn,
    [addSelectedBtn](const gl::Material* mat) {
      addSelectedBtn->setEnabled(mat != nullptr);
    });
  connect(
    browser,
    &MaterialBrowser::materialActivated,
    this,
    [this](const gl::Material* mat) {
      if (mat)
      {
        addMaterialAsPackedRegion(mat->name());
      }
    });
  connect(addSelectedBtn, &QPushButton::clicked, this, [this, browser]() {
    if (const auto* mat = browser->selectedMaterial())
    {
      addMaterialAsPackedRegion(mat->name());
    }
  });

  auto* bottomRow = new QHBoxLayout{};
  bottomRow->addStretch();
  bottomRow->addWidget(addSelectedBtn);

  layout->addWidget(hint);
  layout->addWidget(browser, 1);
  layout->addLayout(bottomRow);

  auto* top = window();
  QScreen* screen = (top && top->screen()) ? top->screen() : QGuiApplication::primaryScreen();
  const auto avail = screen ? screen->availableGeometry() : QRect{0, 0, 1920, 1080};
  QPoint targetPos = avail.topLeft() + QPoint{48, 48};
  if (top && top->isVisible())
  {
    const auto topFrame = top->frameGeometry();
    int x = topFrame.right() + 12;
    if (x + PickerW > avail.right())
    {
      x = topFrame.left() - PickerW - 12;
    }
    x = std::clamp(x, avail.left() + 8, std::max(avail.left() + 8, avail.right() - PickerW));
    const int minY = avail.top() + 36;
    const int maxY = std::max(minY, avail.bottom() - PickerH);
    const int y = std::clamp(topFrame.top(), minY, maxY);
    targetPos = QPoint{x, y};
  }
  else
  {
    const int x = avail.left() + std::max(8, (avail.width() - PickerW) / 2);
    const int y = avail.top() + std::max(36, (avail.height() - PickerH) / 2);
    targetPos = QPoint{x, y};
  }
  pickerWin->move(targetPos);

  m_multiSourceBrowserWindow = pickerWin;
  pickerWin->show();
}

void HotspotSheetEditorWidget::addMaterialAsPackedRegion(const std::string& materialName)
{
  if (materialName.empty())
  {
    return;
  }

  if (!m_sheet.looseMode && !m_sheet.islands.empty())
  {
    QMessageBox::information(
      this,
      tr("Single-Source Hotspot Sheet"),
      tr("This sheet is in single-source cut-up mode with existing regions.\n"
         "Draw regions directly on the canvas to slice this texture, or start a "
         "Multi-Source sheet to combine multiple textures."));
    return;
  }

  const auto& map = m_document.map();
  const auto& matMgr = map.materialManager();
  int nw = 256;
  int nh = 256;
  if (const auto* mat = matMgr.material(materialName))
  {
    bool resolvedDims = false;
    if (const auto* tex = mat->texture())
    {
      const auto sz = tex->sizef();
      if (sz.x() > 1.0f && sz.y() > 1.0f)
      {
        nw = static_cast<int>(std::lround(sz.x()));
        nh = static_cast<int>(std::lround(sz.y()));
        resolvedDims = true;
      }
    }
    if (!resolvedDims)
    {
      const auto loaded = loadCachedPreviewImage(materialName, "colour");
      if (loaded.nativeWidth > 1 && loaded.nativeHeight > 1)
      {
        nw = loaded.nativeWidth;
        nh = loaded.nativeHeight;
      }
      else if (!loaded.image.isNull() && loaded.image.width() > 1 && loaded.image.height() > 1)
      {
        nw = loaded.image.width();
        nh = loaded.image.height();
      }
    }
  }

  uint32_t nextId = std::max<uint32_t>(1u, m_sheet.nextIslandId);
  for (const auto& existing : m_sheet.islands)
  {
    nextId = std::max(nextId, existing.id + 1u);
  }

  const auto slot = mdl::findFirstFreeHotspotSlot(
    m_sheet.islands,
    materialName,
    nw,
    nh,
    m_sheet.imageWidth,
    m_sheet.imageHeight,
    m_sheet.snap,
    m_sheet.density,
    nextId);

  if (!slot)
  {
    QMessageBox::warning(
      this,
      tr("Region Does Not Fit"),
      tr("'%1' (%2x%3) does not fit into the remaining space of this %4x%5 sheet.\n"
         "You can switch Layout & Size to 4096 x 4096 in Sheet Settings or click Re-pack All.")
        .arg(QString::fromStdString(materialName))
        .arg(nw)
        .arg(nh)
        .arg(m_sheet.imageWidth)
        .arg(m_sheet.imageHeight));
    return;
  }

  auto next = m_sheet;
  next.looseMode = true;
  next.islands.push_back(*slot);
  next.nextIslandId = slot->id + 1u;
  if (std::ranges::none_of(next.materials, [&](const auto& m) {
        return kdl::ci::str_is_equal(m, materialName);
      }))
  {
    next.materials.push_back(materialName);
  }
  pushSheetEdit(next, tr("Add Region"));
  m_canvas->setSelectedIslandIds({slot->id});
  syncIslandList();
  syncIslandPropertyFields();
}

void HotspotSheetEditorWidget::repackAllLooseRegions()
{
  if (!m_sheet.looseMode || m_sheet.islands.empty())
  {
    return;
  }

  auto sources = std::vector<mdl::HotspotPackSource>{};
  sources.reserve(m_sheet.islands.size());
  for (const auto& isl : m_sheet.islands)
  {
    sources.push_back(mdl::HotspotPackSource{isl.sourceMaterial, isl.width, isl.height});
  }

  const auto packed = mdl::packSourcesIntoHotspotLayout(
    sources,
    m_sheet.imageWidth,
    m_sheet.imageHeight,
    m_sheet.snap,
    m_sheet.inset,
    m_sheet.density,
    1u);
  if (!packed.unfittableMaterials.empty() || packed.islands.size() != m_sheet.islands.size())
  {
    QMessageBox::warning(
      this,
      tr("Re-pack Failed"),
      tr("Not all regions fit in the current %1x%2 sheet layout.")
        .arg(m_sheet.imageWidth)
        .arg(m_sheet.imageHeight));
    return;
  }

  auto next = m_sheet;
  uint32_t maxId = 0u;
  for (size_t i = 0; i < next.islands.size(); ++i)
  {
    if (next.islands[i].isPolygon())
    {
      translateHotspotIsland(next.islands[i], packed.islands[i].x, packed.islands[i].y);
    }
    else
    {
      next.islands[i].x = packed.islands[i].x;
      next.islands[i].y = packed.islands[i].y;
      next.islands[i].width = packed.islands[i].width;
      next.islands[i].height = packed.islands[i].height;
    }
    maxId = std::max(maxId, next.islands[i].id);
  }
  next.nextIslandId = std::max(next.nextIslandId, maxId + 1u);
  pushSheetEdit(next, tr("Re-pack Regions"));
}

void HotspotSheetEditorWidget::assignMaterialToIsland(
  const uint32_t islandId, const std::string& materialName)
{
  if (!m_sheet.looseMode || materialName.empty())
  {
    return;
  }
  auto next = m_sheet;
  bool found = false;
  for (auto& isl : next.islands)
  {
    if (isl.id == islandId)
    {
      isl.sourceMaterial = materialName;
      found = true;
      break;
    }
  }
  if (!found)
  {
    return;
  }
  pruneUnusedLooseMaterials(next);
  pushSheetEdit(next, tr("Assign Region Material"));
}

bool HotspotSheetEditorWidget::confirm4096AtlasBake(
  QWidget* parent, const int width, const int height)
{
  auto* box = new QMessageBox{parent};
  const auto boxGuard = QPointer<QMessageBox>{box};
  box->setIcon(QMessageBox::Warning);
  box->setWindowTitle(tr("Bake %1x%2 Unified Atlas?").arg(width).arg(height));
  box->setText(tr(
    "You selected a 4096-family unified atlas (%1x%2).\n\n"
    "Dangers & trade-offs:\n"
    "• A 4096 PBR atlas (Basecolor + Normal + RMAO) uses ~4× the VRAM of a 2048 sheet.\n"
    "• Scattered UV sampling across large atlases reduces texture cache reuse.\n\n"
    "Best use case: packing many small detail textures (256² / 512²) into one self-contained\n"
    "atlas material to collapse draw binds.")
                .arg(width)
                .arg(height));
  auto* stitchBtn = box->addButton(tr("Stitch"), QMessageBox::AcceptRole);
  box->addButton(QMessageBox::Cancel);
  box->setDefaultButton(QMessageBox::Cancel);
  box->exec();
  const bool accepted = boxGuard && boxGuard->clickedButton() == stitchBtn;
  if (boxGuard)
  {
    delete boxGuard.data();
  }
  return accepted;
}

bool HotspotSheetEditorWidget::saveLooseSheet(const bool saveAs)
{
  const auto errors =
    mdl::validateHotspotSheet(m_sheet, &m_document.map().materialManager());
  if (!errors.empty())
  {
    QMessageBox::warning(
      this,
      tr("Cannot Save Hotspot Sheet"),
      QString::fromStdString(errors.front()));
    return false;
  }

  auto sheetToSave = m_sheet;

  auto& lib = m_document.map().hotspotLibrary();
  auto opts = mdl::SaveHotspotOptions{};
  opts.name = sheetToSave.name;
  opts.tags = sheetToSave.tags;
  opts.description = sheetToSave.description;

  bool insideWriteRoot = false;
  if (!saveAs && !m_filePath.empty())
  {
    if (const auto rootOpt = lib.writeRoot())
    {
      auto ec = std::error_code{};
      const auto rel =
        std::filesystem::relative(m_filePath, lib.writeRootFor(*rootOpt), ec);
      if (!ec && !rel.empty() && !rel.is_absolute() && *rel.begin() != "..")
      {
        opts.category = rel.parent_path();
        if (opts.name.empty())
        {
          opts.name = rel.stem().string();
        }
        insideWriteRoot = true;
      }
    }
  }
  if (!insideWriteRoot)
  {
    const auto self = QPointer<HotspotSheetEditorWidget>{this};
    auto* dlg = new SaveHotspotDialog{lib, opts, window(), this};
    const auto dlgGuard = QPointer<SaveHotspotDialog>{dlg};
    const int res = dlg->exec();
    const bool accepted = res == QDialog::Accepted && dlgGuard && self;
    if (accepted)
    {
      opts = dlgGuard->options();
    }
    if (dlgGuard)
    {
      delete dlgGuard.data();
    }
    if (!accepted)
    {
      return false;
    }
  }

  auto saveRes = mdl::saveHotspotSheet(lib, sheetToSave, opts);
  if (saveRes.is_error())
  {
    QMessageBox::warning(
      this,
      tr("Save Failed"),
      QString::fromStdString(std::get<Error>(saveRes.error()).msg));
    return false;
  }

  const auto savedPath = saveRes.value();
  if (m_filePath != savedPath)
  {
    HotspotEditorRegistry::instance().unregisterOpenSheet(m_filePath, window());
    m_filePath = savedPath;
    HotspotEditorRegistry::instance().registerOpenSheet(m_filePath, window());
    emit filePathChanged(m_filePath);
  }
  m_sheet.name = opts.name;
  m_sheet.tags = opts.tags;
  m_sheet.description = opts.description;
  m_canvas->setSheet(m_sheet);
  m_undoStack->setClean();
  setDirty(false);
  emit sheetTitleChanged(QString::fromStdString(m_sheet.name));

  if (m_libraryController)
  {
    m_libraryController->noteOwnWrite(savedPath);
  }
  return true;
}

bool HotspotSheetEditorWidget::bakeUnifiedAtlas()
{
  const auto errors =
    mdl::validateHotspotSheet(m_sheet, &m_document.map().materialManager());
  if (!errors.empty())
  {
    QMessageBox::warning(
      this,
      tr("Cannot Bake Unified Atlas"),
      QString::fromStdString(errors.front()));
    return false;
  }

  const auto self = QPointer<HotspotSheetEditorWidget>{this};
  if (mdl::is4096FamilyLayout(m_sheet.imageWidth, m_sheet.imageHeight))
  {
    if (!confirm4096AtlasBake(this, m_sheet.imageWidth, m_sheet.imageHeight) || !self)
    {
      return false;
    }
  }

  auto& lib = m_document.map().hotspotLibrary();
  auto opts = mdl::SaveHotspotOptions{};
  opts.name = m_sheet.name.empty() ? "hotspot_atlas" : m_sheet.name;
  opts.tags = m_sheet.tags;
  opts.description = m_sheet.description;

  auto* dlg = new SaveHotspotDialog{lib, opts, window(), this};
  const auto dlgGuard = QPointer<SaveHotspotDialog>{dlg};
  dlg->setWindowTitle(tr("Bake Unified Atlas & Save Hotspot Sheet"));
  const int res = dlg->exec();
  const bool accepted = res == QDialog::Accepted && dlgGuard && self;
  if (accepted)
  {
    opts = dlgGuard->options();
  }
  if (dlgGuard)
  {
    delete dlgGuard.data();
  }
  if (!accepted)
  {
    return false;
  }

  const auto modDir = lib.modFolder();
  const auto baseOutDir =
    !modDir.empty() ? modDir
                    : (lib.writeRoot() ? lib.writeRootFor(*lib.writeRoot())
                                       : std::filesystem::temp_directory_path());
  const auto stem = sanitizeAtlasStem(opts.name);
  const auto atlasDeclName = "textures/hotspots/" + stem;

  const auto& matCfg = m_document.map().gameInfo().gameConfig.materialConfig;
  auto registeredMatName = atlasDeclName;
  if (!matCfg.root.empty())
  {
    const auto rootPrefix = kdl::str_to_lower(matCfg.root.generic_string()) + "/";
    if (kdl::str_to_lower(atlasDeclName).starts_with(rootPrefix))
    {
      registeredMatName = atlasDeclName.substr(rootPrefix.size());
    }
  }

  auto bakeOpts = mdl::HotspotAtlasBakeOptions{};
  bakeOpts.outputMaterialsDir = baseOutDir / "materials";
  bakeOpts.outputTexturesDir = baseOutDir;
  bakeOpts.materialName = atlasDeclName;
  bakeOpts.layoutWidth = m_sheet.imageWidth;
  bakeOpts.layoutHeight = m_sheet.imageHeight;
  bakeOpts.inset = m_sheet.inset;
  bakeOpts.materialConfig = &matCfg;
  bakeOpts.palette = cachedPalette();

  auto bakeRes = mdl::bakeHotspotAtlas(
    m_sheet, m_document.map().materialManager(), m_document.map().gameFileSystem(), bakeOpts);
  if (bakeRes.is_error())
  {
    QMessageBox::warning(
      this,
      tr("Atlas Bake Failed"),
      QString::fromStdString(std::get<Error>(bakeRes.error()).msg));
    return false;
  }

  auto bakedSheet = m_sheet;
  bakedSheet.looseMode = false;
  bakedSheet.materials = {registeredMatName};
  for (auto& island : bakedSheet.islands)
  {
    island.sourceMaterial.clear();
  }

  auto saveRes = mdl::saveHotspotSheet(lib, bakedSheet, opts);
  if (saveRes.is_error())
  {
    QMessageBox::warning(
      this,
      tr("Save Failed"),
      QString::fromStdString(std::get<Error>(saveRes.error()).msg));
    return false;
  }

  const auto savedPath = saveRes.value();
  if (m_filePath != savedPath)
  {
    HotspotEditorRegistry::instance().unregisterOpenSheet(m_filePath, window());
    m_filePath = savedPath;
    HotspotEditorRegistry::instance().registerOpenSheet(m_filePath, window());
    emit filePathChanged(m_filePath);
  }

  mdl::reloadMaterialCollections(m_document.map());
  invalidatePreviewCache();

  bakedSheet.name = opts.name;
  bakedSheet.tags = opts.tags;
  bakedSheet.description = opts.description;
  m_undoStack->clear();
  applySheetSnapshot(bakedSheet);
  m_undoStack->setClean();
  setDirty(false);
  emit sheetTitleChanged(QString::fromStdString(m_sheet.name));

  if (m_libraryController)
  {
    m_libraryController->noteOwnWrite(savedPath);
  }

  triggerBakeCompletionPulse();

  if (!bakeRes.value().warnings.empty())
  {
    auto warnText = QString{};
    for (const auto& w : bakeRes.value().warnings)
    {
      warnText += "• " + QString::fromStdString(w) + "\n";
    }
    QMessageBox::information(
      this, tr("Atlas Baked with Notes"), warnText.trimmed());
  }
  return true;
}

} // namespace tb::ui
