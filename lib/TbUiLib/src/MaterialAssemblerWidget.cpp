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

#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFontDatabase>
#include <QFormLayout>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QSpacerItem>
#include <QSplitter>
#include <QStackedWidget>
#include <QTabBar>
#include <QTimer>
#include <QToolButton>
#include <QUndoStack>
#include <QVBoxLayout>

#include "ui/MaterialAssemblerWidget.h"

#include "MaterialAssemblerWidget_local.h"

#include "mdl/GameConfig.h"
#include "mdl/GameInfo.h"
#include "mdl/HotspotLibrary.h"
#include "mdl/Map.h"
#include "mdl/Map_World.h"
#include "ui/AppController.h"
#include "ui/CollapsibleBlade.h"
#include "ui/ElidedLabel.h"
#include "ui/ElidingPushButton.h"
#include "ui/FloatSliderSpinBox.h"
#include "ui/ImageCurveWidget.h"
#include "ui/MapDocument.h"
#include "ui/MaterialAssemblerPreviewWidget.h"
#include "ui/MaterialAssemblerPreviewWindow.h"
#include "ui/QPathUtils.h"
#include "ui/QStyleUtils.h"
#include "ui/WidgetState.h"

#ifdef TB_ENABLE_LIT_PREVIEW
#include "SinkBridgeDiscovery.h"
#endif

#include "kd/string_format.h"

#include <utility>

