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

#include "ui/MaterialAssemblerWidget.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFileDialog>
#include <QFontDatabase>
#include <QFormLayout>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QMimeData>
#include <QPixmap>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QSlider>
#include <QSpacerItem>
#include <QSplitter>
#include <QStackedWidget>
#include <QTabBar>
#include <QTimer>
#include <QToolButton>
#include <QUndoCommand>
#include <QUndoStack>
#include <QUrl>
#include <QVBoxLayout>

#include "gl/MaterialManager.h"
#include "mdl/GameConfig.h"
#include "mdl/GameInfo.h"
#include "mdl/HotspotLibrary.h"
#include "mdl/IdTech4MaterialName.h"
#include "mdl/Map.h"
#include "mdl/Map_Assets.h"
#include "ui/AppController.h"
#include "ui/ElidedLabel.h"
#include "ui/ElidingPushButton.h"
#include "ui/FloatSliderSpinBox.h"
#include "ui/ImageCurveWidget.h"
#include "ui/MapDocument.h"
#include "ui/MaterialAssemblerPreviewWidget.h"
#include "ui/MaterialAssemblerPreviewWindow.h"
#include "ui/MaterialComponentDialog.h"
#include "ui/QPathUtils.h"
#include "ui/WidgetState.h"

#include "kd/string_compare.h"
#include "kd/string_format.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <fstream>
#include <iterator>
#include <string_view>

namespace tb::ui
{
namespace
{

constexpr size_t slotIdx(const mdl::MaterialComponentSlot slot)
{
  return static_cast<size_t>(slot);
}

std::string foldWhitespace(const std::string_view text)
{
  auto out = std::string{};
  out.reserve(text.size());
  bool inSpace = true;
  for (const char ch : text)
  {
    if (std::isspace(static_cast<unsigned char>(ch)))
    {
      if (!inSpace)
      {
        out.push_back(' ');
        inSpace = true;
      }
    }
    else
    {
      out.push_back(ch);
      inSpace = false;
    }
  }
  if (!out.empty() && out.back() == ' ')
  {
    out.pop_back();
  }
  return out;
}

std::string writtenDeclKey(
  const std::filesystem::path& mtrPath, const std::string_view declPath)
{
  auto ec = std::error_code{};
  auto normPath = std::filesystem::weakly_canonical(mtrPath, ec);
  if (ec)
  {
    normPath = mtrPath.lexically_normal();
  }
  return kdl::str_to_lower(normPath.generic_string()) + "\n"
         + mdl::canonicalIdTech4DeclName(declPath);
}

bool isDirectlyInDirectory(
  const std::filesystem::path& filePath, const std::filesystem::path& dir)
{
  if (filePath.empty())
  {
    return false;
  }
  const auto normalized = filePath.lexically_normal();
  if (!normalized.has_parent_path())
  {
    return false;
  }
  const auto parent = normalized.parent_path();
  auto ec = std::error_code{};
  if (std::filesystem::equivalent(parent, dir, ec) && !ec)
  {
    return true;
  }

  ec.clear();
  auto absParent = std::filesystem::weakly_canonical(parent, ec);
  if (ec)
  {
    absParent = parent;
    ec.clear();
  }
  auto absDir = std::filesystem::weakly_canonical(dir, ec);
  if (ec)
  {
    absDir = dir.lexically_normal();
  }
  return absParent == absDir;
}

constexpr size_t rmaoIdx(const mdl::RmaoChannel ch)
{
  return static_cast<size_t>(ch);
}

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

std::vector<std::filesystem::path> extractImageUrls(const QMimeData* mime)
{
  auto result = std::vector<std::filesystem::path>{};
  if (!mime || !mime->hasUrls())
  {
    return result;
  }
  for (const auto& url : mime->urls())
  {
    if (!url.isLocalFile())
    {
      continue;
    }
    const auto path = pathFromQString(url.toLocalFile());
    if (MaterialAssemblerWidget::isSupportedMaterialImagePath(path))
    {
      result.push_back(path);
    }
  }
  return result;
}

constexpr size_t MaxPreviewProxyDim = 1024u;
constexpr size_t MaxThumbProxyDim = 64u;
constexpr size_t MaxBakeUndoBytes = 256u * 1024u * 1024u;

img::Image downscaleProxyImage(const img::Image& src, const size_t maxDim)
{
  if (src.width <= maxDim && src.height <= maxDim)
  {
    return src;
  }
  const double scale = std::min(
    static_cast<double>(maxDim) / static_cast<double>(src.width),
    static_cast<double>(maxDim) / static_cast<double>(src.height));
  const size_t nw = std::max<size_t>(1u, static_cast<size_t>(std::lround(src.width * scale)));
  const size_t nh = std::max<size_t>(1u, static_cast<size_t>(std::lround(src.height * scale)));
  return img::resizeImageBilinear(src, nw, nh);
}

uint32_t dirtyFlagForSlot(const mdl::MaterialComponentSlot slot)
{
  switch (slot)
  {
    case mdl::MaterialComponentSlot::BaseColor:
      return MaterialAssemblerPreviewWidget::DirtyBaseColor;
    case mdl::MaterialComponentSlot::Normal:
      return MaterialAssemblerPreviewWidget::DirtyNormal;
    case mdl::MaterialComponentSlot::RmaoPacked:
    case mdl::MaterialComponentSlot::Roughness:
    case mdl::MaterialComponentSlot::Metallic:
    case mdl::MaterialComponentSlot::AmbientOcclusion:
    case mdl::MaterialComponentSlot::Displacement:
      return MaterialAssemblerPreviewWidget::DirtyRmao;
    case mdl::MaterialComponentSlot::Emissive:
      return MaterialAssemblerPreviewWidget::DirtyEmissive;
    case mdl::MaterialComponentSlot::LegacySpecular:
      return MaterialAssemblerPreviewWidget::DirtyLegacySpec;
  }
  return MaterialAssemblerPreviewWidget::DirtyAll;
}

QPixmap makeThumbPixmap(const img::Image& image)
{
  if (image.width == 0 || image.height == 0 || image.pixels.size() < image.width * image.height * 4)
  {
    return {};
  }
  const auto qimg = QImage{
    image.pixels.data(),
    static_cast<int>(image.width),
    static_cast<int>(image.height),
    static_cast<int>(image.width * 4),
    QImage::Format_RGBA8888};
  const auto scaled =
    (qimg.width() > 26 || qimg.height() > 26)
      ? qimg.scaled(26, 26, Qt::KeepAspectRatio, Qt::SmoothTransformation)
      : qimg;
  return QPixmap::fromImage(scaled);
}

QString channelSemanticHint(const mdl::RmaoChannel ch)
{
  switch (ch)
  {
    case mdl::RmaoChannel::Roughness:
      return QObject::tr("0.00 = glossy, 1.00 = rough");
    case mdl::RmaoChannel::Metallic:
      return QObject::tr("0.00 = dielectric, 1.00 = metal");
    case mdl::RmaoChannel::AmbientOcclusion:
      return QObject::tr("0.00 = occluded, 1.00 = unoccluded");
    case mdl::RmaoChannel::Height:
      return QObject::tr("0.00 = low, 0.50 = neutral, 1.00 = high");
  }
  return {};
}

class FilterParamsUndoCommand : public QUndoCommand
{
private:
  MaterialAssemblerWidget* m_widget;
  int m_mergeId;
  uint64_t m_epoch;
  std::array<img::ImageFilterParams, mdl::MaterialComponentSlotCount> m_beforeFilters;
  std::array<img::ChannelAdjustParams, mdl::RmaoChannelCount> m_beforeChannels;
  std::array<img::ImageFilterParams, mdl::MaterialComponentSlotCount> m_afterFilters;
  std::array<img::ChannelAdjustParams, mdl::RmaoChannelCount> m_afterChannels;
  bool m_firstRedo = true;

public:
  FilterParamsUndoCommand(
    MaterialAssemblerWidget* widget,
    const QString& text,
    const int mergeId,
    const uint64_t epoch,
    std::array<img::ImageFilterParams, mdl::MaterialComponentSlotCount> beforeFilters,
    std::array<img::ChannelAdjustParams, mdl::RmaoChannelCount> beforeChannels,
    std::array<img::ImageFilterParams, mdl::MaterialComponentSlotCount> afterFilters,
    std::array<img::ChannelAdjustParams, mdl::RmaoChannelCount> afterChannels)
    : QUndoCommand{text}
    , m_widget{widget}
    , m_mergeId{mergeId}
    , m_epoch{epoch}
    , m_beforeFilters{std::move(beforeFilters)}
    , m_beforeChannels{std::move(beforeChannels)}
    , m_afterFilters{std::move(afterFilters)}
    , m_afterChannels{std::move(afterChannels)}
  {
  }

  int id() const override { return m_mergeId; }

  bool mergeWith(const QUndoCommand* other) override
  {
    if (m_mergeId < 0 || other->id() != m_mergeId)
    {
      return false;
    }
    const auto* rhs = static_cast<const FilterParamsUndoCommand*>(other);
    if (rhs->m_epoch != m_epoch)
    {
      return false;
    }
    m_afterFilters = rhs->m_afterFilters;
    m_afterChannels = rhs->m_afterChannels;
    return true;
  }

  void undo() override
  {
    if (m_widget)
    {
      m_widget->restoreFilterSnapshot(m_beforeFilters, m_beforeChannels);
    }
  }

  void redo() override
  {
    if (m_firstRedo)
    {
      m_firstRedo = false;
      return;
    }
    if (m_widget)
    {
      m_widget->restoreFilterSnapshot(m_afterFilters, m_afterChannels);
    }
  }
};

class BakeSlotUndoCommand : public QUndoCommand
{
private:
  QPointer<MaterialAssemblerWidget> m_widget;
  mdl::MaterialComponentSlot m_slot;
  bool m_isRmaoChannelBake = false;
  mdl::RmaoChannel m_rmaoChannel = mdl::RmaoChannel::Roughness;
  std::optional<img::Image> m_beforeImage;
  size_t m_byteSize = 0;
  std::array<img::ImageFilterParams, mdl::MaterialComponentSlotCount> m_beforeFilters;
  std::array<img::ChannelAdjustParams, mdl::RmaoChannelCount> m_beforeChannels;
  std::array<img::ImageFilterParams, mdl::MaterialComponentSlotCount> m_afterFilters;
  std::array<img::ChannelAdjustParams, mdl::RmaoChannelCount> m_afterChannels;
  bool m_firstRedo = true;

public:
  BakeSlotUndoCommand(
    MaterialAssemblerWidget* widget,
    const QString& text,
    const mdl::MaterialComponentSlot slot,
    const bool isRmaoChannelBake,
    const mdl::RmaoChannel rmaoChannel,
    std::optional<img::Image> beforeImage,
    std::array<img::ImageFilterParams, mdl::MaterialComponentSlotCount> beforeFilters,
    std::array<img::ChannelAdjustParams, mdl::RmaoChannelCount> beforeChannels,
    std::array<img::ImageFilterParams, mdl::MaterialComponentSlotCount> afterFilters,
    std::array<img::ChannelAdjustParams, mdl::RmaoChannelCount> afterChannels)
    : QUndoCommand{text}
    , m_widget{widget}
    , m_slot{slot}
    , m_isRmaoChannelBake{isRmaoChannelBake}
    , m_rmaoChannel{rmaoChannel}
    , m_beforeImage{std::move(beforeImage)}
    , m_byteSize{m_beforeImage.has_value() ? m_beforeImage->pixels.size() : 0u}
    , m_beforeFilters{std::move(beforeFilters)}
    , m_beforeChannels{std::move(beforeChannels)}
    , m_afterFilters{std::move(afterFilters)}
    , m_afterChannels{std::move(afterChannels)}
  {
    if (m_widget && m_byteSize > 0u)
    {
      m_widget->adjustBakeUndoBytes(static_cast<ptrdiff_t>(m_byteSize));
    }
  }

  ~BakeSlotUndoCommand() override
  {
    if (m_widget && m_byteSize > 0u)
    {
      m_widget->adjustBakeUndoBytes(-static_cast<ptrdiff_t>(m_byteSize));
    }
  }

  void undo() override
  {
    if (m_widget)
    {
      m_widget->restoreSlotImageSnapshot(
        m_slot, m_beforeImage, m_beforeFilters, m_beforeChannels);
    }
  }