namespace tb::ui
{
using namespace material_assembler_detail;

namespace
{

QDoubleSpinBox* makeFilterSpin(
  const double minVal,
  const double maxVal,
  const double step,
  const double initial,
  QWidget* parent)
{
  auto* spin = new QDoubleSpinBox{parent};
  spin->setRange(minVal, maxVal);
  spin->setSingleStep(step);
  spin->setDecimals(2);
  spin->setValue(initial);
  return spin;
}

void syncPreviewBridgeContext(
  MaterialAssemblerPreviewWidget* previewWidget, const mdl::Map& map)
{
  if (!previewWidget)
  {
    return;
  }
  auto ctx = MaterialPreviewBridgeContext{};
  ctx.gamePath = map.gamePath();
  const auto mods = mdl::enabledMods(map);
  if (!mods.empty())
  {
    ctx.fsGame = mods.back();
  }
#ifdef TB_ENABLE_LIT_PREVIEW
  ctx.engineCandidates = collectSinkBridgeEngineCandidates(map);
#endif
  previewWidget->setBridgeContext(std::move(ctx));
}

} // namespace

MaterialAssemblerWidget::MaterialAssemblerWidget(
  AppController& appController, MapDocument& document, QWidget* parent)
  : QWidget{parent}
  , m_appController{appController}
  , m_document{document}
  , m_undoStack{new QUndoStack{this}}
  , m_previewDebounce{new QTimer{this}}
{
  setAcceptDrops(true);
  m_undoStack->setUndoLimit(50);
  m_previewDebounce->setSingleShot(true);
  m_previewDebounce->setInterval(50);
  connect(m_previewDebounce, &QTimer::timeout, this, &MaterialAssemblerWidget::updatePreviewAndMtr);
  connect(m_undoStack, &QUndoStack::cleanChanged, this, [this](bool) {
    updateDirtyState();
  });

  createGui();
  connectObservers();
  refreshFolderList();
  syncUiFromSpec();
  updateWorkflowVisibility();
  updatePreviewAndMtr();
}

void MaterialAssemblerWidget::connectObservers()
{
  m_notifierConnection += m_document.documentWasLoadedNotifier.connect([this]() {
    syncPreviewBridgeContext(m_previewWidget, m_document.map());
    refreshFolderList();
  });
  m_notifierConnection += m_document.modsDidChangeNotifier.connect([this]() {
    syncPreviewBridgeContext(m_previewWidget, m_document.map());
    refreshFolderList();
  });
}

MaterialAssemblerWidget::~MaterialAssemblerWidget()
{
  if (m_undoStack)
  {
    m_undoStack->disconnect(this);
    m_undoStack->clear();
  }
  if (m_previewDebounce)
  {
    m_previewDebounce->stop();
  }
  if (m_previewPane && m_previewPane->parentWidget() == nullptr)
  {
    delete m_previewPane.data();
  }
}

bool MaterialAssemblerWidget::isSupportedMaterialImagePath(
  const std::filesystem::path& path)
{
  if (path.empty())
  {
    return false;
  }
  const auto ext = kdl::str_to_lower(path.extension().string());
  if (
    ext != ".png" && ext != ".tga" && ext != ".jpg" && ext != ".jpeg"
    && ext != ".dds" && ext != ".bmp" && ext != ".webp")
  {
    return false;
  }
  auto ec = std::error_code{};
  return std::filesystem::is_regular_file(path, ec);
}

const mdl::MaterialAssemblerSpec& MaterialAssemblerWidget::spec() const
{
  return m_spec;
}

const mdl::MaterialAssemblerImages& MaterialAssemblerWidget::images() const
{
  return m_images;
}

std::string MaterialAssemblerWidget::generatedMtrText() const
{
  return mdl::generateMaterialMtrText(m_spec, m_images.presence(m_spec));
}

bool MaterialAssemblerWidget::isDirty() const
{
  return m_dirty;
}

MaterialAssemblerPreviewWidget* MaterialAssemblerWidget::previewWidget() const
{
  return m_previewWidget;
}

QWidget* MaterialAssemblerWidget::previewPane() const
{
  return m_previewPane;
}

CollapsibleBladePane* MaterialAssemblerWidget::leftBladePane() const
{
  return m_leftBladePane;
}

CollapsibleBladePane* MaterialAssemblerWidget::rightBladePane() const
{
  return m_rightBladePane;
}

QUndoStack* MaterialAssemblerWidget::undoStack() const
{
  return m_undoStack;
}

void MaterialAssemblerWidget::setPreviewDockHost(MaterialAssemblerPreviewWindow* window)
{
  m_dockHost = window;
}

bool MaterialAssemblerWidget::isPreviewDocked() const
{
  return m_previewDocked;
}

void MaterialAssemblerWidget::setPreviewDocked(const bool docked)
{
  if (m_previewDocked == docked || !m_previewPane)
  {
    return;
  }

  // Keep the Sink Render Bridge preview session warm across the entire dock/undock
  // reparenting sequence, including previewDockedChanged() which shows/hides Window 2.
  struct ScopedReparentGuard
  {
    QPointer<MaterialAssemblerPreviewWidget> widget;
    explicit ScopedReparentGuard(MaterialAssemblerPreviewWidget* w)
      : widget{w}
    {
      if (widget)
      {
        widget->setReparenting(true);
      }
    }
    ~ScopedReparentGuard()
    {
      if (widget)
      {
        widget->setReparenting(false);
      }
    }
  };
  const auto reparentGuard = ScopedReparentGuard{m_previewWidget};

  if (docked)
  {
    if (m_dockHost)
    {
      if (m_dockHost->attachedPane() == m_previewPane)
      {
        m_dockHost->detachPane();
      }
      m_dockHost->hide();
    }
    m_previewPane->setParent(m_mainSplitter);
    m_mainSplitter->addWidget(m_previewPane);
    m_mainSplitter->setStretchFactor(0, 5);
    m_mainSplitter->setStretchFactor(1, 5);
    m_previewPane->show();
    m_previewDocked = true;
    if (m_leftBladePane)
    {
      m_leftBladePane->setCollapsible(true);
    }
  }
  else
  {
    if (!m_dockHost)
    {
      return;
    }
    if (m_leftBladePane)
    {
      m_leftBladePane->setCollapsible(false);
    }
    m_previewPane->setParent(nullptr);
    m_dockHost->attachPane(m_previewPane);
    m_previewDocked = false;
  }

  syncDockButtons();
  emit previewDockedChanged(m_previewDocked);
}

void MaterialAssemblerWidget::saveSplitterStates() const
{
  if (m_leftBladePane && m_previewDocked)
  {
    m_leftBladePane->saveCollapsedState();
  }
  if (m_rightBladePane)
  {
    m_rightBladePane->saveCollapsedState();
  }
  if (
    m_mainSplitter && m_previewDocked
    && (!m_leftBladePane || !m_leftBladePane->isCollapsed()))
  {
    saveWidgetState(m_mainSplitter);
  }
  if (m_previewSplitter && (!m_rightBladePane || !m_rightBladePane->isCollapsed()))
  {
    saveWidgetState(m_previewSplitter);
  }
}

void MaterialAssemblerWidget::restoreSplitterStates()
{
  if (m_mainSplitter && m_previewDocked)
  {
    restoreWidgetState(m_mainSplitter);
    if (m_leftBladePane)
    {
      m_leftBladePane->restoreCollapsedState();
    }
  }
  if (m_previewSplitter)
  {
    restoreWidgetState(m_previewSplitter);
    if (m_rightBladePane)
    {
      m_rightBladePane->restoreCollapsedState();
    }
  }
}

std::filesystem::path MaterialAssemblerWidget::resolveModRoot() const
{
  const auto& map = m_document.map();
  const auto& lib = map.hotspotLibrary();
  if (const auto modDir = lib.modFolder(); !modDir.empty())
  {
    return modDir;
  }
  if (const auto gamePath = map.gamePath(); !gamePath.empty())
  {
    const auto& defaultMod = map.gameInfo().gameConfig.fileSystemConfig.searchPath;
    if (!defaultMod.empty())
    {
      return gamePath / defaultMod;
    }
    return gamePath;
  }
  if (const auto root = lib.writeRoot())
  {
    return lib.writeRootFor(*root);
  }
  return std::filesystem::temp_directory_path();
}

std::string MaterialAssemblerWidget::registeredNameForDecl(
  const std::string& declPath) const
{
  const auto& matCfg = m_document.map().gameInfo().gameConfig.materialConfig;
  if (!matCfg.root.empty())
  {
    const auto rootPrefix = kdl::str_to_lower(matCfg.root.generic_string()) + "/";
    if (kdl::str_to_lower(declPath).starts_with(rootPrefix))
    {
      return declPath.substr(rootPrefix.size());
    }
  }
  return declPath;
}

void MaterialAssemblerWidget::createGui()
{
  m_mainSplitter = new QSplitter{Qt::Horizontal, this};
  m_mainSplitter->setObjectName("MaterialAssembler_Splitter");
  m_mainSplitter->setChildrenCollapsible(false);

  // ==================== LEFT PANE (Scrollable, no horizontal overflow) ====================
  auto* leftContent = new QWidget{};
  auto* leftLayout = new QVBoxLayout{leftContent};
  leftLayout->setContentsMargins(6, 6, 6, 6);
  leftLayout->setSpacing(8);

  // Top dock/undock control strip (CollapsibleBladePane provides the bold pane header)
  auto* leftHeaderBar = new QHBoxLayout{};
  leftHeaderBar->setContentsMargins(0, 0, 0, 0);
  m_leftDockToggleBtn = new QToolButton{leftContent};
  m_leftDockToggleBtn->setObjectName("MaterialAssembler_LeftDockToggle");
  m_leftDockToggleBtn->setCheckable(true);
  m_leftDockToggleBtn->setChecked(m_previewDocked);
  m_leftDockToggleBtn->setToolTip(
    tr("Switch between two independent windows and a single docked window (Ctrl+Shift+D)"));
  connect(m_leftDockToggleBtn, &QToolButton::clicked, this, [this](const bool checked) {
    setPreviewDocked(checked);
  });
  leftHeaderBar->addStretch(1);
  leftHeaderBar->addWidget(m_leftDockToggleBtn);
  leftLayout->addLayout(leftHeaderBar);

  // --- Identity & Save Target ---
  auto* identityGroup = new QGroupBox{tr("Material Identity && Save Folder"), leftContent};
  auto* idForm = new QFormLayout{identityGroup};
  idForm->setSpacing(6);

  m_nameEdit = new QLineEdit{identityGroup};
  m_nameEdit->setObjectName("MaterialAssembler_NameEdit");
  m_nameEdit->setPlaceholderText(tr("e.g. crypt_stone_wall"));
  connect(m_nameEdit, &QLineEdit::textChanged, this, [this](const QString& text) {
    if (m_updatingUi)
    {
      return;
    }
    m_spec.name = text.toStdString();
    markNonUndoableDirty();
    updateMtrTextOnly();
    emit materialTitleChanged(text.trimmed().isEmpty() ? tr("Untitled Material") : text);
  });

  m_folderCombo = new QComboBox{identityGroup};
  m_folderCombo->setObjectName("MaterialAssembler_FolderCombo");
  m_folderCombo->setEditable(true);
  m_folderCombo->setInsertPolicy(QComboBox::NoInsert);
  m_folderCombo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
  m_folderCombo->setMinimumContentsLength(12);
  if (auto* le = m_folderCombo->lineEdit())
  {
    le->setPlaceholderText(tr("Subfolder under textures/ (e.g. crypt/walls)"));
  }
  connect(m_folderCombo, &QComboBox::currentTextChanged, this, [this](const QString& text) {
    if (m_updatingUi)
    {
      return;
    }
    m_spec.folder = text.toStdString();
    markNonUndoableDirty();
    updateMtrTextOnly();
  });

  m_mtrFileCombo = new QComboBox{identityGroup};
  m_mtrFileCombo->setObjectName("MaterialAssembler_MtrFileCombo");
  m_mtrFileCombo->setEditable(true);
  m_mtrFileCombo->setInsertPolicy(QComboBox::NoInsert);
  m_mtrFileCombo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
  m_mtrFileCombo->setMinimumContentsLength(12);
  if (auto* le = m_mtrFileCombo->lineEdit())
  {
    le->setPlaceholderText(tr("Choose or type .mtr file (asked on save if empty)"));
  }
  connect(
    m_mtrFileCombo,
    &QComboBox::currentTextChanged,
    this,
    [this](const QString& text) {
      if (m_updatingUi)
      {
        return;
      }
      m_selectedMtrFile = text.toStdString();
      markNonUndoableDirty();
    });

  m_workflowCombo = new QComboBox{identityGroup};
  m_workflowCombo->setObjectName("MaterialAssembler_WorkflowCombo");
  m_workflowCombo->addItem(
    tr("PBR (RMAO)"), static_cast<int>(mdl::MaterialWorkflowMode::PbrRmao));
  m_workflowCombo->addItem(
    tr("Legacy Specular (_s)"), static_cast<int>(mdl::MaterialWorkflowMode::LegacySpecular));
  connect(
    m_workflowCombo,
    qOverload<int>(&QComboBox::currentIndexChanged),
    this,
    [this](const int idx) {
      if (m_updatingUi || idx < 0)
      {
        return;
      }
      m_spec.workflow =
        static_cast<mdl::MaterialWorkflowMode>(m_workflowCombo->itemData(idx).toInt());
      markNonUndoableDirty();
      updateWorkflowVisibility();
      markPreviewDirty(MaterialAssemblerPreviewWidget::DirtyAll);
      updatePreviewAndMtr();
    });

  m_densitySpin = new QDoubleSpinBox{identityGroup};
  m_densitySpin->setObjectName("MaterialAssembler_DensitySpin");
  m_densitySpin->setRange(1.0, 128.0);
  m_densitySpin->setSingleStep(1.0);
  m_densitySpin->setDecimals(1);
  m_densitySpin->setSuffix(tr(" px/in"));
  m_densitySpin->setValue(mdl::HotspotDefaultDensity);
  m_densitySpin->setToolTip(
    tr("Default texel density for newly authored materials (default 12 px/in)"));
  connect(
    m_densitySpin,
    qOverload<double>(&QDoubleSpinBox::valueChanged),
    this,
    [this](const double val) {
      if (m_updatingUi)
      {
        return;
      }
      m_spec.defaultDensity = val;
      markNonUndoableDirty();
    });

  idForm->addRow(tr("Name:"), m_nameEdit);
  idForm->addRow(tr("Folder:"), m_folderCombo);
  idForm->addRow(tr("Material file:"), m_mtrFileCombo);
  idForm->addRow(tr("Workflow:"), m_workflowCombo);
  idForm->addRow(tr("Default Density:"), m_densitySpin);
  leftLayout->addWidget(identityGroup);

  // --- Component Slots (Responsive eliding rows: Load/Clear never clipped) ---
  auto* slotsGroup = new QGroupBox{
    tr("Component Slots (Drag && Drop images here or click Load)"), leftContent};
  auto* slotsLayout = new QVBoxLayout{slotsGroup};
  slotsLayout->setSpacing(4);

  auto addSlotRow = [&](
                      const mdl::MaterialComponentSlot slot,
                      const QString& shortLabel,
                      const bool isRmaoSubRow) {
    auto* rowWidget = new QWidget{slotsGroup};
    auto* rowLayout = new QHBoxLayout{rowWidget};
    rowLayout->setContentsMargins(isRmaoSubRow ? 12 : 2, 2, 2, 2);
    rowLayout->setSpacing(6);

    // Aligned 18 px leading column across all rows
    if (slot == mdl::MaterialComponentSlot::Displacement)
    {
      m_displacementAlphaCheck = new QCheckBox{rowWidget};
      m_displacementAlphaCheck->setObjectName("MaterialAssembler_DisplacementAlphaCheckBox");
      m_displacementAlphaCheck->setFixedWidth(18);
      m_displacementAlphaCheck->setToolTip(tr(
        "Include Height / Displacement in RMAO alpha channel:\n"
        "Unchecked: opaque _rmao (R=Roughness, G=Metallic, B=AO)\n"
        "Checked: writes alpha channel and names output _rmaod"));
      connect(
        m_displacementAlphaCheck,
        &QCheckBox::toggled,
        this,
        [this](const bool checked) {
          if (m_updatingUi)
          {
            return;
          }
          m_spec.includeDisplacementAlpha = checked;
          markNonUndoableDirty();
          updateWorkflowVisibility();
          syncChannelControlsFromActiveChannel();
          markPreviewDirty(
            MaterialAssemblerPreviewWidget::DirtyRmao
            | MaterialAssemblerPreviewWidget::DirtySpec);
          updatePreviewAndMtr();
        });
      rowLayout->addWidget(m_displacementAlphaCheck);
    }
    else
    {
      rowLayout->addSpacerItem(
        new QSpacerItem{18, 0, QSizePolicy::Fixed, QSizePolicy::Minimum});
    }

    auto* thumb = new QLabel{rowWidget};
    thumb->setFixedSize(28, 28);
    thumb->setAlignment(Qt::AlignCenter);
    thumb->setStyleSheet("QLabel { background: #1d1f24; border: 1px solid #3c404b; }");

    auto* selectBtn = new ElidingPushButton{shortLabel, rowWidget};
    selectBtn->setCheckable(true);
    connect(selectBtn, &QPushButton::clicked, this, [this, slot]() {
      selectActiveFilterSlot(slot);
    });

    auto* infoLabel = new ElidedLabel{tr("(empty)"), Qt::ElideMiddle, rowWidget};
    setInfoStyle(infoLabel);

    auto* loadBtn = new QPushButton{tr("Load..."), rowWidget};
    loadBtn->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    connect(loadBtn, &QPushButton::clicked, this, [this, slot]() {
      const auto self = QPointer<MaterialAssemblerWidget>{this};
      const auto file = QFileDialog::getOpenFileName(
        this,
        tr("Load Image for %1")
          .arg(QString::fromUtf8(
            mdl::materialComponentSlotLabel(slot).data(),
            static_cast<qsizetype>(mdl::materialComponentSlotLabel(slot).size()))),
        QString{},
        tr("Images (*.png *.tga *.jpg *.jpeg *.dds *.bmp *.webp);;All Files (*)"));
      if (!self || file.isEmpty())
      {
        return;
      }
      const auto path = pathFromQString(file);
      auto res = mdl::loadImageFromDiskPath(path);
      if (res.is_error())
      {
        QMessageBox::warning(
          this,
          tr("Image Load Failed"),
          QString::fromStdString(std::get<Error>(res.error()).msg));
        return;
      }
      setSlotImage(slot, std::move(res.value()), path);
      selectActiveFilterSlot(slot);
    });

    auto* clearBtn = new QPushButton{tr("Clear"), rowWidget};
    clearBtn->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    connect(clearBtn, &QPushButton::clicked, this, [this, slot]() {
      clearSlotImage(slot);
    });

    rowLayout->addWidget(thumb, 0);
    rowLayout->addWidget(selectBtn, 0);
    rowLayout->addWidget(infoLabel, 1);
    rowLayout->addWidget(loadBtn, 0);
    rowLayout->addWidget(clearBtn, 0);

    m_slotRows[slotIdx(slot)] = SlotRowWidgets{
      rowWidget, thumb, selectBtn, infoLabel, loadBtn, clearBtn};
    slotsLayout->addWidget(rowWidget);
  };

  addSlotRow(mdl::MaterialComponentSlot::BaseColor, tr("Base Color"), false);
  addSlotRow(mdl::MaterialComponentSlot::Normal, tr("Normal (_local)"), false);
  addSlotRow(mdl::MaterialComponentSlot::RmaoPacked, tr("RMAO Packed"), false);
  addSlotRow(mdl::MaterialComponentSlot::Roughness, tr("R: Roughness"), true);
  addSlotRow(mdl::MaterialComponentSlot::Metallic, tr("G: Metallic"), true);
  addSlotRow(mdl::MaterialComponentSlot::AmbientOcclusion, tr("B: Ambient Occlusion"), true);
  addSlotRow(mdl::MaterialComponentSlot::Displacement, tr("A: Height / Disp"), true);
  addSlotRow(mdl::MaterialComponentSlot::Emissive, tr("Emissive (_glow)"), false);
  addSlotRow(mdl::MaterialComponentSlot::LegacySpecular, tr("Legacy Specular (_s)"), false);
  leftLayout->addWidget(slotsGroup);

  // --- Per-Component Filters (D-MA-4) ---
  auto* filterGroup = new QGroupBox{tr("Per-Component Filters"), leftContent};
  filterGroup->setObjectName("MaterialAssembler_FilterGroup");
  auto* filterLayout = new QVBoxLayout{filterGroup};
  filterLayout->setSpacing(6);

  m_activeSlotLabel = new QLabel{filterGroup};
  m_activeSlotLabel->setObjectName("MaterialAssembler_ActiveSlotLabel");
  m_activeSlotLabel->setStyleSheet("QLabel { font-weight: bold; }");
  auto* noteLabel = new QLabel{
    tr("Adjustments bake into auto-named output copies on Save; original source files are never modified."),
    filterGroup};
  const bool lightSurface = palette().color(QPalette::Window).lightness() >= 128;
  noteLabel->setWordWrap(true);
  noteLabel->setStyleSheet(
    lightSurface ? QStringLiteral("QLabel { color: #7A4C00; font-size: 11px; }")
                 : QStringLiteral("QLabel { color: #d8a956; font-size: 11px; }"));
  filterLayout->addWidget(m_activeSlotLabel);
  filterLayout->addWidget(noteLabel);

  m_filterStack = new QStackedWidget{filterGroup};

  // -------- Page 0: Color / Normal / Emissive / Legacy Specular --------
  m_colorFilterPage = new QWidget{m_filterStack};
  auto* colorLayout = new QVBoxLayout{m_colorFilterPage};
  colorLayout->setContentsMargins(0, 0, 0, 0);
  colorLayout->setSpacing(6);

  auto* grid = new QGridLayout{};
  grid->setHorizontalSpacing(6);
  grid->setVerticalSpacing(4);
  grid->setColumnStretch(1, 1);

  m_brightnessControl = new FloatSliderSpinBox{-1.0, 1.0, 0.05, 0.0, 2, m_colorFilterPage};
  m_contrastControl = new FloatSliderSpinBox{0.0, 3.0, 0.05, 1.0, 2, m_colorFilterPage};
  m_saturationControl = new FloatSliderSpinBox{0.0, 2.0, 0.05, 1.0, 2, m_colorFilterPage};
  m_gammaControl = new FloatSliderSpinBox{0.1, 4.0, 0.05, 1.0, 2, m_colorFilterPage};
  m_levelsBlackControl = new FloatSliderSpinBox{0.0, 0.99, 0.02, 0.0, 2, m_colorFilterPage};
  m_levelsWhiteControl = new FloatSliderSpinBox{0.01, 1.0, 0.02, 1.0, 2, m_colorFilterPage};
  m_tintRControl = new FloatSliderSpinBox{0.0, 2.0, 0.05, 1.0, 2, m_colorFilterPage};
  m_tintGControl = new FloatSliderSpinBox{0.0, 2.0, 0.05, 1.0, 2, m_colorFilterPage};
  m_tintBControl = new FloatSliderSpinBox{0.0, 2.0, 0.05, 1.0, 2, m_colorFilterPage};
  m_blurSharpenControl = new FloatSliderSpinBox{-2.0, 2.0, 0.05, 0.0, 2, m_colorFilterPage};
  m_blurSharpenControl->setControlToolTip(
    tr("Negative values blur; positive values sharpen with an unsharp mask (0.00 = off)"));
  m_blurSharpenControl->slider()->setObjectName("MaterialAssembler_BlurSharpenSlider");
  m_blurSharpenControl->spinBox()->setObjectName("MaterialAssembler_BlurSharpenSpin");

  m_blurRadiusControl = new FloatSliderSpinBox{0.5, 16.0, 0.25, 2.0, 2, m_colorFilterPage};
  m_blurRadiusControl->setSuffix(tr(" px"));
  m_blurRadiusControl->setControlToolTip(
    tr("Gaussian blur / unsharp mask kernel radius in pixels"));
  m_blurRadiusControl->slider()->setObjectName("MaterialAssembler_BlurRadiusSlider");
  m_blurRadiusControl->spinBox()->setObjectName("MaterialAssembler_BlurRadiusSpin");

  m_contrastLabel = new QLabel{tr("Contrast:"), m_colorFilterPage};
  int colorRow = 0;
  auto addColorSliderRow = [&](QWidget* labelWidget, FloatSliderSpinBox* ctrl) {
    grid->addWidget(labelWidget, colorRow, 0);
    grid->addWidget(ctrl, colorRow, 1);
    ++colorRow;
  };
  addColorSliderRow(new QLabel{tr("Brightness:"), m_colorFilterPage}, m_brightnessControl);
  addColorSliderRow(m_contrastLabel, m_contrastControl);
  addColorSliderRow(new QLabel{tr("Saturation:"), m_colorFilterPage}, m_saturationControl);
  addColorSliderRow(new QLabel{tr("Gamma:"), m_colorFilterPage}, m_gammaControl);
  addColorSliderRow(new QLabel{tr("Levels Black:"), m_colorFilterPage}, m_levelsBlackControl);
  addColorSliderRow(new QLabel{tr("Levels White:"), m_colorFilterPage}, m_levelsWhiteControl);
  addColorSliderRow(new QLabel{tr("Tint Red:"), m_colorFilterPage}, m_tintRControl);
  addColorSliderRow(new QLabel{tr("Tint Green:"), m_colorFilterPage}, m_tintGControl);
  addColorSliderRow(new QLabel{tr("Tint Blue:"), m_colorFilterPage}, m_tintBControl);
  addColorSliderRow(new QLabel{tr("Blur / Sharpen:"), m_colorFilterPage}, m_blurSharpenControl);
  addColorSliderRow(new QLabel{tr("Blur Radius:"), m_colorFilterPage}, m_blurRadiusControl);

  m_invertCheck = new QCheckBox{tr("Invert Values"), m_colorFilterPage};
  m_invertUnsharpCheck = new QCheckBox{tr("Invert Unsharp Mask"), m_colorFilterPage};
  m_invertUnsharpCheck->setObjectName("MaterialAssembler_InvertUnsharpCheck");
  m_invertUnsharpCheck->setToolTip(
    tr("Invert the high-pass unsharp mask detail when sharpening (positive Blur / Sharpen values)"));
  m_invertGreenCheck = new QCheckBox{tr("Flip Normal Green (DX <-> GL)"), m_colorFilterPage};
  auto* checkRow = new QHBoxLayout{};
  checkRow->addWidget(m_invertCheck);
  checkRow->addWidget(m_invertUnsharpCheck);
  checkRow->addWidget(m_invertGreenCheck);
  checkRow->addStretch(1);

  m_curveWidget = new ImageCurveWidget{m_colorFilterPage};

  auto* filterBtnRow = new QHBoxLayout{};
  auto* resetFilterBtn = new QPushButton{tr("Reset Slot Filters"), m_colorFilterPage};
  auto* bakeSlotBtn = new QPushButton{tr("Bake into Working Slot"), m_colorFilterPage};
  bakeSlotBtn->setToolTip(tr(
    "Bakes the current filter settings into this working slot copy and resets sliders to neutral."));
  filterBtnRow->addWidget(resetFilterBtn);
  filterBtnRow->addWidget(bakeSlotBtn);
  filterBtnRow->addStretch(1);

  colorLayout->addLayout(grid);
  colorLayout->addLayout(checkRow);
  colorLayout->addWidget(m_curveWidget);
  colorLayout->addLayout(filterBtnRow);
  m_filterStack->addWidget(m_colorFilterPage);

  // -------- Page 1: Direct PBR Channel Controls (Roughness / Metallic / AO / Height) --------
  m_channelFilterPage = new QWidget{m_filterStack};
  auto* chLayout = new QVBoxLayout{m_channelFilterPage};
  chLayout->setContentsMargins(0, 0, 0, 0);
  chLayout->setSpacing(6);

  m_rmaoChannelTabs = new QTabBar{m_channelFilterPage};
  m_rmaoChannelTabs->setObjectName("MaterialAssembler_RmaoChannelTabs");
  m_rmaoChannelTabs->setExpanding(true);
  m_rmaoChannelTabs->addTab(tr("Roughness (R)"));
  m_rmaoChannelTabs->addTab(tr("Metallic (G)"));
  m_rmaoChannelTabs->addTab(tr("AO (B)"));
  m_rmaoChannelTabs->addTab(tr("Height (A)"));
  connect(m_rmaoChannelTabs, &QTabBar::currentChanged, this, [this](const int idx) {
    if (m_updatingUi || idx < 0 || idx >= static_cast<int>(mdl::RmaoChannelCount))
    {
      return;
    }
    selectActiveRmaoChannel(static_cast<mdl::RmaoChannel>(idx));
  });
  chLayout->addWidget(m_rmaoChannelTabs);

  m_channelSourceLabel = new QLabel{m_channelFilterPage};
  m_channelSourceLabel->setWordWrap(true);
  setInfoStyle(m_channelSourceLabel);
  m_channelSourceLabel->setStyleSheet(QStringLiteral("QLabel { font-size: 11px; }"));
  chLayout->addWidget(m_channelSourceLabel);

  auto* chGrid = new QGridLayout{};
  chGrid->setHorizontalSpacing(6);
  chGrid->setVerticalSpacing(4);
  chGrid->setColumnStretch(1, 1);

  m_channelValueLabel = new QLabel{tr("Roughness:"), m_channelFilterPage};
  m_channelValueLabel->setObjectName("MaterialAssembler_ChannelValueLabel");
  m_channelValueControl = new FloatSliderSpinBox{-1.0, 1.0, 0.05, 0.0, 2, m_channelFilterPage};
  m_channelValueControl->spinBox()->setObjectName("MaterialAssembler_ChannelValueSpin");

  m_channelConstantCheck = new QCheckBox{tr("Fixed Roughness:"), m_channelFilterPage};
  m_channelConstantCheck->setObjectName("MaterialAssembler_ChannelConstantCheck");
  m_channelConstantControl = new FloatSliderSpinBox{0.0, 1.0, 0.05, 0.8, 2, m_channelFilterPage};
  m_channelConstantControl->spinBox()->setObjectName("MaterialAssembler_ChannelConstantSpin");
  m_channelByteLabel = new QLabel{tr("(204/255)"), m_channelFilterPage};
  setInfoStyle(m_channelByteLabel);
  m_channelByteLabel->setStyleSheet(QStringLiteral("QLabel { font-size: 11px; }"));

  auto* fixedRow = new QHBoxLayout{};
  fixedRow->setContentsMargins(0, 0, 0, 0);
  fixedRow->setSpacing(4);
  fixedRow->addWidget(m_channelConstantControl, 1);
  fixedRow->addWidget(m_channelByteLabel);

  m_channelMinLabel = new QLabel{tr("Roughness Min:"), m_channelFilterPage};
  m_channelMinLabel->setObjectName("MaterialAssembler_ChannelMinLabel");
  m_channelMinControl = new FloatSliderSpinBox{0.0, 1.0, 0.05, 0.0, 2, m_channelFilterPage};
  m_channelMinControl->spinBox()->setObjectName("MaterialAssembler_ChannelMinSpin");

  m_channelMaxLabel = new QLabel{tr("Roughness Max:"), m_channelFilterPage};
  m_channelMaxLabel->setObjectName("MaterialAssembler_ChannelMaxLabel");
  m_channelMaxControl = new FloatSliderSpinBox{0.0, 1.0, 0.05, 1.0, 2, m_channelFilterPage};
  m_channelMaxControl->spinBox()->setObjectName("MaterialAssembler_ChannelMaxSpin");

  m_channelContrastLabel = new QLabel{tr("Roughness Contrast:"), m_channelFilterPage};
  m_channelContrastLabel->setObjectName("MaterialAssembler_ChannelContrastLabel");
  m_channelContrastControl = new FloatSliderSpinBox{0.0, 3.0, 0.05, 1.0, 2, m_channelFilterPage};
  m_channelContrastControl->spinBox()->setObjectName("MaterialAssembler_ChannelContrastSpin");

  m_channelGammaLabel = new QLabel{tr("Roughness Gamma:"), m_channelFilterPage};
  m_channelGammaLabel->setObjectName("MaterialAssembler_ChannelGammaLabel");
  m_channelGammaControl = new FloatSliderSpinBox{0.1, 4.0, 0.05, 1.0, 2, m_channelFilterPage};
  m_channelGammaControl->spinBox()->setObjectName("MaterialAssembler_ChannelGammaSpin");

  m_channelLowLabel = new QLabel{tr("Roughness Low:"), m_channelFilterPage};
  m_channelLowLabel->setObjectName("MaterialAssembler_ChannelLowLabel");
  m_channelLowControl = new FloatSliderSpinBox{0.0, 0.99, 0.02, 0.0, 2, m_channelFilterPage};
  m_channelLowControl->spinBox()->setObjectName("MaterialAssembler_ChannelLowSpin");

  m_channelHighLabel = new QLabel{tr("Roughness High:"), m_channelFilterPage};
  m_channelHighLabel->setObjectName("MaterialAssembler_ChannelHighLabel");
  m_channelHighControl = new FloatSliderSpinBox{0.01, 1.0, 0.02, 1.0, 2, m_channelFilterPage};
  m_channelHighControl->spinBox()->setObjectName("MaterialAssembler_ChannelHighSpin");

  m_channelBlurSharpenLabel = new QLabel{tr("Roughness Blur / Sharpen:"), m_channelFilterPage};
  m_channelBlurSharpenControl =
    new FloatSliderSpinBox{-2.0, 2.0, 0.05, 0.0, 2, m_channelFilterPage};
  m_channelBlurSharpenControl->setControlToolTip(
    tr("Negative values blur; positive values sharpen with an unsharp mask (0.00 = off)"));
  m_channelBlurSharpenControl->slider()->setObjectName(
    "MaterialAssembler_ChannelBlurSharpenSlider");
  m_channelBlurSharpenControl->spinBox()->setObjectName(
    "MaterialAssembler_ChannelBlurSharpenSpin");

  m_channelBlurRadiusLabel = new QLabel{tr("Roughness Blur Radius:"), m_channelFilterPage};
  m_channelBlurRadiusControl =
    new FloatSliderSpinBox{0.5, 16.0, 0.25, 2.0, 2, m_channelFilterPage};
  m_channelBlurRadiusControl->setSuffix(tr(" px"));
  m_channelBlurRadiusControl->setControlToolTip(
    tr("Gaussian blur / unsharp mask kernel radius in pixels"));
  m_channelBlurRadiusControl->slider()->setObjectName("MaterialAssembler_ChannelBlurRadiusSlider");
  m_channelBlurRadiusControl->spinBox()->setObjectName("MaterialAssembler_ChannelBlurRadiusSpin");

  int chRow = 0;
  auto addChSliderRow = [&](QWidget* labelWidget, FloatSliderSpinBox* ctrl) {
    chGrid->addWidget(labelWidget, chRow, 0);
    chGrid->addWidget(ctrl, chRow, 1);
    ++chRow;
  };
  addChSliderRow(m_channelValueLabel, m_channelValueControl);
  chGrid->addWidget(m_channelConstantCheck, chRow, 0);
  chGrid->addLayout(fixedRow, chRow, 1);
  ++chRow;
  addChSliderRow(m_channelMinLabel, m_channelMinControl);
  addChSliderRow(m_channelMaxLabel, m_channelMaxControl);
  addChSliderRow(m_channelContrastLabel, m_channelContrastControl);
  addChSliderRow(m_channelGammaLabel, m_channelGammaControl);
  addChSliderRow(m_channelLowLabel, m_channelLowControl);
  addChSliderRow(m_channelHighLabel, m_channelHighControl);
  addChSliderRow(m_channelBlurSharpenLabel, m_channelBlurSharpenControl);
  addChSliderRow(m_channelBlurRadiusLabel, m_channelBlurRadiusControl);

  m_channelInvertCheck = new QCheckBox{tr("Invert Roughness"), m_channelFilterPage};
  m_channelInvertCheck->setObjectName("MaterialAssembler_ChannelInvertCheck");
  m_channelInvertUnsharpCheck = new QCheckBox{tr("Invert Unsharp Mask"), m_channelFilterPage};
  m_channelInvertUnsharpCheck->setObjectName("MaterialAssembler_ChannelInvertUnsharpCheck");
  m_channelInvertUnsharpCheck->setToolTip(
    tr("Invert the high-pass unsharp mask detail when sharpening (positive Blur / Sharpen values)"));

  auto* chCheckRow = new QHBoxLayout{};
  chCheckRow->addWidget(m_channelInvertCheck);
  chCheckRow->addWidget(m_channelInvertUnsharpCheck);
  chCheckRow->addStretch(1);

  m_channelCurveWidget = new ImageCurveWidget{m_channelFilterPage};

  auto* chBtnRow = new QHBoxLayout{};
  m_resetChannelBtn = new QPushButton{tr("Reset Roughness"), m_channelFilterPage};
  m_bakeChannelBtn = new QPushButton{tr("Bake Roughness"), m_channelFilterPage};
  chBtnRow->addWidget(m_resetChannelBtn);
  chBtnRow->addWidget(m_bakeChannelBtn);
  chBtnRow->addStretch(1);

  chLayout->addLayout(chGrid);
  chLayout->addLayout(chCheckRow);
  chLayout->addWidget(m_channelCurveWidget);
  chLayout->addLayout(chBtnRow);
  m_filterStack->addWidget(m_channelFilterPage);

  filterLayout->addWidget(m_filterStack);
  leftLayout->addWidget(filterGroup);
  leftLayout->addStretch(1);

  // --- Wire Color filter signals ---
  auto connectColorCtrl = [&](FloatSliderSpinBox* ctrl, const FilterControlId controlId) {
    connect(ctrl, &FloatSliderSpinBox::sliderPressed, this, [this]() {
      if (m_previewWidget)
      {
        m_previewWidget->setInteractiveDrag(true);
      }
    });
    connect(ctrl, &FloatSliderSpinBox::valueChanged, this, [this, controlId](double) {
      if (!m_updatingUi)
      {
        applyFilterControlsToActiveSlot(controlId);
      }
    });
    connect(ctrl, &FloatSliderSpinBox::sliderReleased, this, [this]() {
      if (m_previewWidget)
      {
        m_previewWidget->setInteractiveDrag(false);
      }
      bumpFilterMergeEpoch();
    });
    if (auto* spin = ctrl->spinBox())
    {
      connect(spin, &QDoubleSpinBox::editingFinished, this, [this]() {
        bumpFilterMergeEpoch();
      });
    }
  };
  connectColorCtrl(m_brightnessControl, FilterControlId::Brightness);
  connectColorCtrl(m_contrastControl, FilterControlId::Contrast);
  connectColorCtrl(m_saturationControl, FilterControlId::Saturation);
  connectColorCtrl(m_tintRControl, FilterControlId::TintR);
  connectColorCtrl(m_tintGControl, FilterControlId::TintG);
  connectColorCtrl(m_tintBControl, FilterControlId::TintB);
  connectColorCtrl(m_levelsBlackControl, FilterControlId::LevelsBlack);
  connectColorCtrl(m_levelsWhiteControl, FilterControlId::LevelsWhite);
  connectColorCtrl(m_gammaControl, FilterControlId::Gamma);
  connectColorCtrl(m_blurSharpenControl, FilterControlId::BlurSharpen);
  connectColorCtrl(m_blurRadiusControl, FilterControlId::BlurRadius);
  connect(m_invertCheck, &QCheckBox::toggled, this, [this](bool) {
    if (!m_updatingUi)
    {
      applyFilterControlsToActiveSlot(FilterControlId::DiscreteToggle);
    }
  });
  connect(m_invertUnsharpCheck, &QCheckBox::toggled, this, [this](bool) {
    if (!m_updatingUi)
    {
      applyFilterControlsToActiveSlot(FilterControlId::DiscreteToggle);
    }
  });
  connect(m_invertGreenCheck, &QCheckBox::toggled, this, [this](bool) {
    if (!m_updatingUi)
    {
      applyFilterControlsToActiveSlot(FilterControlId::DiscreteToggle);
    }
  });
  connect(
    m_curveWidget,
    &ImageCurveWidget::curveChanged,
    this,
    [this](const std::vector<img::CurvePoint>&) {
      if (!m_updatingUi)
      {
        applyFilterControlsToActiveSlot(FilterControlId::Curve);
      }
    });
  connect(m_curveWidget, &ImageCurveWidget::curveEditFinished, this, [this]() {
    bumpFilterMergeEpoch();
  });
  connect(resetFilterBtn, &QPushButton::clicked, this, [this]() {
    if (m_spec.filters[slotIdx(m_activeFilterSlot)].isIdentity())
    {
      return;
    }
    const auto beforeF = m_spec.filters;
    const auto beforeC = m_spec.rmaoChannels;
    m_spec.filters[slotIdx(m_activeFilterSlot)] = img::ImageFilterParams{};
    bumpFilterMergeEpoch();
    m_undoStack->push(new FilterParamsUndoCommand{
      this,
      tr("Reset Slot Filters"),
      -1,
      m_mergeEpoch,
      beforeF,
      beforeC,
      m_spec.filters,
      m_spec.rmaoChannels});
    syncFilterControlsFromActiveSlot();
    syncSlotRow(m_activeFilterSlot);
    updateDirtyState();
    markPreviewDirty(dirtyFlagForSlot(m_activeFilterSlot));
    updatePreviewAndMtr();
  });
  connect(
    bakeSlotBtn, &QPushButton::clicked, this, &MaterialAssemblerWidget::bakeActiveSlotFilters);

  // --- Wire PBR Channel filter signals ---
  auto connectChCtrl = [&](FloatSliderSpinBox* ctrl, const FilterControlId controlId) {
    connect(ctrl, &FloatSliderSpinBox::sliderPressed, this, [this]() {
      if (m_previewWidget)
      {
        m_previewWidget->setInteractiveDrag(true);
      }
    });
    connect(ctrl, &FloatSliderSpinBox::valueChanged, this, [this, controlId](double) {
      if (!m_updatingUi)
      {
        applyChannelControlsToActiveChannel(controlId);
      }
    });
    connect(ctrl, &FloatSliderSpinBox::sliderReleased, this, [this]() {
      if (m_previewWidget)
      {
        m_previewWidget->setInteractiveDrag(false);
      }
      bumpFilterMergeEpoch();
    });
    if (auto* spin = ctrl->spinBox())
    {
      connect(spin, &QDoubleSpinBox::editingFinished, this, [this]() {
        bumpFilterMergeEpoch();
      });
    }
  };
  connectChCtrl(m_channelValueControl, FilterControlId::ChannelValue);
  connectChCtrl(m_channelConstantControl, FilterControlId::ChannelConstant);
  connectChCtrl(m_channelMinControl, FilterControlId::ChannelMin);
  connectChCtrl(m_channelMaxControl, FilterControlId::ChannelMax);
  connectChCtrl(m_channelContrastControl, FilterControlId::ChannelContrast);
  connectChCtrl(m_channelGammaControl, FilterControlId::ChannelGamma);
  connectChCtrl(m_channelLowControl, FilterControlId::ChannelLow);
  connectChCtrl(m_channelHighControl, FilterControlId::ChannelHigh);
  connectChCtrl(m_channelBlurSharpenControl, FilterControlId::ChannelBlurSharpen);
  connectChCtrl(m_channelBlurRadiusControl, FilterControlId::ChannelBlurRadius);
  connect(m_channelConstantCheck, &QCheckBox::toggled, this, [this](bool) {
    if (!m_updatingUi)
    {
      applyChannelControlsToActiveChannel(FilterControlId::DiscreteToggle);
    }
  });
  connect(m_channelInvertCheck, &QCheckBox::toggled, this, [this](bool) {
    if (!m_updatingUi)
    {
      applyChannelControlsToActiveChannel(FilterControlId::DiscreteToggle);
    }
  });
  connect(m_channelInvertUnsharpCheck, &QCheckBox::toggled, this, [this](bool) {
    if (!m_updatingUi)
    {
      applyChannelControlsToActiveChannel(FilterControlId::DiscreteToggle);
    }
  });
  connect(
    m_channelCurveWidget,
    &ImageCurveWidget::curveChanged,
    this,
    [this](const std::vector<img::CurvePoint>&) {
      if (!m_updatingUi)
      {
        applyChannelControlsToActiveChannel(FilterControlId::ChannelCurve);
      }
    });
  connect(m_channelCurveWidget, &ImageCurveWidget::curveEditFinished, this, [this]() {
    bumpFilterMergeEpoch();
  });
  connect(m_resetChannelBtn, &QPushButton::clicked, this, [this]() {
    const auto c = rmaoIdx(m_activeRmaoChannel);
    if (m_spec.rmaoChannels[c].isIdentity())
    {
      return;
    }
    const auto beforeF = m_spec.filters;
    const auto beforeC = m_spec.rmaoChannels;
    m_spec.rmaoChannels[c] = img::ChannelAdjustParams{};
    bumpFilterMergeEpoch();
    const auto chLabel = mdl::rmaoChannelShortLabel(m_activeRmaoChannel);
    m_undoStack->push(new FilterParamsUndoCommand{
      this,
      tr("Reset %1").arg(QString::fromUtf8(chLabel.data(), static_cast<qsizetype>(chLabel.size()))),
      -1,
      m_mergeEpoch,
      beforeF,
      beforeC,
      m_spec.filters,
      m_spec.rmaoChannels});
    syncChannelControlsFromActiveChannel();
    updateDirtyState();
    markPreviewDirty(MaterialAssemblerPreviewWidget::DirtyRmao);
    updatePreviewAndMtr();
  });
  connect(
    m_bakeChannelBtn,
    &QPushButton::clicked,
    this,
    &MaterialAssemblerWidget::bakeActiveRmaoChannel);

  auto* leftScroll = new QScrollArea{};
  leftScroll->setWidgetResizable(true);
  leftScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  leftScroll->setMinimumWidth(0);
  leftScroll->setWidget(leftContent);

  m_leftBladePane = new CollapsibleBladePane{
    tr("Channels"), leftScroll, BladeEdge::Left, 360, m_mainSplitter};
  m_leftBladePane->setObjectName("MaterialAssembler_LeftBladePane");
  m_mainSplitter->addWidget(m_leftBladePane);

  // ==================== PREVIEW & OUTPUT PANE (Dockable / Undockable) ====================
  m_previewPane = createPreviewPane();
  m_mainSplitter->addWidget(m_previewPane);
  m_mainSplitter->setStretchFactor(0, 5);
  m_mainSplitter->setStretchFactor(1, 5);
  m_leftBladePane->attachToSplitter(
    m_mainSplitter, 0, 1, 420, QStringLiteral("MaterialAssembler/LeftBladeCollapsed"));
  m_previewDocked = true;
  syncDockButtons();

  auto* rootLayout = new QVBoxLayout{this};
  rootLayout->setContentsMargins(0, 0, 0, 0);
  rootLayout->addWidget(m_mainSplitter);
  setLayout(rootLayout);
}

QWidget* MaterialAssemblerWidget::createPreviewPane()
{
  auto* pane = new QWidget{};
  pane->setObjectName("MaterialAssembler_PreviewPane");

  auto* paneLayout = new QVBoxLayout{pane};
  paneLayout->setContentsMargins(6, 6, 6, 6);
  paneLayout->setSpacing(6);

  m_previewSplitter = new QSplitter{Qt::Horizontal, pane};
  m_previewSplitter->setObjectName("MaterialAssemblerPreview_Splitter");
  m_previewSplitter->setChildrenCollapsible(false);

  // --- Left side of Preview Pane: Toolbar + Big Lit Preview ---
  auto* previewCol = new QWidget{m_previewSplitter};
  auto* previewColLayout = new QVBoxLayout{previewCol};
  previewColLayout->setContentsMargins(0, 0, 0, 0);
  previewColLayout->setSpacing(4);

  auto* previewTopBar = new QHBoxLayout{};
  previewTopBar->setContentsMargins(0, 0, 0, 0);
  previewTopBar->setSpacing(6);

  m_previewDockToggleBtn = new QToolButton{previewCol};
  m_previewDockToggleBtn->setObjectName("MaterialAssembler_PreviewDockToggle");
  m_previewDockToggleBtn->setCheckable(true);
  m_previewDockToggleBtn->setChecked(m_previewDocked);
  m_previewDockToggleBtn->setToolTip(
    tr("Dock/undock the Preview & Output window (Ctrl+Shift+D)"));
  connect(m_previewDockToggleBtn, &QToolButton::clicked, this, [this](const bool checked) {
    setPreviewDocked(checked);
  });

  m_previewFullScreenBtn = new QToolButton{previewCol};
  m_previewFullScreenBtn->setObjectName("MaterialAssembler_PreviewFullScreenBtn");
  m_previewFullScreenBtn->setText(tr("Full Screen (F11)"));
  m_previewFullScreenBtn->setToolTip(tr("Expand this window to full screen (F11)"));
  connect(m_previewFullScreenBtn, &QToolButton::clicked, this, [this]() {
    emit fullScreenPreviewRequested();
  });

  previewTopBar->addStretch(1);
  previewTopBar->addWidget(m_previewFullScreenBtn);
  previewTopBar->addWidget(m_previewDockToggleBtn);

  m_previewWidget = new MaterialAssemblerPreviewWidget{m_document.map().gamePath(), previewCol};
  m_previewWidget->setMinimumSize(320, 320);
  syncPreviewBridgeContext(m_previewWidget, m_document.map());

  previewColLayout->addLayout(previewTopBar);
  previewColLayout->addWidget(m_previewWidget, 1);
  m_previewSplitter->addWidget(previewCol);

  // --- Right side of Preview Pane: Independent Scrollable Column + Pinned Action Bar ---
  auto* rightCol = new QWidget{};
  rightCol->setMinimumWidth(0);
  auto* rightColLayout = new QVBoxLayout{rightCol};
  rightColLayout->setContentsMargins(0, 0, 0, 0);
  rightColLayout->setSpacing(6);

  auto* scrollContent = new QWidget{};
  auto* scrollLayout = new QVBoxLayout{scrollContent};
  scrollLayout->setContentsMargins(2, 2, 2, 2);
  scrollLayout->setSpacing(8);

  // 1. Shader Keywords & Material Type (D-MA-3)
  auto* kwGroup = new QGroupBox{tr("Shader Keywords && Material Type"), scrollContent};
  auto* kwLayout = new QVBoxLayout{kwGroup};
  kwLayout->setSpacing(4);

  auto* typeSortRow = new QHBoxLayout{};
  m_surfaceTypeCombo = new QComboBox{kwGroup};
  m_surfaceTypeCombo->setObjectName("MaterialAssembler_SurfaceTypeCombo");
  for (const auto& st : mdl::materialSurfaceTypes())
  {
    m_surfaceTypeCombo->addItem(
      st.empty() ? tr("None") : QString::fromStdString(st),
      QString::fromStdString(st));
  }
  m_sortCombo = new QComboBox{kwGroup};
  m_sortCombo->setObjectName("MaterialAssembler_SortCombo");
  for (const auto& s : mdl::materialSortOrders())
  {
    m_sortCombo->addItem(
      s.empty() ? tr("Default") : QString::fromStdString(s),
      QString::fromStdString(s));
  }
  typeSortRow->addWidget(new QLabel{tr("Material Type:"), kwGroup});
  typeSortRow->addWidget(m_surfaceTypeCombo, 1);
  typeSortRow->addWidget(new QLabel{tr("Sort:"), kwGroup});
  typeSortRow->addWidget(m_sortCombo, 1);
  kwLayout->addLayout(typeSortRow);

  auto* kwGrid = new QGridLayout{};
  m_twoSidedCheck = new QCheckBox{tr("twoSided"), kwGroup};
  m_translucentCheck = new QCheckBox{tr("translucent"), kwGroup};
  m_alphaTestCheck = new QCheckBox{tr("alphaTest"), kwGroup};
  m_alphaTestCheck->setObjectName("MaterialAssembler_AlphaTestCheckBox");
  m_alphaTestSpin = makeFilterSpin(0.0, 1.0, 0.05, 0.5, kwGroup);
  m_alphaTestSpin->setObjectName("MaterialAssembler_AlphaTestThresholdSpin");
  m_alphaTestSpin->setEnabled(false);
  m_polygonOffsetCheck = new QCheckBox{tr("Decal / polygonOffset"), kwGroup};
  m_noShadowsCheck = new QCheckBox{tr("noShadows"), kwGroup};
  m_noSelfShadowCheck = new QCheckBox{tr("noSelfShadow"), kwGroup};
  m_nonsolidCheck = new QCheckBox{tr("nonsolid"), kwGroup};

  auto* alphaRow = new QHBoxLayout{};
  alphaRow->setContentsMargins(0, 0, 0, 0);
  alphaRow->addWidget(m_alphaTestCheck);
  alphaRow->addWidget(m_alphaTestSpin);

  kwGrid->addWidget(m_twoSidedCheck, 0, 0);
  kwGrid->addWidget(m_translucentCheck, 0, 1);
  kwGrid->addLayout(alphaRow, 1, 0, 1, 2);
  kwGrid->addWidget(m_polygonOffsetCheck, 2, 0);
  kwGrid->addWidget(m_noShadowsCheck, 2, 1);
  kwGrid->addWidget(m_noSelfShadowCheck, 3, 0);
  kwGrid->addWidget(m_nonsolidCheck, 3, 1);
  kwLayout->addLayout(kwGrid);

  m_advancedText = new QPlainTextEdit{kwGroup};
  m_advancedText->setObjectName("MaterialAssembler_AdvancedText");
  m_advancedText->setPlaceholderText(tr("Advanced raw .mtr lines (optional)..."));
  m_advancedText->setMinimumHeight(56);
  m_advancedText->setMaximumHeight(96);
  m_advancedText->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
  kwLayout->addWidget(m_advancedText);
  scrollLayout->addWidget(kwGroup);

  auto bindKw = [this](const bool affectsPreview) {
    if (m_updatingUi)
    {
      return;
    }
    m_spec.keywords.surfaceType = m_surfaceTypeCombo->currentData().toString().toStdString();
    m_spec.keywords.sortOrder = m_sortCombo->currentData().toString().toStdString();
    m_spec.keywords.twoSided = m_twoSidedCheck->isChecked();
    m_spec.keywords.translucent = m_translucentCheck->isChecked();
    m_spec.keywords.alphaTest = m_alphaTestCheck->isChecked();
    m_alphaTestSpin->setEnabled(m_spec.keywords.alphaTest);
    m_spec.keywords.alphaTestThreshold = m_alphaTestSpin->value();
    m_spec.keywords.polygonOffset = m_polygonOffsetCheck->isChecked();
    m_spec.keywords.noShadows = m_noShadowsCheck->isChecked();
    m_spec.keywords.noSelfShadow = m_noSelfShadowCheck->isChecked();
    m_spec.keywords.nonsolid = m_nonsolidCheck->isChecked();
    m_spec.keywords.advancedRawText = m_advancedText->toPlainText().toStdString();
    markNonUndoableDirty();
    if (affectsPreview)
    {
      schedulePreviewUpdate(MaterialAssemblerPreviewWidget::DirtySpec);
    }
    else
    {
      updateMtrTextOnly();
    }
  };

  connect(
    m_surfaceTypeCombo,
    qOverload<int>(&QComboBox::currentIndexChanged),
    this,
    [bindKw](int) { bindKw(false); });
  connect(
    m_sortCombo,
    qOverload<int>(&QComboBox::currentIndexChanged),
    this,
    [bindKw](int) { bindKw(true); });
  for (auto* cb : {
         m_twoSidedCheck,
         m_translucentCheck,
         m_alphaTestCheck,
         m_polygonOffsetCheck,
         m_noShadowsCheck,
         m_noSelfShadowCheck})
  {
    connect(cb, &QCheckBox::toggled, this, [bindKw](bool) { bindKw(true); });
  }
  connect(m_nonsolidCheck, &QCheckBox::toggled, this, [bindKw](bool) { bindKw(false); });
  connect(
    m_alphaTestSpin,
    qOverload<double>(&QDoubleSpinBox::valueChanged),
    this,
    [bindKw](double) { bindKw(true); });
  connect(m_advancedText, &QPlainTextEdit::textChanged, this, [bindKw]() { bindKw(true); });

  // 2. Live .mtr Preview (expands inside scrollable right column)
  auto* mtrGroup = new QGroupBox{tr("Generated .mtr Declaration"), scrollContent};
  auto* mtrLayout = new QVBoxLayout{mtrGroup};
  mtrLayout->setContentsMargins(4, 4, 4, 4);
  m_mtrPreview = new QPlainTextEdit{mtrGroup};
  m_mtrPreview->setObjectName("MaterialAssembler_MtrPreview");
  m_mtrPreview->setReadOnly(true);
  m_mtrPreview->setMinimumHeight(160);
  m_mtrPreview->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
  m_mtrPreview->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
  mtrLayout->addWidget(m_mtrPreview);
  scrollLayout->addWidget(mtrGroup, 1);

  auto* rightScroll = new QScrollArea{rightCol};
  rightScroll->setObjectName("MaterialAssembler_RightScrollArea");
  rightScroll->setWidgetResizable(true);
  rightScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  rightScroll->setWidget(scrollContent);
  rightColLayout->addWidget(rightScroll, 1);

  // 3. Pinned Bottom Action Bar (always visible outside scroll area)
  auto* actionBar = new QHBoxLayout{};
  actionBar->setContentsMargins(0, 0, 0, 0);
  auto* newBtn = new QPushButton{tr("New"), rightCol};
  auto* loadBtn = new QPushButton{tr("Load Existing..."), rightCol};
  auto* saveBtn = new QPushButton{tr("Save Material"), rightCol};
  m_createHotspotBtn = new QPushButton{tr("Create Hotspot Sheet..."), rightCol};
  m_createHotspotBtn->setEnabled(false);

  connect(newBtn, &QPushButton::clicked, this, [this]() {
    if (confirmDiscardChanges())
    {
      resetNewMaterial();
    }
  });
  connect(
    loadBtn, &QPushButton::clicked, this, &MaterialAssemblerWidget::loadExistingMaterial);
  connect(saveBtn, &QPushButton::clicked, this, &MaterialAssemblerWidget::saveMaterial);
  connect(m_createHotspotBtn, &QPushButton::clicked, this, [this]() {
    if (!m_lastSavedRegisteredName.empty())
    {
      emit createHotspotSheetRequested(m_lastSavedRegisteredName, m_spec.defaultDensity);
    }
  });

  actionBar->addWidget(newBtn);
  actionBar->addWidget(loadBtn);
  actionBar->addStretch(1);
  actionBar->addWidget(m_createHotspotBtn);
  actionBar->addWidget(saveBtn);
  rightColLayout->addLayout(actionBar);

  m_rightBladePane = new CollapsibleBladePane{
    tr("Properties"), rightCol, BladeEdge::Right, 300, m_previewSplitter};
  m_rightBladePane->setObjectName("MaterialAssembler_RightBladePane");
  m_previewSplitter->addWidget(m_rightBladePane);
  m_previewSplitter->setStretchFactor(0, 3);
  m_previewSplitter->setStretchFactor(1, 2);
  m_rightBladePane->attachToSplitter(
    m_previewSplitter, 1, 0, 340, QStringLiteral("MaterialAssembler/RightBladeCollapsed"));

  paneLayout->addWidget(m_previewSplitter, 1);
  return pane;
}

void MaterialAssemblerWidget::syncDockButtons()
{
  const QString label = m_previewDocked ? tr("Undock Preview") : tr("Dock Preview");
  if (m_leftDockToggleBtn)
  {
    const bool prev = m_leftDockToggleBtn->blockSignals(true);
    m_leftDockToggleBtn->setChecked(m_previewDocked);
    m_leftDockToggleBtn->setText(label);
    m_leftDockToggleBtn->blockSignals(prev);
  }
  if (m_previewDockToggleBtn)
  {
    const bool prev = m_previewDockToggleBtn->blockSignals(true);
    m_previewDockToggleBtn->setChecked(m_previewDocked);
    m_previewDockToggleBtn->setText(label);
    m_previewDockToggleBtn->blockSignals(prev);
  }
}

void MaterialAssemblerWidget::refreshFolderList()
{
  const bool prev = m_updatingUi;
  m_updatingUi = true;
  const auto modRoot = resolveModRoot();

  const auto cur = m_folderCombo->currentText();
  m_folderCombo->clear();
  m_folderCombo->addItem(QString{});
  for (const auto& folder : mdl::listExistingMaterialFolders(modRoot))
  {
    m_folderCombo->addItem(QString::fromStdString(folder));
  }
  m_folderCombo->setCurrentText(cur);

  if (m_mtrFileCombo)
  {
    const auto curMtr = m_mtrFileCombo->currentText();
    m_mtrFileCombo->clear();
    m_mtrFileCombo->addItem(QString{});
    for (const auto& mtrFile : mdl::listMaterialMtrFiles(modRoot))
    {
      m_mtrFileCombo->addItem(QString::fromStdString(mtrFile));
    }
    m_mtrFileCombo->setCurrentText(curMtr);
  }

  m_updatingUi = prev;
}

} // namespace tb::ui