  void redo() override
  {
    if (m_firstRedo)
    {
      m_firstRedo = false;
      return;
    }
    if (m_widget)
    {
      m_widget->redoBakeSnapshot(
        m_slot,
        m_isRmaoChannelBake,
        m_rmaoChannel,
        m_beforeImage,
        m_beforeFilters,
        m_beforeChannels,
        m_afterFilters,
        m_afterChannels);
    }
  }
};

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
    if (m_previewWidget)
    {
      m_previewWidget->setGamePath(m_document.map().gamePath());
    }
    refreshFolderList();
  });
  m_notifierConnection += m_document.modsDidChangeNotifier.connect([this]() {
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

  // Keep headless Vulkan LitSession alive across the entire dock/undock reparenting
  // sequence, including previewDockedChanged() which shows/hides Window 2.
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
  }
  else
  {
    if (!m_dockHost)
    {
      return;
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
  if (m_mainSplitter && m_previewDocked)
  {
    saveWidgetState(m_mainSplitter);
  }
  if (m_previewSplitter)
  {
    saveWidgetState(m_previewSplitter);
  }
}

void MaterialAssemblerWidget::restoreSplitterStates()
{
  if (m_mainSplitter && m_previewDocked)
  {
    restoreWidgetState(m_mainSplitter);
  }
  if (m_previewSplitter)
  {
    restoreWidgetState(m_previewSplitter);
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

  // Top dock/undock header strip for quick toggling
  auto* leftHeaderBar = new QHBoxLayout{};
  leftHeaderBar->setContentsMargins(0, 0, 0, 0);
  auto* leftHeaderHint = new QLabel{tr("Components && Per-Component Filters"), leftContent};
  leftHeaderHint->setStyleSheet("QLabel { font-weight: bold; }");
  m_leftDockToggleBtn = new QToolButton{leftContent};
  m_leftDockToggleBtn->setObjectName("MaterialAssembler_LeftDockToggle");
  m_leftDockToggleBtn->setCheckable(true);
  m_leftDockToggleBtn->setChecked(m_previewDocked);
  m_leftDockToggleBtn->setToolTip(
    tr("Switch between two independent windows and a single docked window (Ctrl+Shift+D)"));
  connect(m_leftDockToggleBtn, &QToolButton::clicked, this, [this](const bool checked) {
    setPreviewDocked(checked);
  });
  leftHeaderBar->addWidget(leftHeaderHint, 1);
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
    infoLabel->setStyleSheet("QLabel { color: #9ea6b2; }");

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
  noteLabel->setWordWrap(true);
  noteLabel->setStyleSheet("QLabel { color: #d8a956; font-size: 11px; }");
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
  m_channelSourceLabel->setStyleSheet("QLabel { color: #9ea6b2; font-size: 11px; }");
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
  m_channelByteLabel->setStyleSheet("QLabel { color: #9ea6b2; font-size: 11px; }");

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

  auto* leftScroll = new QScrollArea{m_mainSplitter};
  leftScroll->setWidgetResizable(true);
  leftScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  leftScroll->setMinimumWidth(360);
  leftScroll->setWidget(leftContent);
  m_mainSplitter->addWidget(leftScroll);

  // ==================== PREVIEW & OUTPUT PANE (Dockable / Undockable) ====================
  m_previewPane = createPreviewPane();
  m_mainSplitter->addWidget(m_previewPane);
  m_mainSplitter->setStretchFactor(0, 5);
  m_mainSplitter->setStretchFactor(1, 5);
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

  previewColLayout->addLayout(previewTopBar);
  previewColLayout->addWidget(m_previewWidget, 1);
  m_previewSplitter->addWidget(previewCol);

  // --- Right side of Preview Pane: Independent Scrollable Column + Pinned Action Bar ---
  auto* rightCol = new QWidget{m_previewSplitter};
  rightCol->setMinimumWidth(300);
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
    [bindKw](int) { bindKw(false); });
  for (auto* cb : {m_twoSidedCheck, m_translucentCheck, m_alphaTestCheck})
  {
    connect(cb, &QCheckBox::toggled, this, [bindKw](bool) { bindKw(true); });
  }
  for (auto* cb :
       {m_polygonOffsetCheck, m_noShadowsCheck, m_noSelfShadowCheck, m_nonsolidCheck})
  {
    connect(cb, &QCheckBox::toggled, this, [bindKw](bool) { bindKw(false); });
  }
  connect(
    m_alphaTestSpin,
    qOverload<double>(&QDoubleSpinBox::valueChanged),
    this,
    [bindKw](double) { bindKw(true); });
  connect(m_advancedText, &QPlainTextEdit::textChanged, this, [bindKw]() { bindKw(false); });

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

  m_previewSplitter->addWidget(rightCol);
  m_previewSplitter->setStretchFactor(0, 3);
  m_previewSplitter->setStretchFactor(1, 2);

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

void MaterialAssemblerWidget::syncUiFromSpec()
{
  m_updatingUi = true;
  m_nameEdit->setText(QString::fromStdString(m_spec.name));
  m_folderCombo->setCurrentText(QString::fromStdString(m_spec.folder));
  if (m_mtrFileCombo)
  {
    m_mtrFileCombo->setCurrentText(QString::fromStdString(m_selectedMtrFile));
  }
  const int wfIdx = m_workflowCombo->findData(static_cast<int>(m_spec.workflow));
  if (wfIdx >= 0)
  {
    m_workflowCombo->setCurrentIndex(wfIdx);
  }
  m_densitySpin->setValue(m_spec.defaultDensity);
  if (m_displacementAlphaCheck)
  {
    m_displacementAlphaCheck->setChecked(m_spec.includeDisplacementAlpha);
  }

  const int stIdx =
    m_surfaceTypeCombo->findData(QString::fromStdString(m_spec.keywords.surfaceType));
  m_surfaceTypeCombo->setCurrentIndex(stIdx >= 0 ? stIdx : 0);
  const int sortIdx =
    m_sortCombo->findData(QString::fromStdString(m_spec.keywords.sortOrder));
  m_sortCombo->setCurrentIndex(sortIdx >= 0 ? sortIdx : 0);

  m_twoSidedCheck->setChecked(m_spec.keywords.twoSided);
  m_translucentCheck->setChecked(m_spec.keywords.translucent);
  m_alphaTestCheck->setChecked(m_spec.keywords.alphaTest);
  m_alphaTestSpin->setValue(m_spec.keywords.alphaTestThreshold);
  m_alphaTestSpin->setEnabled(m_spec.keywords.alphaTest);
  m_polygonOffsetCheck->setChecked(m_spec.keywords.polygonOffset);
  m_noShadowsCheck->setChecked(m_spec.keywords.noShadows);
  m_noSelfShadowCheck->setChecked(m_spec.keywords.noSelfShadow);
  m_nonsolidCheck->setChecked(m_spec.keywords.nonsolid);
  m_advancedText->setPlainText(QString::fromStdString(m_spec.keywords.advancedRawText));

  for (size_t i = 0; i < mdl::MaterialComponentSlotCount; ++i)
  {
    syncSlotRow(static_cast<mdl::MaterialComponentSlot>(i));
  }
  m_updatingUi = false;

  selectActiveFilterSlot(m_activeFilterSlot);
}

void MaterialAssemblerWidget::syncSlotRow(const mdl::MaterialComponentSlot slot)
{
  auto& row = m_slotRows[slotIdx(slot)];
  const auto& nativeOpt = m_images.slotImages[slotIdx(slot)];
  if (nativeOpt.has_value() && nativeOpt->width > 0 && nativeOpt->height > 0)
  {
    const auto thumbSpec = makeScaledSpecForImages(m_thumbSourceImages);
    const auto filteredThumb =
      mdl::resolveFilteredSlotImage(thumbSpec, m_thumbSourceImages, slot);
    if (filteredThumb.has_value() && filteredThumb->width > 0 && filteredThumb->height > 0)
    {
      row.thumbLabel->setPixmap(makeThumbPixmap(*filteredThumb));
    }
    else
    {
      row.thumbLabel->clear();
    }

    const auto& srcPath = m_spec.sourcePaths[slotIdx(slot)];
    const auto nameStr =
      srcPath.empty() ? tr("in-memory") : pathAsQString(srcPath.filename());
    row.infoLabel->setText(
      tr("%1 (%2x%3)").arg(nameStr).arg(nativeOpt->width).arg(nativeOpt->height));
    row.infoLabel->setFullToolTip(
      srcPath.empty() ? row.infoLabel->text() : pathAsQString(srcPath));
    const bool allowClear =
      (slot != mdl::MaterialComponentSlot::Displacement) || m_spec.includeDisplacementAlpha;
    row.clearBtn->setEnabled(allowClear);
  }
  else
  {
    row.thumbLabel->clear();
    row.infoLabel->setText(tr("(empty)"));
    row.infoLabel->setFullToolTip(QString{});
    row.clearBtn->setEnabled(false);
  }
}

void MaterialAssemblerWidget::syncRmaoThumbnailsFromEffective(
  const std::optional<img::Image>& effectiveRmao)
{
  if (!effectiveRmao.has_value())
  {
    for (const auto slot : {
           mdl::MaterialComponentSlot::RmaoPacked,
           mdl::MaterialComponentSlot::Roughness,
           mdl::MaterialComponentSlot::Metallic,
           mdl::MaterialComponentSlot::AmbientOcclusion,
           mdl::MaterialComponentSlot::Displacement})
    {
      syncSlotRow(slot);
    }
    return;
  }

  // Downscale effective RMAO once to 26x26 before extracting channel thumbnails (avoids 4x 4K extractions).
  const auto thumbRmao =
    (effectiveRmao->width > 26u || effectiveRmao->height > 26u)
      ? img::resizeImageBilinear(*effectiveRmao, 26u, 26u)
      : *effectiveRmao;

  // Update packed row thumbnail if a packed image is loaded
  if (m_images.hasSlot(mdl::MaterialComponentSlot::RmaoPacked))
  {
    auto& row = m_slotRows[slotIdx(mdl::MaterialComponentSlot::RmaoPacked)];
    row.thumbLabel->setPixmap(makeThumbPixmap(thumbRmao));
  }

  // Update individual channel thumbnails from the downscaled 26x26 RMAO thumbnail
  constexpr std::array<std::pair<mdl::MaterialComponentSlot, int>, 4> chMap = {{
    {mdl::MaterialComponentSlot::Roughness, 0},
    {mdl::MaterialComponentSlot::Metallic, 1},
    {mdl::MaterialComponentSlot::AmbientOcclusion, 2},
    {mdl::MaterialComponentSlot::Displacement, 3},
  }};
  for (const auto& [slot, chIdx] : chMap)
  {
    if (chIdx == 3 && !m_spec.includeDisplacementAlpha)
    {
      continue;
    }
    if (m_images.hasSlot(slot))
    {
      auto& row = m_slotRows[slotIdx(slot)];
      const auto gray = img::extractImageChannelGrayscale(thumbRmao, chIdx);
      row.thumbLabel->setPixmap(makeThumbPixmap(gray));
    }
  }
}

void MaterialAssemblerWidget::selectActiveFilterSlot(const mdl::MaterialComponentSlot slot)
{
  bumpFilterMergeEpoch();
  m_activeFilterSlot = slot;
  for (size_t i = 0; i < mdl::MaterialComponentSlotCount; ++i)
  {
    if (m_slotRows[i].selectBtn)
    {
      m_slotRows[i].selectBtn->setChecked(i == slotIdx(slot));
    }
  }

  const bool isRmaoFamily =
    slot == mdl::MaterialComponentSlot::RmaoPacked || mdl::rmaoChannelForSlot(slot).has_value();

  if (isRmaoFamily)
  {
    if (const auto ch = mdl::rmaoChannelForSlot(slot))
    {
      m_activeRmaoChannel = *ch;
    }
    m_filterStack->setCurrentWidget(m_channelFilterPage);
    selectActiveRmaoChannel(m_activeRmaoChannel);
    return;
  }

  m_filterStack->setCurrentWidget(m_colorFilterPage);
  const auto label = mdl::materialComponentSlotLabel(slot);
  m_activeSlotLabel->setText(
    tr("Active Component: %1")
      .arg(QString::fromUtf8(label.data(), static_cast<qsizetype>(label.size()))));

  const bool isNormal = (slot == mdl::MaterialComponentSlot::Normal);
  m_contrastLabel->setText(isNormal ? tr("Normal Strength:") : tr("Contrast:"));
  m_brightnessControl->setEnabled(!isNormal);
  m_saturationControl->setEnabled(!isNormal);
  m_tintRControl->setEnabled(!isNormal);
  m_tintGControl->setEnabled(!isNormal);
  m_tintBControl->setEnabled(!isNormal);
  m_levelsBlackControl->setEnabled(!isNormal);
  m_levelsWhiteControl->setEnabled(!isNormal);
  m_gammaControl->setEnabled(!isNormal);
  m_blurSharpenControl->setEnabled(true);
  m_blurRadiusControl->setEnabled(true);
  m_invertCheck->setEnabled(!isNormal);
  m_invertUnsharpCheck->setEnabled(true);
  m_curveWidget->setEnabled(!isNormal);
  m_invertGreenCheck->setVisible(isNormal);

  syncFilterControlsFromActiveSlot();
}

void MaterialAssemblerWidget::selectActiveRmaoChannel(const mdl::RmaoChannel channel)
{
  bumpFilterMergeEpoch();
  m_activeRmaoChannel = channel;
  const bool prev = m_updatingUi;
  m_updatingUi = true;
  if (m_rmaoChannelTabs)
  {
    m_rmaoChannelTabs->setCurrentIndex(static_cast<int>(channel));
  }
  m_updatingUi = prev;

  const auto fullLabel = mdl::rmaoChannelLabel(channel);
  m_activeSlotLabel->setText(
    tr("Active Component: %1")
      .arg(QString::fromUtf8(fullLabel.data(), static_cast<qsizetype>(fullLabel.size()))));

  syncChannelControlsFromActiveChannel();
}

void MaterialAssemblerWidget::syncFilterControlsFromActiveSlot()
{
  const bool prev = m_updatingUi;
  m_updatingUi = true;
  const auto& f = m_spec.filters[slotIdx(m_activeFilterSlot)];
  m_brightnessControl->setValue(static_cast<double>(f.brightness));
  m_contrastControl->setValue(static_cast<double>(f.contrast));
  m_saturationControl->setValue(static_cast<double>(f.saturation));
  m_tintRControl->setValue(static_cast<double>(f.tintR));
  m_tintGControl->setValue(static_cast<double>(f.tintG));
  m_tintBControl->setValue(static_cast<double>(f.tintB));
  m_levelsBlackControl->setValue(static_cast<double>(f.levelsBlack));
  m_levelsWhiteControl->setValue(static_cast<double>(f.levelsWhite));
  m_gammaControl->setValue(static_cast<double>(f.gamma));
  m_blurSharpenControl->setValue(static_cast<double>(f.blurSharpen));
  m_blurRadiusControl->setValue(static_cast<double>(f.blurRadius));
  m_invertCheck->setChecked(f.invert);
  m_invertUnsharpCheck->setChecked(f.invertUnsharpMask);
  m_invertGreenCheck->setChecked(f.invertGreen);
  m_curveWidget->setPoints(f.curve);
  m_updatingUi = prev;
}

void MaterialAssemblerWidget::syncChannelControlsFromActiveChannel()
{
  const bool prev = m_updatingUi;
  m_updatingUi = true;

  const auto ch = m_activeRmaoChannel;
  const auto shortSv = mdl::rmaoChannelShortLabel(ch);
  const auto name =
    QString::fromUtf8(shortSv.data(), static_cast<qsizetype>(shortSv.size()));
  const auto& p = m_spec.rmaoChannels[rmaoIdx(ch)];
  const auto defByte = mdl::rmaoChannelDefaultByte(ch);
  const double defVal = static_cast<double>(defByte) / 255.0;

  // Dynamic component-specific field labels (never generic "Levels Black" / "Brightness")
  m_channelValueLabel->setText(tr("%1:").arg(name));
  m_channelConstantCheck->setText(tr("Fixed %1:").arg(name));
  m_channelMinLabel->setText(tr("%1 Min:").arg(name));
  m_channelMaxLabel->setText(tr("%1 Max:").arg(name));
  m_channelContrastLabel->setText(tr("%1 Contrast:").arg(name));
  m_channelGammaLabel->setText(tr("%1 Gamma:").arg(name));
  m_channelLowLabel->setText(tr("%1 Low:").arg(name));
  m_channelHighLabel->setText(tr("%1 High:").arg(name));
  m_channelBlurSharpenLabel->setText(tr("%1 Blur / Sharpen:").arg(name));
  m_channelBlurRadiusLabel->setText(tr("%1 Blur Radius:").arg(name));
  m_channelInvertCheck->setText(
    ch == mdl::RmaoChannel::Roughness ? tr("Invert Roughness (Gloss \u2192 Rough)")
                                      : tr("Invert %1").arg(name));
  m_resetChannelBtn->setText(tr("Reset %1").arg(name));
  m_bakeChannelBtn->setText(tr("Bake %1").arg(name));

  const QString hint = channelSemanticHint(ch);
  m_channelValueControl->setControlToolTip(tr("Shift %1 values (%2)").arg(name, hint));
  m_channelConstantControl->setControlToolTip(tr("Set a flat constant %1 (%2)").arg(name, hint));
  m_channelMinControl->setControlToolTip(tr("Minimum output %1 (%2)").arg(name, hint));
  m_channelMaxControl->setControlToolTip(tr("Maximum output %1 (%2)").arg(name, hint));

  const bool hasConstant = p.constant.has_value();
  m_channelValueControl->setValue(static_cast<double>(p.brightness));
  m_channelConstantCheck->setChecked(hasConstant);
  const double constVal = hasConstant ? static_cast<double>(*p.constant) : defVal;
  m_channelConstantControl->setValue(constVal);

  m_channelMinControl->setValue(static_cast<double>(p.outputMin));
  m_channelMaxControl->setValue(static_cast<double>(p.outputMax));
  m_channelContrastControl->setValue(static_cast<double>(p.contrast));
  m_channelGammaControl->setValue(static_cast<double>(p.gamma));
  m_channelLowControl->setValue(static_cast<double>(p.levelsBlack));
  m_channelHighControl->setValue(static_cast<double>(p.levelsWhite));
  m_channelBlurSharpenControl->setValue(static_cast<double>(p.blurSharpen));
  m_channelBlurRadiusControl->setValue(static_cast<double>(p.blurRadius));
  m_channelInvertCheck->setChecked(p.invert);
  m_channelInvertUnsharpCheck->setChecked(p.invertUnsharpMask);
  m_channelCurveWidget->setPoints(p.curve);

  updateChannelControlStates();
  m_updatingUi = prev;
}

void MaterialAssemblerWidget::updateChannelControlStates()
{
  const auto ch = m_activeRmaoChannel;
  const auto shortSv = mdl::rmaoChannelShortLabel(ch);
  const auto name =
    QString::fromUtf8(shortSv.data(), static_cast<qsizetype>(shortSv.size()));
  const auto& p = m_spec.rmaoChannels[rmaoIdx(ch)];
  const auto src = mdl::rmaoChannelSource(m_spec, m_images, ch);
  const auto defByte = mdl::rmaoChannelDefaultByte(ch);
  const double defVal = static_cast<double>(defByte) / 255.0;
  const QString hint = channelSemanticHint(ch);

  QString srcText;
  switch (src)
  {
    case mdl::RmaoChannelSource::IndividualSlot:
      srcText = tr("Source: %1 slot (Rec.709 luma) \u2014 %2").arg(name, hint);
      break;
    case mdl::RmaoChannelSource::PackedChannel: {
      static constexpr std::array<const char*, 4> chLetters = {"R", "G", "B", "A"};
      srcText = tr("Source: RMAO Packed (%1) \u2014 %2")
                  .arg(QString::fromLatin1(chLetters[rmaoIdx(ch)]), hint);
      break;
    }
    case mdl::RmaoChannelSource::Default:
      srcText = tr("Source: Default (%1 / %2) \u2014 %3")
                  .arg(defVal, 0, 'f', 2)
                  .arg(defByte)
                  .arg(hint);
      break;
  }
  m_channelSourceLabel->setText(srcText);

  const bool heightDisabled =
    (ch == mdl::RmaoChannel::Height && !m_spec.includeDisplacementAlpha);
  const bool hasConstant = p.constant.has_value();
  const double constVal = hasConstant ? static_cast<double>(*p.constant) : defVal;
  const int byteVal = std::clamp(static_cast<int>(std::lround(constVal * 255.0)), 0, 255);
  m_channelByteLabel->setText(tr("(%1/255)").arg(byteVal));

  const bool mapControlsEnabled = !heightDisabled && !hasConstant;
  m_channelConstantCheck->setEnabled(!heightDisabled);
  m_channelConstantControl->setEnabled(!heightDisabled && hasConstant);
  m_channelValueControl->setEnabled(mapControlsEnabled);
  m_channelMinControl->setEnabled(mapControlsEnabled);
  m_channelMaxControl->setEnabled(mapControlsEnabled);
  m_channelContrastControl->setEnabled(mapControlsEnabled);
  m_channelGammaControl->setEnabled(mapControlsEnabled);
  m_channelLowControl->setEnabled(mapControlsEnabled);
  m_channelHighControl->setEnabled(mapControlsEnabled);
  m_channelBlurSharpenControl->setEnabled(mapControlsEnabled);
  m_channelBlurRadiusControl->setEnabled(mapControlsEnabled);
  m_channelInvertCheck->setEnabled(mapControlsEnabled);
  m_channelInvertUnsharpCheck->setEnabled(mapControlsEnabled);
  m_channelCurveWidget->setEnabled(mapControlsEnabled);
  m_resetChannelBtn->setEnabled(!heightDisabled && !p.isIdentity());

  const bool canBake =
    !heightDisabled && src != mdl::RmaoChannelSource::Default && !p.isIdentity();
  m_bakeChannelBtn->setEnabled(canBake);
  m_bakeChannelBtn->setToolTip(
    src == mdl::RmaoChannelSource::Default
      ? tr("Use Fixed %1 to write a constant value without needing a source image").arg(name)
      : tr("Bake %1 adjustments into the working image copy (never modifies original disk files)")
          .arg(name));
}

void MaterialAssemblerWidget::bumpFilterMergeEpoch()
{
  ++m_mergeEpoch;
}

void MaterialAssemblerWidget::markNonUndoableDirty()
{
  m_nonUndoableDirty = true;
  updateDirtyState();
}

void MaterialAssemblerWidget::updateDirtyState()
{
  setDirty(m_nonUndoableDirty || !m_undoStack->isClean());
}

void MaterialAssemblerWidget::applyFilterControlsToActiveSlot(const FilterControlId controlId)
{
  const auto beforeF = m_spec.filters;
  const auto beforeC = m_spec.rmaoChannels;

  auto& f = m_spec.filters[slotIdx(m_activeFilterSlot)];
  f.brightness = static_cast<float>(m_brightnessControl->value());
  f.contrast = static_cast<float>(m_contrastControl->value());
  f.saturation = static_cast<float>(m_saturationControl->value());
  f.tintR = static_cast<float>(m_tintRControl->value());
  f.tintG = static_cast<float>(m_tintGControl->value());
  f.tintB = static_cast<float>(m_tintBControl->value());
  f.levelsBlack = static_cast<float>(m_levelsBlackControl->value());
  f.levelsWhite = static_cast<float>(m_levelsWhiteControl->value());
  f.gamma = static_cast<float>(m_gammaControl->value());
  f.blurSharpen = static_cast<float>(m_blurSharpenControl->value());
  f.blurRadius = static_cast<float>(m_blurRadiusControl->value());
  f.invert = m_invertCheck->isChecked();
  f.invertUnsharpMask = m_invertUnsharpCheck->isChecked();
  f.invertGreen = m_invertGreenCheck->isChecked();
  f.curve = m_curveWidget->points();

  if (m_spec.filters != beforeF)
  {
    const auto now = std::chrono::steady_clock::now();
    if (
      m_lastFilterPushTime != std::chrono::steady_clock::time_point{}
      && (now - m_lastFilterPushTime) > std::chrono::milliseconds{800})
    {
      bumpFilterMergeEpoch();
    }
    m_lastFilterPushTime = now;
    const int mergeId =
      (controlId == FilterControlId::DiscreteToggle)
        ? -1
        : (1000 + static_cast<int>(slotIdx(m_activeFilterSlot)) * 32
           + static_cast<int>(controlId));
    m_undoStack->push(new FilterParamsUndoCommand{
      this,
      tr("Adjust Component Filter"),
      mergeId,
      m_mergeEpoch,
      beforeF,
      beforeC,
      m_spec.filters,
      m_spec.rmaoChannels});
  }

  updateDirtyState();
  m_pendingSlotThumbnailMask |= (1u << slotIdx(m_activeFilterSlot));
  schedulePreviewUpdate(dirtyFlagForSlot(m_activeFilterSlot));
}

void MaterialAssemblerWidget::applyChannelControlsToActiveChannel(
  const FilterControlId controlId)
{
  const auto beforeF = m_spec.filters;
  const auto beforeC = m_spec.rmaoChannels;

  const auto c = rmaoIdx(m_activeRmaoChannel);
  auto& p = m_spec.rmaoChannels[c];
  p.brightness = static_cast<float>(m_channelValueControl->value());
  if (m_channelConstantCheck->isChecked())
  {
    p.constant = static_cast<float>(m_channelConstantControl->value());
  }
  else
  {
    p.constant.reset();
  }
  p.outputMin = static_cast<float>(m_channelMinControl->value());
  p.outputMax = static_cast<float>(m_channelMaxControl->value());
  p.contrast = static_cast<float>(m_channelContrastControl->value());
  p.gamma = static_cast<float>(m_channelGammaControl->value());
  p.levelsBlack = static_cast<float>(m_channelLowControl->value());
  p.levelsWhite = static_cast<float>(m_channelHighControl->value());
  p.blurSharpen = static_cast<float>(m_channelBlurSharpenControl->value());
  p.blurRadius = static_cast<float>(m_channelBlurRadiusControl->value());
  p.invert = m_channelInvertCheck->isChecked();
  p.invertUnsharpMask = m_channelInvertUnsharpCheck->isChecked();
  p.curve = m_channelCurveWidget->points();

  if (m_spec.rmaoChannels != beforeC)
  {
    const auto now = std::chrono::steady_clock::now();
    if (
      m_lastFilterPushTime != std::chrono::steady_clock::time_point{}
      && (now - m_lastFilterPushTime) > std::chrono::milliseconds{800})
    {
      bumpFilterMergeEpoch();
    }
    m_lastFilterPushTime = now;
    const int mergeId =
      (controlId == FilterControlId::DiscreteToggle)
        ? -1
        : (2000 + static_cast<int>(c) * 32 + static_cast<int>(controlId));
    const auto sv = mdl::rmaoChannelShortLabel(m_activeRmaoChannel);
    m_undoStack->push(new FilterParamsUndoCommand{
      this,
      tr("Adjust %1").arg(QString::fromUtf8(sv.data(), static_cast<qsizetype>(sv.size()))),
      mergeId,
      m_mergeEpoch,
      beforeF,
      beforeC,
      m_spec.filters,
      m_spec.rmaoChannels});
  }

  updateChannelControlStates();
  updateDirtyState();
  schedulePreviewUpdate(MaterialAssemblerPreviewWidget::DirtyRmao);
}

void MaterialAssemblerWidget::bakeActiveSlotFilters()
{
  const auto slot = m_activeFilterSlot;
  if (!m_images.hasSlot(slot))
  {
    return;
  }
  if (m_spec.filters[slotIdx(slot)].isIdentity())
  {
    return;
  }
  const auto answer = QMessageBox::warning(
    this,
    tr("Bake Filter Adjustments?"),
    tr("This will bake the current adjustments into the working copy of '%1' "
       "and reset its filter sliders to neutral (undoable via Edit \u2192 Undo).\n\n"
       "Your original source file on disk is never modified.")
      .arg(QString::fromUtf8(
        mdl::materialComponentSlotLabel(slot).data(),
        static_cast<qsizetype>(mdl::materialComponentSlotLabel(slot).size()))),
    QMessageBox::Ok | QMessageBox::Cancel,
    QMessageBox::Cancel);
  if (answer != QMessageBox::Ok)
  {
    return;
  }

  if (auto baked = mdl::resolveFilteredSlotImage(m_spec, m_images, slot))
  {
    const auto beforeImg = m_images.slotImages[slotIdx(slot)];
    const auto beforeF = m_spec.filters;
    const auto beforeC = m_spec.rmaoChannels;

    const size_t cmdBytes = beforeImg.has_value() ? beforeImg->pixels.size() : 0u;
    if (cmdBytes > 0u && m_bakeUndoBytes + cmdBytes > MaxBakeUndoBytes)
    {
      markNonUndoableDirty();
      m_undoStack->clear();
    }

    m_images.setSlotImage(slot, std::move(*baked));
    syncSlotProxies(slot);
    m_spec.filters[slotIdx(slot)] = img::ImageFilterParams{};

    m_undoStack->push(new BakeSlotUndoCommand{
      this,
      tr("Bake Slot Filters"),
      slot,
      false,
      mdl::RmaoChannel::Roughness,
      beforeImg,
      beforeF,
      beforeC,
      m_spec.filters,
      m_spec.rmaoChannels});

    syncFilterControlsFromActiveSlot();
    syncSlotRow(slot);
    bumpFilterMergeEpoch();
    updateDirtyState();
    markPreviewDirty(dirtyFlagForSlot(slot));
    updatePreviewAndMtr();
  }
}

void MaterialAssemblerWidget::bakeActiveRmaoChannel()
{
  const auto ch = m_activeRmaoChannel;
  const auto src = mdl::rmaoChannelSource(m_spec, m_images, ch);
  if (src == mdl::RmaoChannelSource::Default || m_spec.rmaoChannels[rmaoIdx(ch)].isIdentity())
  {
    return;
  }

  const auto sv = mdl::rmaoChannelLabel(ch);
  const auto label = QString::fromUtf8(sv.data(), static_cast<qsizetype>(sv.size()));
  const auto answer = QMessageBox::warning(
    this,
    tr("Bake Filter Adjustments?"),
    tr("This will bake the current %1 adjustments into the working copy and reset its "
       "sliders to neutral (undoable via Edit \u2192 Undo).\n\n"
       "Other RMAO channels and your original source files on disk are never modified.")
      .arg(label),
    QMessageBox::Ok | QMessageBox::Cancel,
    QMessageBox::Cancel);
  if (answer != QMessageBox::Ok)
  {
    return;
  }

  const auto targetSlot = (src == mdl::RmaoChannelSource::IndividualSlot)
                            ? mdl::slotForRmaoChannel(ch)
                            : mdl::MaterialComponentSlot::RmaoPacked;
  const auto beforeImg = m_images.slotImages[slotIdx(targetSlot)];
  const auto beforeF = m_spec.filters;
  const auto beforeC = m_spec.rmaoChannels;

  if (mdl::bakeRmaoChannel(m_spec, m_images, ch))
  {
    const size_t cmdBytes = beforeImg.has_value() ? beforeImg->pixels.size() : 0u;
    if (cmdBytes > 0u && m_bakeUndoBytes + cmdBytes > MaxBakeUndoBytes)
    {
      markNonUndoableDirty();
      m_undoStack->clear();
    }

    syncSlotProxies(targetSlot);
    m_undoStack->push(new BakeSlotUndoCommand{
      this,
      tr("Bake %1").arg(label),
      targetSlot,
      true,
      ch,
      beforeImg,
      beforeF,
      beforeC,
      m_spec.filters,
      m_spec.rmaoChannels});

    syncChannelControlsFromActiveChannel();
    bumpFilterMergeEpoch();
    updateDirtyState();
    markPreviewDirty(MaterialAssemblerPreviewWidget::DirtyRmao);
    updatePreviewAndMtr();
  }
}

void MaterialAssemblerWidget::adjustBakeUndoBytes(const ptrdiff_t delta)
{
  if (delta >= 0)
  {
    m_bakeUndoBytes += static_cast<size_t>(delta);
  }
  else
  {
    const auto sub = static_cast<size_t>(-delta);
    m_bakeUndoBytes = (m_bakeUndoBytes > sub) ? (m_bakeUndoBytes - sub) : 0u;
  }
}

void MaterialAssemblerWidget::restoreFilterSnapshot(
  const std::array<img::ImageFilterParams, mdl::MaterialComponentSlotCount>& filters,
  const std::array<img::ChannelAdjustParams, mdl::RmaoChannelCount>& rmaoChannels)
{
  m_spec.filters = filters;
  m_spec.rmaoChannels = rmaoChannels;
  syncFilterControlsFromActiveSlot();
  syncChannelControlsFromActiveChannel();
  for (const auto slot : {
         mdl::MaterialComponentSlot::BaseColor,
         mdl::MaterialComponentSlot::Normal,
         mdl::MaterialComponentSlot::Emissive,
         mdl::MaterialComponentSlot::LegacySpecular})
  {
    syncSlotRow(slot);
  }
  bumpFilterMergeEpoch();
  updateDirtyState();
  markPreviewDirty(MaterialAssemblerPreviewWidget::DirtyAll);
  updatePreviewAndMtr();
}

void MaterialAssemblerWidget::restoreSlotImageSnapshot(
  const mdl::MaterialComponentSlot slot,
  const std::optional<img::Image>& image,
  const std::array<img::ImageFilterParams, mdl::MaterialComponentSlotCount>& filters,
  const std::array<img::ChannelAdjustParams, mdl::RmaoChannelCount>& rmaoChannels)
{
  if (image.has_value())
  {
    m_images.setSlotImage(slot, *image);
  }
  else
  {
    m_images.clearSlot(slot);
  }
  syncSlotProxies(slot);
  restoreFilterSnapshot(filters, rmaoChannels);
}

void MaterialAssemblerWidget::redoBakeSnapshot(
  const mdl::MaterialComponentSlot slot,
  const bool isRmaoChannelBake,
  const mdl::RmaoChannel rmaoChannel,
  const std::optional<img::Image>& beforeImage,
  const std::array<img::ImageFilterParams, mdl::MaterialComponentSlotCount>& beforeFilters,
  const std::array<img::ChannelAdjustParams, mdl::RmaoChannelCount>& beforeChannels,
  const std::array<img::ImageFilterParams, mdl::MaterialComponentSlotCount>& afterFilters,
  const std::array<img::ChannelAdjustParams, mdl::RmaoChannelCount>& afterChannels)
{
  if (beforeImage.has_value())
  {
    m_images.setSlotImage(slot, *beforeImage);
  }
  else
  {
    m_images.clearSlot(slot);
  }
  m_spec.filters = beforeFilters;
  m_spec.rmaoChannels = beforeChannels;

  bool bakedOk = false;
  if (isRmaoChannelBake)
  {
    bakedOk = mdl::bakeRmaoChannel(m_spec, m_images, rmaoChannel);
  }
  else if (auto baked = mdl::resolveFilteredSlotImage(m_spec, m_images, slot))
  {
    m_images.setSlotImage(slot, std::move(*baked));
    bakedOk = true;
  }
  syncSlotProxies(slot);
  if (bakedOk)
  {
    restoreFilterSnapshot(afterFilters, afterChannels);
  }
  else
  {
    restoreFilterSnapshot(beforeFilters, beforeChannels);
  }
}

void MaterialAssemblerWidget::updateWorkflowVisibility()
{
  const bool isPbr = (m_spec.workflow == mdl::MaterialWorkflowMode::PbrRmao);
  for (const auto slot : {
         mdl::MaterialComponentSlot::RmaoPacked,
         mdl::MaterialComponentSlot::Roughness,
         mdl::MaterialComponentSlot::Metallic,
         mdl::MaterialComponentSlot::AmbientOcclusion,
         mdl::MaterialComponentSlot::Displacement})
  {
    if (auto* w = m_slotRows[slotIdx(slot)].container)
    {
      w->setVisible(isPbr);
    }
  }
  if (auto* w = m_slotRows[slotIdx(mdl::MaterialComponentSlot::LegacySpecular)].container)
  {
    w->setVisible(!isPbr);
  }

  // Enable/disable Displacement slot controls & Height tab according to RMAO alpha checkbox (D-MA-1)
  auto& dispRow = m_slotRows[slotIdx(mdl::MaterialComponentSlot::Displacement)];
  const bool dispEnabled = isPbr && m_spec.includeDisplacementAlpha;
  if (dispRow.selectBtn)
  {
    dispRow.selectBtn->setEnabled(dispEnabled);
  }
  if (dispRow.loadBtn)
  {
    dispRow.loadBtn->setEnabled(dispEnabled);
  }
  if (dispRow.clearBtn)
  {
    dispRow.clearBtn->setEnabled(
      dispEnabled && m_images.hasSlot(mdl::MaterialComponentSlot::Displacement));
  }
  // Keep active filter slot, checked row button, and stacked filter page in sync BEFORE
  // disabling the Height tab (so QTabBar doesn't jump arbitrarily to an adjacent tab).
  const bool activeIsPbrOnly =
    m_activeFilterSlot == mdl::MaterialComponentSlot::RmaoPacked
    || mdl::rmaoChannelForSlot(m_activeFilterSlot).has_value();
  if (!isPbr && activeIsPbrOnly)
  {
    selectActiveFilterSlot(mdl::MaterialComponentSlot::BaseColor);
  }
  else if (isPbr && m_activeFilterSlot == mdl::MaterialComponentSlot::LegacySpecular)
  {
    selectActiveFilterSlot(mdl::MaterialComponentSlot::BaseColor);
  }
  else if (isPbr && !m_spec.includeDisplacementAlpha)
  {
    if (m_activeFilterSlot == mdl::MaterialComponentSlot::Displacement)
    {
      selectActiveFilterSlot(mdl::MaterialComponentSlot::Roughness);
    }
    else if (m_activeRmaoChannel == mdl::RmaoChannel::Height)
    {
      selectActiveRmaoChannel(mdl::RmaoChannel::Roughness);
    }
  }

  if (m_rmaoChannelTabs)
  {
    m_rmaoChannelTabs->setTabEnabled(static_cast<int>(mdl::RmaoChannel::Height), dispEnabled);
    m_rmaoChannelTabs->setTabToolTip(
      static_cast<int>(mdl::RmaoChannel::Height),
      dispEnabled
        ? tr("Adjust Height / Displacement (RMAO Alpha channel)")
        : tr("Enable the Height / Disp checkbox above to include Height in _rmaod"));
  }
}

void MaterialAssemblerWidget::syncSlotProxies(const mdl::MaterialComponentSlot slot)
{
  const auto& nativeOpt = m_images.slotImages[slotIdx(slot)];
  if (nativeOpt.has_value() && nativeOpt->width > 0 && nativeOpt->height > 0)
  {
    m_previewSourceImages.setSlotImage(slot, downscaleProxyImage(*nativeOpt, MaxPreviewProxyDim));
    m_thumbSourceImages.setSlotImage(slot, downscaleProxyImage(*nativeOpt, MaxThumbProxyDim));
  }
  else
  {
    m_previewSourceImages.clearSlot(slot);
    m_thumbSourceImages.clearSlot(slot);
  }
}

void MaterialAssemblerWidget::rebuildAllProxies()
{
  for (size_t i = 0; i < mdl::MaterialComponentSlotCount; ++i)
  {
    syncSlotProxies(static_cast<mdl::MaterialComponentSlot>(i));
  }
}

mdl::MaterialAssemblerSpec MaterialAssemblerWidget::makeScaledSpecForImages(
  const mdl::MaterialAssemblerImages& proxyImages) const
{
  auto scaled = m_spec;
  for (size_t i = 0; i < mdl::MaterialComponentSlotCount; ++i)
  {
    const auto& nat = m_images.slotImages[i];
    const auto& prox = proxyImages.slotImages[i];
    if (nat.has_value() && prox.has_value() && nat->width > 0 && prox->width < nat->width)
    {
      const float ratio =
        static_cast<float>(prox->width) / static_cast<float>(nat->width);
      scaled.filters[i].blurRadius = std::max(0.5f, scaled.filters[i].blurRadius * ratio);
    }
  }
  for (size_t c = 0; c < mdl::RmaoChannelCount; ++c)
  {
    const auto ch = static_cast<mdl::RmaoChannel>(c);
    const auto srcKind = mdl::rmaoChannelSource(m_spec, m_images, ch);
    if (srcKind == mdl::RmaoChannelSource::Default)
    {
      continue;
    }
    const auto srcSlot = (srcKind == mdl::RmaoChannelSource::IndividualSlot)
                           ? mdl::slotForRmaoChannel(ch)
                           : mdl::MaterialComponentSlot::RmaoPacked;
    const auto& nat = m_images.slotImages[slotIdx(srcSlot)];
    const auto& prox = proxyImages.slotImages[slotIdx(srcSlot)];
    if (nat.has_value() && prox.has_value() && nat->width > 0 && prox->width < nat->width)
    {
      const float ratio =
        static_cast<float>(prox->width) / static_cast<float>(nat->width);
      scaled.rmaoChannels[c].blurRadius =
        std::max(0.5f, scaled.rmaoChannels[c].blurRadius * ratio);
    }
  }
  return scaled;
}

void MaterialAssemblerWidget::markPreviewDirty(const uint32_t mask)
{
  m_pendingPreviewDirtyMask |= mask;
}

void MaterialAssemblerWidget::schedulePreviewUpdate(const uint32_t dirtyMask)
{
  markPreviewDirty(dirtyMask);
  if (m_previewDebounce)
  {
    m_previewDebounce->start();
  }
  else
  {
    updatePreviewAndMtr();
  }
}

void MaterialAssemblerWidget::updateMtrTextOnly()
{
  const auto text = generatedMtrText();
  if (m_mtrPreview)
  {
    m_mtrPreview->setPlainText(
      text.empty()
        ? tr("// Enter a material name and load at least a Base Color image to preview .mtr output.")
        : QString::fromStdString(text));
  }
}

void MaterialAssemblerWidget::updatePreviewAndMtr()
{
  if (m_previewDebounce && m_previewDebounce->isActive())
  {
    m_previewDebounce->stop();
  }

  updateMtrTextOnly();

  if (m_pendingSlotThumbnailMask != 0u)
  {
    const uint32_t mask = m_pendingSlotThumbnailMask;
    m_pendingSlotThumbnailMask = 0u;
    for (size_t i = 0; i < mdl::MaterialComponentSlotCount; ++i)
    {
      if ((mask & (1u << i)) != 0u)
      {
        syncSlotRow(static_cast<mdl::MaterialComponentSlot>(i));
      }
    }
  }

  const uint32_t dirtyMask =
    (m_pendingPreviewDirtyMask != 0u) ? m_pendingPreviewDirtyMask
                                      : MaterialAssemblerPreviewWidget::DirtyAll;
  m_pendingPreviewDirtyMask = 0u;

  const auto previewSpec = makeScaledSpecForImages(m_previewSourceImages);

  if ((dirtyMask & MaterialAssemblerPreviewWidget::DirtyRmao) != 0u)
  {
    m_cachedPreviewEffectiveRmao =
      (m_spec.workflow == mdl::MaterialWorkflowMode::PbrRmao)
        ? mdl::resolveEffectiveRmaoImage(previewSpec, m_previewSourceImages)
        : std::nullopt;
    syncRmaoThumbnailsFromEffective(m_cachedPreviewEffectiveRmao);
  }

  if (m_previewWidget)
  {
    m_previewWidget->updateMaterial(
      previewSpec, m_previewSourceImages, m_cachedPreviewEffectiveRmao, dirtyMask);
  }
}

void MaterialAssemblerWidget::setDirty(const bool dirty)
{
  if (m_dirty != dirty)
  {
    m_dirty = dirty;
    emit dirtyStateChanged(m_dirty);
  }
}

bool MaterialAssemblerWidget::hasAnyNonIdentityFilters() const
{
  for (const auto slot : {
         mdl::MaterialComponentSlot::BaseColor,
         mdl::MaterialComponentSlot::Normal,
         mdl::MaterialComponentSlot::Emissive,
         mdl::MaterialComponentSlot::LegacySpecular})
  {
    if (m_images.hasSlot(slot) && !m_spec.filters[slotIdx(slot)].isIdentity())
    {
      return true;
    }
  }
  if (m_spec.workflow == mdl::MaterialWorkflowMode::PbrRmao)
  {
    for (size_t c = 0; c < 3u; ++c)
    {
      if (!m_spec.rmaoChannels[c].isIdentity())
      {
        return true;
      }
    }
    if (m_spec.includeDisplacementAlpha && !m_spec.rmaoChannels[3u].isIdentity())
    {
      return true;
    }
  }
  return false;
}

void MaterialAssemblerWidget::resetNewMaterial()
{
  m_spec = mdl::MaterialAssemblerSpec{};
  m_spec.defaultDensity = mdl::HotspotDefaultDensity;
  m_images.clearAll();
  m_previewSourceImages.clearAll();
  m_thumbSourceImages.clearAll();
  m_cachedPreviewEffectiveRmao.reset();
  m_undoStack->clear();
  m_undoStack->setClean();
  m_nonUndoableDirty = false;
  bumpFilterMergeEpoch();
  m_lastSavedRegisteredName.clear();
  m_selectedMtrFile.clear();
  m_savedDeclPath.clear();
  if (m_createHotspotBtn)
  {
    m_createHotspotBtn->setEnabled(false);
  }
  m_activeFilterSlot = mdl::MaterialComponentSlot::BaseColor;
  m_activeRmaoChannel = mdl::RmaoChannel::Roughness;
  refreshFolderList();
  syncUiFromSpec();
  updateWorkflowVisibility();
  markPreviewDirty(MaterialAssemblerPreviewWidget::DirtyAll);
  updatePreviewAndMtr();
  updateDirtyState();
  emit materialTitleChanged(tr("Untitled Material"));
}

void MaterialAssemblerWidget::setSlotImage(
  const mdl::MaterialComponentSlot slot,
  img::Image image,
  const std::filesystem::path& sourcePath)
{
  markNonUndoableDirty();
  m_undoStack->clear();
  m_images.setSlotImage(slot, std::move(image));
  syncSlotProxies(slot);
  m_spec.sourcePaths[slotIdx(slot)] = sourcePath;

  if (slot == mdl::MaterialComponentSlot::Displacement && !m_spec.includeDisplacementAlpha)
  {
    m_spec.includeDisplacementAlpha = true;
    if (m_displacementAlphaCheck)
    {
      const bool prev = m_updatingUi;
      m_updatingUi = true;
      m_displacementAlphaCheck->setChecked(true);
      m_updatingUi = prev;
    }
    updateWorkflowVisibility();
  }
  if (
    slot == mdl::MaterialComponentSlot::LegacySpecular
    && m_spec.workflow != mdl::MaterialWorkflowMode::LegacySpecular)
  {
    m_spec.workflow = mdl::MaterialWorkflowMode::LegacySpecular;
    const bool prev = m_updatingUi;
    m_updatingUi = true;
    const int idx =
      m_workflowCombo->findData(static_cast<int>(mdl::MaterialWorkflowMode::LegacySpecular));
    if (idx >= 0)
    {
      m_workflowCombo->setCurrentIndex(idx);
    }
    m_updatingUi = prev;
    updateWorkflowVisibility();
  }

  syncSlotRow(slot);
  syncChannelControlsFromActiveChannel();
  markPreviewDirty(dirtyFlagForSlot(slot) | MaterialAssemblerPreviewWidget::DirtySpec);
  updatePreviewAndMtr();
}

void MaterialAssemblerWidget::clearSlotImage(const mdl::MaterialComponentSlot slot)
{
  markNonUndoableDirty();
  m_undoStack->clear();
  m_images.clearSlot(slot);
  syncSlotProxies(slot);
  m_spec.sourcePaths[slotIdx(slot)].clear();
  m_spec.filters[slotIdx(slot)] = img::ImageFilterParams{};
  if (const auto ch = mdl::rmaoChannelForSlot(slot))
  {
    m_spec.rmaoChannels[rmaoIdx(*ch)] = img::ChannelAdjustParams{};
  }
  syncSlotRow(slot);
  if (m_activeFilterSlot == slot)
  {
    syncFilterControlsFromActiveSlot();
  }
  syncChannelControlsFromActiveChannel();
  markPreviewDirty(dirtyFlagForSlot(slot) | MaterialAssemblerPreviewWidget::DirtySpec);
  updatePreviewAndMtr();
}

void MaterialAssemblerWidget::importImageFiles(
  const std::vector<std::filesystem::path>& paths)
{
  const auto self = QPointer<MaterialAssemblerWidget>{this};
  for (const auto& path : paths)
  {
    if (!self)
    {
      return;
    }
    auto imgRes = mdl::loadImageFromDiskPath(path);
    if (imgRes.is_error())
    {
      QMessageBox::warning(
        this,
        tr("Image Import Failed"),
        QString::fromStdString(std::get<Error>(imgRes.error()).msg));
      if (!self)
      {
        return;
      }
      continue;
    }

    // D-MA-7: ALWAYS prompt "Which PBR component?" — NEVER guess from filename suffix
    const auto chosen =
      MaterialComponentDialog::chooseComponent(path, &imgRes.value(), this);
    if (!self)
    {
      return;
    }
    if (!chosen.has_value())
    {
      continue;
    }

    setSlotImage(*chosen, std::move(imgRes.value()), path);
    selectActiveFilterSlot(*chosen);

    if (m_spec.name.empty() && *chosen == mdl::MaterialComponentSlot::BaseColor)
    {
      m_spec.name = mdl::sanitizeMaterialIdentifier(path.stem().string());
      const bool prev = m_updatingUi;
      m_updatingUi = true;
      m_nameEdit->setText(QString::fromStdString(m_spec.name));
      m_updatingUi = prev;
      updatePreviewAndMtr();
      emit materialTitleChanged(
        m_spec.name.empty() ? tr("Untitled Material") : QString::fromStdString(m_spec.name));
    }
  }
}

bool MaterialAssemblerWidget::saveMaterial()
{
  const auto cleanName = mdl::sanitizeMaterialIdentifier(m_spec.name);
  if (cleanName.empty())
  {
    QMessageBox::warning(
      this, tr("Save Material"), tr("Please enter a valid material name before saving."));
    m_nameEdit->setFocus();
    return false;
  }
  if (!m_images.hasSlot(mdl::MaterialComponentSlot::BaseColor))
  {
    QMessageBox::warning(
      this, tr("Save Material"), tr("Please load a Base Color image before saving."));
    return false;
  }

  const auto modRoot = resolveModRoot();
  auto chosenMtrFile = std::string{};
  const auto rawMtrFile =
    m_mtrFileCombo ? m_mtrFileCombo->currentText().trimmed().toStdString()
                   : m_selectedMtrFile;

  if (rawMtrFile.empty())
  {
    auto dlg = QDialog{this};
    dlg.setWindowTitle(tr("Choose Material File"));
    dlg.setModal(true);
    dlg.setMinimumWidth(360);

    auto* prompt =
      new QLabel{tr("Which .mtr file should hold this material?"), &dlg};
    prompt->setWordWrap(true);

    auto* combo = new QComboBox{&dlg};
    combo->setEditable(true);
    combo->setInsertPolicy(QComboBox::NoInsert);
    for (const auto& mtrFile : mdl::listMaterialMtrFiles(modRoot))
    {
      combo->addItem(QString::fromStdString(mtrFile));
    }
    const auto defaultFile =
      !m_lastSavedMtrFile.empty()
        ? m_lastSavedMtrFile
        : mdl::materialMtrFilename(m_spec.folder, m_spec.name);
    combo->setCurrentText(QString::fromStdString(defaultFile));
    if (auto* le = combo->lineEdit())
    {
      le->selectAll();
    }

    auto* buttons =
      new QDialogButtonBox{QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg};
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);

    auto updateOk = [buttons, combo]() {
      if (auto* okBtn = buttons->button(QDialogButtonBox::Ok))
      {
        okBtn->setEnabled(
          !mdl::sanitizeMtrFileName(combo->currentText().toStdString()).empty());
      }
    };
    QObject::connect(combo, &QComboBox::currentTextChanged, &dlg, [updateOk](const QString&) {
      updateOk();
    });
    updateOk();

    auto* dlgLayout = new QVBoxLayout{&dlg};
    dlgLayout->addWidget(prompt);
    dlgLayout->addWidget(combo);
    dlgLayout->addWidget(buttons);

    if (dlg.exec() != QDialog::Accepted)
    {
      return false;
    }

    chosenMtrFile = mdl::sanitizeMtrFileName(combo->currentText().toStdString());
    if (chosenMtrFile.empty())
    {
      return false;
    }

    m_selectedMtrFile = chosenMtrFile;
    if (m_mtrFileCombo)
    {
      const bool prev = m_updatingUi;
      m_updatingUi = true;
      m_mtrFileCombo->setCurrentText(QString::fromStdString(chosenMtrFile));
      m_updatingUi = prev;
    }
  }
  else
  {
    chosenMtrFile = mdl::sanitizeMtrFileName(rawMtrFile);
    if (chosenMtrFile.empty())
    {
      QMessageBox::warning(
        this,
        tr("Save Material"),
        tr("Invalid material file name '%1'. Use letters, digits, underscores, or "
           "hyphens without folder separators.")
          .arg(QString::fromStdString(rawMtrFile)));
      if (m_mtrFileCombo)
      {
        m_mtrFileCombo->setFocus();
      }
      return false;
    }
  }

  const auto declPath = mdl::materialDeclPath(m_spec.folder, m_spec.name);
  const auto newDeclText = generatedMtrText();
  const auto matDir = modRoot / "materials";
  const auto targetMtrPath = matDir / chosenMtrFile;
  auto eqEc = std::error_code{};
  const auto sameFile =
    !m_spec.loadedMtrPath.empty()
    && std::filesystem::equivalent(m_spec.loadedMtrPath, targetMtrPath, eqEc) && !eqEc;
  const auto confirmLostLines =
    [this, &declPath](
      const std::string& fileName, const std::vector<std::string>& lostLines) -> bool {
    constexpr size_t maxShownLines = 12u;
    auto linesText = QString{};
    const auto shownCount = std::min(lostLines.size(), maxShownLines);
    for (size_t i = 0; i < shownCount; ++i)
    {
      if (i > 0)
      {
        linesText += "\n";
      }
      linesText += "  " + QString::fromStdString(lostLines[i]);
    }
    if (lostLines.size() > maxShownLines)
    {
      linesText += tr("\n... and %1 more").arg(lostLines.size() - maxShownLines);
    }

    auto box = QMessageBox{this};
    box.setIcon(QMessageBox::Warning);
    box.setWindowTitle(tr("Replace Material Declaration?"));
    box.setText(
      tr("'%1' already holds '%2'. These lines are not kept by the Material "
         "Assembler and will be gone:\n\n%3")
        .arg(QString::fromStdString(fileName))
        .arg(QString::fromStdString(declPath))
        .arg(linesText));
    auto* replaceBtn = box.addButton(tr("Replace"), QMessageBox::AcceptRole);
    auto* cancelBtn = box.addButton(QMessageBox::Cancel);
    box.setDefaultButton(cancelBtn);
    box.exec();
    return box.clickedButton() == replaceBtn;
  };

  auto ec = std::error_code{};
  if (std::filesystem::is_regular_file(targetMtrPath, ec))
  {
    auto in = std::ifstream{targetMtrPath, std::ios::binary};
    if (in.is_open())
    {
      const auto existingText = std::string{
        std::istreambuf_iterator<char>{in}, std::istreambuf_iterator<char>{}};
      if (const auto existingDecl = mdl::materialDeclText(existingText, declPath))
      {
        const auto lostLines = mdl::materialDeclLinesLost(*existingDecl, newDeclText);
        const auto key = writtenDeclKey(targetMtrPath, declPath);
        const auto writtenIt = m_lastWrittenDecls.find(key);
        const auto matchesLastWritten =
          writtenIt != m_lastWrittenDecls.end()
          && foldWhitespace(*existingDecl) == writtenIt->second;

        const auto sameMaterialInSameFile =
          sameFile
          && mdl::canonicalIdTech4DeclName(m_savedDeclPath)
               == mdl::canonicalIdTech4DeclName(declPath);

        if (!lostLines.empty() && !matchesLastWritten)
        {
          if (!confirmLostLines(chosenMtrFile, lostLines))
          {
            return false;
          }
        }
        else if (!sameMaterialInSameFile)
        {
          const auto overwriteChoice = QMessageBox::question(
            this,
            tr("Overwrite Material?"),
            tr("Material '%1' already exists in '%2'.\n\nOverwrite this material "
               "declaration?")
              .arg(QString::fromStdString(declPath))
              .arg(QString::fromStdString(chosenMtrFile)),
            QMessageBox::Yes | QMessageBox::No,
            QMessageBox::No);
          if (overwriteChoice != QMessageBox::Yes)
          {
            return false;
          }
        }
      }
    }
  }

  ec.clear();
  const auto isMovingSameDecl =
    !m_spec.loadedMtrPath.empty() && !sameFile && !m_spec.loadedDeclPath.empty()
    && mdl::canonicalIdTech4DeclName(m_spec.loadedDeclPath)
         == mdl::canonicalIdTech4DeclName(declPath)
    && isDirectlyInDirectory(m_spec.loadedMtrPath, matDir);
  if (isMovingSameDecl && std::filesystem::is_regular_file(m_spec.loadedMtrPath, ec))
  {
    auto in = std::ifstream{m_spec.loadedMtrPath, std::ios::binary};
    if (in.is_open())
    {
      const auto sourceText = std::string{
        std::istreambuf_iterator<char>{in}, std::istreambuf_iterator<char>{}};
      if (const auto sourceDecl = mdl::materialDeclText(sourceText, declPath))
      {
        const auto lostLines = mdl::materialDeclLinesLost(*sourceDecl, newDeclText);
        const auto key = writtenDeclKey(m_spec.loadedMtrPath, declPath);
        const auto writtenIt = m_lastWrittenDecls.find(key);
        const auto matchesLastWritten =
          writtenIt != m_lastWrittenDecls.end()
          && foldWhitespace(*sourceDecl) == writtenIt->second;

        if (
          !lostLines.empty() && !matchesLastWritten
          && !confirmLostLines(m_spec.loadedMtrPath.filename().string(), lostLines))
        {
          return false;
        }
      }
    }
  }

  if (hasAnyNonIdentityFilters())
  {
    const auto choice = QMessageBox::question(
      this,
      tr("Bake Filter Adjustments?"),
      tr("One or more components have active filter adjustments.\n\n"
         "Saving will bake these adjustments into auto-named output copies "
         "under the mod folder (no adjustment stack is saved). Your original dragged-in "
         "source files remain untouched.\n\n"
         "Continue saving?"),
      QMessageBox::Save | QMessageBox::Cancel,
      QMessageBox::Save);
    if (choice != QMessageBox::Save)
    {
      return false;
    }
  }

  const auto saveRes =
    mdl::saveAssembledMaterial(modRoot, m_spec, m_images, chosenMtrFile);
  if (saveRes.is_error())
  {
    QMessageBox::warning(
      this,
      tr("Save Material Failed"),
      QString::fromStdString(std::get<Error>(saveRes.error()).msg));
    return false;
  }

  const auto& saved = saveRes.value();
  const auto savedFileName = saved.mtrPath.filename().string();
  m_spec.mtrFile = savedFileName;
  m_spec.loadedMtrPath = saved.mtrPath;
  m_spec.loadedDeclPath = saved.declPath;
  m_selectedMtrFile = savedFileName;
  m_lastSavedMtrFile = savedFileName;
  m_savedDeclPath = saved.declPath;
  m_lastWrittenDecls[writtenDeclKey(saved.mtrPath, saved.declPath)] =
    foldWhitespace(newDeclText);
  if (saved.movedFromMtrPath.has_value())
  {
    m_lastWrittenDecls.erase(writtenDeclKey(*saved.movedFromMtrPath, saved.declPath));
  }

  mdl::reloadMaterial(
    m_document.map(), saved.mtrPath, saved.declPath, saved.movedFromMtrPath);

  m_lastSavedRegisteredName = registeredNameForDecl(saved.declPath);
  if (m_createHotspotBtn)
  {
    m_createHotspotBtn->setEnabled(!m_lastSavedRegisteredName.empty());
  }

  m_undoStack->setClean();
  m_nonUndoableDirty = false;
  updateDirtyState();
  refreshFolderList();
  if (m_mtrFileCombo)
  {
    const bool prev = m_updatingUi;
    m_updatingUi = true;
    m_mtrFileCombo->setCurrentText(QString::fromStdString(savedFileName));
    m_updatingUi = prev;
  }
  emit materialSaved(saved.declPath, m_lastSavedRegisteredName);

  auto infoMsg = tr("Saved material '%1'\n.mtr: %2\nImages written: %3")
                   .arg(QString::fromStdString(saved.declPath))
                   .arg(pathAsQString(saved.mtrPath))
                   .arg(saved.writtenImagePaths.size());
  if (saved.movedFromMtrPath.has_value())
  {
    infoMsg += tr("\nMoved from: %1").arg(pathAsQString(*saved.movedFromMtrPath));
  }
  else if (saved.untouchedSourceMtrPath.has_value())
  {
    infoMsg +=
      tr("\nSaved as a new declaration; original file left untouched: %1")
        .arg(pathAsQString(*saved.untouchedSourceMtrPath));
  }
  QMessageBox::information(this, tr("Material Saved"), infoMsg);
  return true;
}

bool MaterialAssemblerWidget::confirmDiscardChanges()
{
  if (!m_dirty)
  {
    return true;
  }
  const auto matName = m_spec.name.empty() ? tr("Untitled Material")
                                           : QString::fromStdString(m_spec.name);
  const auto choice = QMessageBox::question(
    this,
    tr("Unsaved Material"),
    tr("Save changes to material '%1' before continuing?").arg(matName),
    QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel,
    QMessageBox::Save);
  if (choice == QMessageBox::Cancel)
  {
    return false;
  }
  if (choice == QMessageBox::Save && !saveMaterial())
  {
    return false;
  }
  return true;
}

bool MaterialAssemblerWidget::loadExistingMaterial()
{
  if (!confirmDiscardChanges())
  {
    return false;
  }
  const auto modRoot = resolveModRoot();
  const auto startDir = modRoot / "materials";
  const auto file = QFileDialog::getOpenFileName(
    this,
    tr("Load Existing Material (.mtr)"),
    pathAsQString(std::filesystem::is_directory(startDir) ? startDir : modRoot),
    tr("Doom 3 Material Files (*.mtr);;All Files (*)"));
  if (file.isEmpty())
  {
    return false;
  }

  const auto mtrPath = pathFromQString(file);
  auto chosenDecl = std::optional<std::string>{};
  {
    auto in = std::ifstream{mtrPath, std::ios::binary};
    if (in.is_open())
    {
      const auto mtrText = std::string{
        std::istreambuf_iterator<char>{in}, std::istreambuf_iterator<char>{}};
      const auto declNames = mdl::listMaterialDeclNames(mtrText);
      if (declNames.size() > 1u)
      {
        auto dlg = QDialog{this};
        dlg.setWindowTitle(tr("Choose Material Declaration"));
        dlg.setModal(true);
        dlg.setMinimumSize(380, 320);

        auto* prompt = new QLabel{
          tr("'%1' contains %2 materials. Choose one to load:")
            .arg(pathAsQString(mtrPath.filename()))
            .arg(declNames.size()),
          &dlg};
        prompt->setWordWrap(true);

        auto* list = new QListWidget{&dlg};
        for (const auto& name : declNames)
        {
          list->addItem(QString::fromStdString(name));
        }
        list->setCurrentRow(0);
        QObject::connect(
          list, &QListWidget::itemDoubleClicked, &dlg, [&](QListWidgetItem*) {
            dlg.accept();
          });

        auto* buttons =
          new QDialogButtonBox{QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg};
        QObject::connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
        QObject::connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);

        auto* dlgLayout = new QVBoxLayout{&dlg};
        dlgLayout->addWidget(prompt);
        dlgLayout->addWidget(list, 1);
        dlgLayout->addWidget(buttons);

        if (dlg.exec() != QDialog::Accepted)
        {
          return false;
        }
        if (const auto* item = list->currentItem())
        {
          chosenDecl = item->text().toStdString();
        }
      }
    }
  }

  return loadMaterialFromMtrUnchecked(modRoot, mtrPath, chosenDecl);
}

bool MaterialAssemblerWidget::loadMaterialFromMtr(
  const std::filesystem::path& mtrPath, const std::optional<std::string>& declName)
{
  if (!confirmDiscardChanges())
  {
    return false;
  }
  return loadMaterialFromMtrUnchecked(resolveModRoot(), mtrPath, declName);
}

bool MaterialAssemblerWidget::loadMaterialFromMtrUnchecked(
  const std::filesystem::path& modRoot,
  const std::filesystem::path& mtrPath,
  const std::optional<std::string>& chosenDecl)
{
  auto loadedRes = mdl::loadAssembledMaterialFromMtr(modRoot, mtrPath, chosenDecl);
  if (loadedRes.is_error())
  {
    QMessageBox::warning(
      this,
      tr("Load Material Failed"),
      QString::fromStdString(std::get<Error>(loadedRes.error()).msg));
    return false;
  }

  const auto loadedDeclPath = std::move(loadedRes.value().loadedDeclPath);
  const auto loadedDeclText = std::move(loadedRes.value().loadedDeclText);
  m_spec = std::move(loadedRes.value().spec);
  m_selectedMtrFile = m_spec.mtrFile;
  m_images = std::move(loadedRes.value().images);
  rebuildAllProxies();
  m_cachedPreviewEffectiveRmao.reset();
  m_undoStack->clear();
  m_undoStack->setClean();
  m_nonUndoableDirty = false;
  bumpFilterMergeEpoch();
  m_activeFilterSlot = mdl::MaterialComponentSlot::BaseColor;
  m_activeRmaoChannel = mdl::RmaoChannel::Roughness;
  const auto decl = mdl::materialDeclPath(m_spec.folder, m_spec.name);
  const auto canonicalLoadedDecl = mdl::canonicalIdTech4DeclName(loadedDeclPath);
  m_savedDeclPath = loadedDeclPath;
  const auto candidateRegisteredName = registeredNameForDecl(canonicalLoadedDecl);
  if (
    !candidateRegisteredName.empty()
    && m_document.map().materialManager().material(candidateRegisteredName) != nullptr)
  {
    m_lastSavedRegisteredName = candidateRegisteredName;
  }
  else
  {
    m_lastSavedRegisteredName.clear();
  }
  if (m_createHotspotBtn)
  {
    m_createHotspotBtn->setEnabled(!m_lastSavedRegisteredName.empty());
  }

  if (
    !loadedDeclText.empty()
    && canonicalLoadedDecl == mdl::canonicalIdTech4DeclName(decl)
    && mdl::materialDeclLinesLost(loadedDeclText, generatedMtrText()).empty())
  {
    m_lastWrittenDecls[writtenDeclKey(mtrPath, decl)] = foldWhitespace(loadedDeclText);
  }
  else if (!decl.empty())
  {
    m_lastWrittenDecls.erase(writtenDeclKey(mtrPath, decl));
  }

  refreshFolderList();
  syncUiFromSpec();
  updateWorkflowVisibility();
  markPreviewDirty(MaterialAssemblerPreviewWidget::DirtyAll);
  updatePreviewAndMtr();
  updateDirtyState();
  emit materialTitleChanged(
    m_spec.name.empty() ? tr("Untitled Material") : QString::fromStdString(m_spec.name));

  if (!canonicalLoadedDecl.empty() && !canonicalLoadedDecl.starts_with("textures/"))
  {
    const auto targetDecl = decl.empty() ? std::string{"textures/..."} : decl;
    QMessageBox::information(
      this,
      tr("Material Outside textures/"),
      tr("This material is not under textures/. Saving it here makes a new material "
         "%1; the original stays as it is.")
        .arg(QString::fromStdString(targetDecl)));
  }
  return true;
}

void MaterialAssemblerWidget::dragEnterEvent(QDragEnterEvent* event)
{
  if (!extractImageUrls(event->mimeData()).empty())
  {
    event->acceptProposedAction();
    return;
  }
  QWidget::dragEnterEvent(event);
}

void MaterialAssemblerWidget::dropEvent(QDropEvent* event)
{
  auto paths = extractImageUrls(event->mimeData());
  if (!paths.empty())
  {
    event->acceptProposedAction();
    QTimer::singleShot(
      0,
      this,
      [self = QPointer<MaterialAssemblerWidget>{this}, paths = std::move(paths)]() {
        if (self)
        {
          self->importImageFiles(paths);
        }
      });
    return;
  }
  QWidget::dropEvent(event);
}

} // namespace tb::ui
