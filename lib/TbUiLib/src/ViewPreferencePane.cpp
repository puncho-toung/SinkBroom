/*
 Copyright (C) 2010 Kristian Duske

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
 along with TrenchBroom.  If not, see <http://www.gnu.org/licenses/>.
 */

#include "ui/ViewPreferencePane.h"

#include <QBoxLayout>
#include <QCheckBox>
#include <QComboBox>
#include <QLabel>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QtGlobal>

#include "base/PreferenceManager.h"
#include "gl/MiniGl.h"
#include "prefs/Preferences.h"
#include "ui/FormWithSectionsLayout.h"
#include "ui/QStyleUtils.h"
#include "ui/SinkChromeStyle.h"
#include "ui/SliderWithLabel.h"
#include "ui/ViewConstants.h"

#include "kd/contracts.h"
#include "kd/range_utils.h"

#include "vm/scalar.h"

#include <array>
#include <string>

namespace tb::ui
{
namespace
{
struct FilterMode
{
  int minFilter;
  int magFilter;
  std::string name;
};

const auto FilterModes = std::array<FilterMode, 6>{
  FilterMode{GL_NEAREST, GL_NEAREST, "Nearest"},
  FilterMode{GL_NEAREST_MIPMAP_NEAREST, GL_NEAREST, "Nearest (mipmapped)"},
  FilterMode{GL_NEAREST_MIPMAP_LINEAR, GL_NEAREST, "Nearest (mipmapped, interpolated)"},
  FilterMode{GL_LINEAR, GL_LINEAR, "Linear"},
  FilterMode{GL_LINEAR_MIPMAP_NEAREST, GL_LINEAR, "Linear (mipmapped)"},
  FilterMode{GL_LINEAR_MIPMAP_LINEAR, GL_LINEAR, "Linear (mipmapped, interpolated)"},
};

std::optional<size_t> findFilterMode(const int minFilter, const int magFilter)
{
  return kdl::index_of(FilterModes, [&](const FilterMode& filterMode) {
    return filterMode.minFilter == minFilter && filterMode.magFilter == magFilter;
  });
}

constexpr int brightnessToUI(const float value)
{
  return int(vm::round(100.0f * (value - 1.0f)));
}

constexpr float brightnessFromUI(const int value)
{
  return (float(value) / 100.0f) + 1.0f;
}

static_assert(0 == brightnessToUI(brightnessFromUI(0)));

} // namespace

ViewPreferencePane::ViewPreferencePane(QWidget* parent)
  : PreferencePane{parent}
{
  createGui();
  bindEvents();
}

void ViewPreferencePane::createGui()
{
  auto* viewPreferences = createViewPreferences();

  auto* layout = new QVBoxLayout{};
  layout->setContentsMargins(QMargins{});
  layout->setSpacing(0);
  layout->addSpacing(LayoutConstants::NarrowVMargin);
  layout->addWidget(viewPreferences, 1);
  layout->addSpacing(LayoutConstants::MediumVMargin);

  createScrollableContent(layout);
}

QWidget* ViewPreferencePane::createViewPreferences()
{
  auto* viewBox = new QWidget{this};

  m_themeCombo = new QComboBox{};
  m_themeCombo->addItems({
    QString::fromStdString(Preferences::SystemTheme),
    QString::fromStdString(Preferences::DarkTheme),
    QString::fromStdString(Preferences::RoyalTheme),
    QString::fromStdString(Preferences::GoldnightTheme),
    QString::fromStdString(Preferences::EmeralisTheme),
    QString::fromStdString(Preferences::OssuaryTheme),
  });
  auto* themeInfo = new QLabel{};
  themeInfo->setText(tr("Requires restart after changing"));
  setInfoStyle(themeInfo);
  auto* themeLayout = new QHBoxLayout{};
  themeLayout->addWidget(m_themeCombo);
  themeLayout->addSpacing(LayoutConstants::NarrowHMargin);
  themeLayout->addWidget(themeInfo);
  themeLayout->setContentsMargins(0, 0, 0, 0);

  m_chromeShapeCombo = new QComboBox{};
  m_chromeShapeCombo->addItems({
    QString::fromStdString(Preferences::ChromeShapeStandard),
    QString::fromStdString(Preferences::ChromeShapeBeveled),
    QString::fromStdString(Preferences::ChromeShapeCrescentSpire),
  });
  m_chromeShapeCombo->setToolTip(
    "Sets the UI chrome silhouette (Standard rectangular, Beveled chamfered/notched, "
    "or Crescent Spire gothic-arched).");

  m_paneOpacitySlider = new SliderWithLabel{50, 100};
  m_paneOpacitySlider->setMaximumWidth(400);
  m_paneOpacitySlider->setToolTip(
    "Sets the opacity of translucent UI panes over the window backdrop (50-100%).");

  m_shadingIntensitySlider = new SliderWithLabel{0, 100};
  m_shadingIntensitySlider->setMaximumWidth(400);
  m_shadingIntensitySlider->setToolTip(
    "Sets the depth of directional shading, bevel sheen, and rim glow (0-100%).");

  m_layoutCombo = new QComboBox{};
  m_layoutCombo->setToolTip("Sets the layout of the editing views.");
  m_layoutCombo->addItem("One Pane");
  m_layoutCombo->addItem("Two Panes");
  m_layoutCombo->addItem("Three Panes");
  m_layoutCombo->addItem("Four Panes");

  m_link2dCameras = new QCheckBox{"Sync 2D views"};
  m_link2dCameras->setToolTip("All 2D views pan and zoom together.");

  auto* viewLayoutLayout = new QHBoxLayout{};
  viewLayoutLayout->addWidget(m_layoutCombo);
  viewLayoutLayout->addSpacing(LayoutConstants::NarrowHMargin);
  viewLayoutLayout->addWidget(m_link2dCameras);
  viewLayoutLayout->setContentsMargins(0, 0, 0, 0);

  m_brightnessSlider = new SliderWithLabel{brightnessToUI(0.0f), brightnessToUI(2.0f)};
  m_brightnessSlider->setMaximumWidth(400);
  m_brightnessSlider->setToolTip(
    "Sets the brightness for materials and model skins in the 3D editing view.");
  m_gridAlphaSlider = new SliderWithLabel{0, 100};
  m_gridAlphaSlider->setMaximumWidth(400);
  m_gridAlphaSlider->setToolTip(
    "Sets the visibility of the grid lines in the 3D editing view.");
  m_grid3DHighlightRadiusSlider = new SliderWithLabel{0, 16};
  m_grid3DHighlightRadiusSlider->setMaximumWidth(400);
  m_grid3DHighlightRadiusSlider->setToolTip(
    "Sets the radius (in grid squares) of the 3D empty-space grid highlight sphere "
    "around the cursor (0 turns highlights off).");
  m_show3DGridLattice = new QCheckBox{};
  m_show3DGridLattice->setToolTip(
    "Toggle showing the 3D empty-space grid lattice around the camera.");
  m_fovSlider = new SliderWithLabel{50, 150};
  m_fovSlider->setMaximumWidth(400);
  m_fovSlider->setToolTip("Sets the field of vision in the 3D editing view.");

  m_showAxes = new QCheckBox{};
  m_showAxes->setToolTip(
    "Toggle showing the coordinate system axes in the 3D editing view.");

  m_filterModeCombo = new QComboBox{};
  m_filterModeCombo->setToolTip("Sets the texture filtering mode in the editing views.");
  for (const auto& filterMode : FilterModes)
  {
    m_filterModeCombo->addItem(QString::fromStdString(filterMode.name));
  }

  m_enableMsaa = new QCheckBox{};
  m_enableMsaa->setToolTip("Enable multisampling");

  m_materialBrowserIconSizeCombo = new QComboBox{};
  m_materialBrowserIconSizeCombo->addItem("25%");
  m_materialBrowserIconSizeCombo->addItem("50%");
  m_materialBrowserIconSizeCombo->addItem("100%");
  m_materialBrowserIconSizeCombo->addItem("150%");
  m_materialBrowserIconSizeCombo->addItem("200%");
  m_materialBrowserIconSizeCombo->addItem("250%");
  m_materialBrowserIconSizeCombo->addItem("300%");
  m_materialBrowserIconSizeCombo->setToolTip(
    "Sets the icon size in the material browser.");

  m_rendererFontSizeCombo = new QComboBox{};
  m_rendererFontSizeCombo->setEditable(true);
  m_rendererFontSizeCombo->setToolTip(
    "Sets the font size for various labels in the editing views.");
  m_rendererFontSizeCombo->addItems({"8",  "9",  "10", "11", "12", "13", "14", "15",
                                     "16", "17", "18", "19", "20", "22", "24", "26",
                                     "28", "32", "36", "40", "48", "56", "64", "72"});
  m_rendererFontSizeCombo->setValidator(
    new QIntValidator{1, 96, m_rendererFontSizeCombo});

  m_autosaveMaxBackups = new QSpinBox{};
  m_autosaveMaxBackups->setRange(1, 500);
  m_autosaveMaxBackups->setToolTip(
    "Sets the maximum number of numbered autosave backups kept per map.");

  m_showViewportStats = new QCheckBox{};
  m_showViewportStats->setToolTip(
    "Toggle the bottom-left viewport overlay showing structural brush, entity, and "
    "memory counters.");

  m_maxStructuralBrushes = new QSpinBox{};
  m_maxStructuralBrushes->setRange(1, 1000000);
  m_maxStructuralBrushes->setSingleStep(1024);
  m_maxStructuralBrushes->setToolTip(
    "Maximum structural brush limit shown in the viewport stats overlay.");

  m_maxEntities = new QSpinBox{};
  m_maxEntities->setRange(1, 1000000);
  m_maxEntities->setSingleStep(512);
  m_maxEntities->setToolTip(
    "Maximum entity limit shown in the viewport stats overlay.");

  m_maxEditorMemoryMB = new QSpinBox{};
  m_maxEditorMemoryMB->setRange(0, 1048576);
  m_maxEditorMemoryMB->setSingleStep(512);
  m_maxEditorMemoryMB->setSpecialValueText(tr("Auto (System RAM)"));
  m_maxEditorMemoryMB->setSuffix(tr(" MB"));
  m_maxEditorMemoryMB->setToolTip(
    "Maximum editor memory shown in the viewport stats overlay (0 = system RAM).");

  auto* layout = new FormWithSectionsLayout{};
  layout->setContentsMargins(
    LayoutConstants::DialogOuterMargin,
    LayoutConstants::DialogOuterMargin,
    LayoutConstants::DialogOuterMargin,
    LayoutConstants::DialogOuterMargin);
  layout->setVerticalSpacing(LayoutConstants::WideVMargin);
  // override the default to make the sliders take up maximum width
  layout->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);

  layout->addSection("User Interface");
  layout->addRow("Theme", themeLayout);
  layout->addRow("Chrome shape", m_chromeShapeCombo);
  layout->addRow("Pane opacity", m_paneOpacitySlider);
  layout->addRow("Shading intensity", m_shadingIntensitySlider);

  layout->addSection("Map Views");
  layout->addRow("Layout", viewLayoutLayout);
  layout->addRow("Brightness", m_brightnessSlider);
  layout->addRow("Grid", m_gridAlphaSlider);
  layout->addRow("3D grid highlight radius", m_grid3DHighlightRadiusSlider);
  layout->addRow("3D empty-space grid lattice", m_show3DGridLattice);
  layout->addRow("FOV", m_fovSlider);
  layout->addRow("Show axes", m_showAxes);
  layout->addRow("Filter mode", m_filterModeCombo);
  layout->addRow("Enable multisampling", m_enableMsaa);

  layout->addSection("Material Browser");
  layout->addRow("Icon size", m_materialBrowserIconSizeCombo);

  layout->addSection("Fonts");
  layout->addRow("Renderer Font Size", m_rendererFontSizeCombo);

  layout->addSection("Saving");
  layout->addRow("Autosave max backups", m_autosaveMaxBackups);

  layout->addSection("Viewport Stats Overlay");
  layout->addRow("Show viewport stats", m_showViewportStats);
  layout->addRow("Max structural brushes", m_maxStructuralBrushes);
  layout->addRow("Max entities", m_maxEntities);
  layout->addRow("Max editor memory", m_maxEditorMemoryMB);

  viewBox->setLayout(layout);

  return viewBox;
}

void ViewPreferencePane::bindEvents()
{
  connect(
    m_layoutCombo,
    QOverload<int>::of(&QComboBox::currentIndexChanged),
    this,
    &ViewPreferencePane::layoutChanged);
  connect(
    m_link2dCameras,
    &QCheckBox::checkStateChanged,
    this,
    &ViewPreferencePane::link2dCamerasChanged);
  connect(
    m_brightnessSlider,
    &SliderWithLabel::valueChanged,
    this,
    &ViewPreferencePane::brightnessChanged);
  connect(
    m_gridAlphaSlider,
    &SliderWithLabel::valueChanged,
    this,
    &ViewPreferencePane::gridAlphaChanged);
  connect(
    m_grid3DHighlightRadiusSlider,
    &SliderWithLabel::valueChanged,
    this,
    &ViewPreferencePane::grid3DHighlightRadiusChanged);
  connect(
    m_show3DGridLattice,
    &QCheckBox::checkStateChanged,
    this,
    &ViewPreferencePane::show3DGridLatticeChanged);
  connect(
    m_fovSlider, &SliderWithLabel::valueChanged, this, &ViewPreferencePane::fovChanged);
  connect(
    m_showAxes,
    &QCheckBox::checkStateChanged,
    this,
    &ViewPreferencePane::showAxesChanged);
  connect(
    m_enableMsaa,
    &QCheckBox::checkStateChanged,
    this,
    &ViewPreferencePane::enableMsaaChanged);
  connect(
    m_themeCombo,
    QOverload<int>::of(&QComboBox::activated),
    this,
    &ViewPreferencePane::themeChanged);
  connect(
    m_chromeShapeCombo,
    QOverload<int>::of(&QComboBox::currentIndexChanged),
    this,
    &ViewPreferencePane::chromeShapeChanged);
  connect(
    m_paneOpacitySlider,
    &SliderWithLabel::valueChanged,
    this,
    &ViewPreferencePane::paneOpacityChanged);
  connect(
    m_shadingIntensitySlider,
    &SliderWithLabel::valueChanged,
    this,
    &ViewPreferencePane::shadingIntensityChanged);
  connect(
    m_filterModeCombo,
    QOverload<int>::of(&QComboBox::currentIndexChanged),
    this,
    &ViewPreferencePane::filterModeChanged);
  connect(
    m_materialBrowserIconSizeCombo,
    QOverload<int>::of(&QComboBox::currentIndexChanged),
    this,
    &ViewPreferencePane::materialBrowserIconSizeChanged);
  connect(
    m_rendererFontSizeCombo,
    &QComboBox::currentTextChanged,
    this,
    &ViewPreferencePane::rendererFontSizeChanged);
  connect(
    m_autosaveMaxBackups,
    QOverload<int>::of(&QSpinBox::valueChanged),
    this,
    &ViewPreferencePane::autosaveMaxBackupsChanged);
  connect(
    m_showViewportStats,
    &QCheckBox::checkStateChanged,
    this,
    &ViewPreferencePane::showViewportStatsChanged);
  connect(
    m_maxStructuralBrushes,
    QOverload<int>::of(&QSpinBox::valueChanged),
    this,
    &ViewPreferencePane::maxStructuralBrushesChanged);
  connect(
    m_maxEntities,
    QOverload<int>::of(&QSpinBox::valueChanged),
    this,
    &ViewPreferencePane::maxEntitiesChanged);
  connect(
    m_maxEditorMemoryMB,
    QOverload<int>::of(&QSpinBox::valueChanged),
    this,
    &ViewPreferencePane::maxEditorMemoryMBChanged);
}

bool ViewPreferencePane::canResetToDefaults()
{
  return true;
}

void ViewPreferencePane::doResetToDefaults()
{
  auto& prefs = PreferenceManager::instance();
  prefs.resetToDefault(Preferences::MapViewLayout);
  prefs.resetToDefault(Preferences::Link2DCameras);
  prefs.resetToDefault(Preferences::Brightness);
  prefs.resetToDefault(Preferences::GridAlpha);
  prefs.resetToDefault(Preferences::Grid3DHighlightRadius);
  prefs.resetToDefault(Preferences::Show3DGridLattice);
  prefs.resetToDefault(Preferences::CameraFov);
  prefs.resetToDefault(Preferences::ShowAxes);
  prefs.resetToDefault(Preferences::EnableMSAA);
  prefs.resetToDefault(Preferences::TextureMinFilter);
  prefs.resetToDefault(Preferences::TextureMagFilter);
  prefs.resetToDefault(Preferences::Theme);
  prefs.resetToDefault(Preferences::ChromeShape);
  prefs.resetToDefault(Preferences::PaneOpacity);
  prefs.resetToDefault(Preferences::ShadingIntensity);
  prefs.resetToDefault(Preferences::MaterialBrowserIconSize);
  prefs.resetToDefault(Preferences::RendererFontSize);
  prefs.resetToDefault(Preferences::AutosaveMaxBackups);
  prefs.resetToDefault(Preferences::ShowViewportStats);
  prefs.resetToDefault(Preferences::MaxStructuralBrushes);
  prefs.resetToDefault(Preferences::MaxEntities);
  prefs.resetToDefault(Preferences::MaxEditorMemoryMB);
  SinkChromeStyle::applyPreferences();
}

void ViewPreferencePane::updateControls()
{
  const auto layoutBlocker = QSignalBlocker{m_layoutCombo};
  const auto link2DCamerasBlocker = QSignalBlocker{m_link2dCameras};
  const auto brightnessBlocker = QSignalBlocker{m_brightnessSlider};
  const auto gridAlphaBlocker = QSignalBlocker{m_gridAlphaSlider};
  const auto grid3DHighlightRadiusBlocker = QSignalBlocker{m_grid3DHighlightRadiusSlider};
  const auto show3DGridLatticeBlocker = QSignalBlocker{m_show3DGridLattice};
  const auto fovBlocker = QSignalBlocker{m_fovSlider};

  const auto filterModeBlocker = QSignalBlocker{m_filterModeCombo};

  const auto showAxesBlocker = QSignalBlocker{m_showAxes};
  const auto enableMsaaBlocker = QSignalBlocker{m_enableMsaa};
  const auto themeBlocker = QSignalBlocker{m_themeCombo};
  const auto chromeShapeBlocker = QSignalBlocker{m_chromeShapeCombo};
  const auto paneOpacityBlocker = QSignalBlocker{m_paneOpacitySlider};
  const auto shadingIntensityBlocker = QSignalBlocker{m_shadingIntensitySlider};

  const auto materialBrowserIconSizeBlocker =
    QSignalBlocker{m_materialBrowserIconSizeCombo};

  const auto rendererFontSizeBlocker = QSignalBlocker{m_rendererFontSizeCombo};
  const auto autosaveMaxBackupsBlocker = QSignalBlocker{m_autosaveMaxBackups};
  const auto showViewportStatsBlocker = QSignalBlocker{m_showViewportStats};
  const auto maxStructuralBrushesBlocker = QSignalBlocker{m_maxStructuralBrushes};
  const auto maxEntitiesBlocker = QSignalBlocker{m_maxEntities};
  const auto maxEditorMemoryMBBlocker = QSignalBlocker{m_maxEditorMemoryMB};

  auto& prefs = PreferenceManager::instance();

  m_layoutCombo->setCurrentIndex(prefs.getPendingValue(Preferences::MapViewLayout));
  m_link2dCameras->setChecked(prefs.getPendingValue(Preferences::Link2DCameras));
  m_brightnessSlider->setValue(
    brightnessToUI(prefs.getPendingValue(Preferences::Brightness)));
  m_gridAlphaSlider->setRatio(prefs.getPendingValue(Preferences::GridAlpha));
  m_grid3DHighlightRadiusSlider->setValue(
    std::clamp(prefs.getPendingValue(Preferences::Grid3DHighlightRadius), 0, 16));
  m_show3DGridLattice->setChecked(prefs.getPendingValue(Preferences::Show3DGridLattice));
  m_fovSlider->setValue(int(prefs.getPendingValue(Preferences::CameraFov)));

  if (
    const auto filterModeIndex = findFilterMode(
      prefs.getPendingValue(Preferences::TextureMinFilter),
      prefs.getPendingValue(Preferences::TextureMagFilter)))
  {
    m_filterModeCombo->setCurrentIndex(int(*filterModeIndex));
  }

  m_showAxes->setChecked(prefs.getPendingValue(Preferences::ShowAxes));
  m_enableMsaa->setChecked(prefs.getPendingValue(Preferences::EnableMSAA));
  m_themeCombo->setCurrentIndex(
    findThemeIndex(QString::fromStdString(prefs.getPendingValue(Preferences::Theme))));

  const auto chromeShapeIndex = m_chromeShapeCombo->findText(
    QString::fromStdString(prefs.getPendingValue(Preferences::ChromeShape)));
  m_chromeShapeCombo->setCurrentIndex(chromeShapeIndex >= 0 ? chromeShapeIndex : 0);
  m_paneOpacitySlider->setValue(
    std::clamp(prefs.getPendingValue(Preferences::PaneOpacity), 50, 100));
  m_shadingIntensitySlider->setValue(
    std::clamp(prefs.getPendingValue(Preferences::ShadingIntensity), 0, 100));

  const auto materialBrowserIconSize =
    prefs.getPendingValue(Preferences::MaterialBrowserIconSize);
  if (materialBrowserIconSize == 0.25f)
  {
    m_materialBrowserIconSizeCombo->setCurrentIndex(0);
  }
  else if (materialBrowserIconSize == 0.5f)
  {
    m_materialBrowserIconSizeCombo->setCurrentIndex(1);
  }
  else if (materialBrowserIconSize == 1.5f)
  {
    m_materialBrowserIconSizeCombo->setCurrentIndex(3);
  }
  else if (materialBrowserIconSize == 2.0f)
  {
    m_materialBrowserIconSizeCombo->setCurrentIndex(4);
  }
  else if (materialBrowserIconSize == 2.5f)
  {
    m_materialBrowserIconSizeCombo->setCurrentIndex(5);
  }
  else if (materialBrowserIconSize == 3.0f)
  {
    m_materialBrowserIconSizeCombo->setCurrentIndex(6);
  }
  else
  {
    m_materialBrowserIconSizeCombo->setCurrentIndex(2);
  }

  m_rendererFontSizeCombo->setCurrentText(
    QString::asprintf("%i", prefs.getPendingValue(Preferences::RendererFontSize)));
  m_autosaveMaxBackups->setValue(
    prefs.getPendingValue(Preferences::AutosaveMaxBackups));
  m_showViewportStats->setChecked(
    prefs.getPendingValue(Preferences::ShowViewportStats));
  m_maxStructuralBrushes->setValue(
    prefs.getPendingValue(Preferences::MaxStructuralBrushes));
  m_maxEntities->setValue(prefs.getPendingValue(Preferences::MaxEntities));
  m_maxEditorMemoryMB->setValue(prefs.getPendingValue(Preferences::MaxEditorMemoryMB));
}

bool ViewPreferencePane::validate()
{
  return true;
}

int ViewPreferencePane::findThemeIndex(const QString& theme) const
{
  const auto canonical =
    QString::fromStdString(Preferences::canonicalThemeName(theme.toStdString()));
  return m_themeCombo->findText(canonical);
}

void ViewPreferencePane::layoutChanged(const int index)
{
  contract_pre(index >= 0 && index < 4);

  auto& prefs = PreferenceManager::instance();
  prefs.set(Preferences::MapViewLayout, index);
}

void ViewPreferencePane::link2dCamerasChanged(const int state)
{
  const auto value = state == Qt::Checked;
  auto& prefs = PreferenceManager::instance();
  prefs.set(Preferences::Link2DCameras, value);
}

void ViewPreferencePane::brightnessChanged(const int value)
{
  auto& prefs = PreferenceManager::instance();
  prefs.set(Preferences::Brightness, brightnessFromUI(value));
}

void ViewPreferencePane::gridAlphaChanged(const int /* value */)
{
  const auto ratio = m_gridAlphaSlider->ratio();
  auto& prefs = PreferenceManager::instance();
  prefs.set(Preferences::GridAlpha, ratio);
}

void ViewPreferencePane::grid3DHighlightRadiusChanged(const int value)
{
  auto& prefs = PreferenceManager::instance();
  prefs.set(Preferences::Grid3DHighlightRadius, std::clamp(value, 0, 16));
}

void ViewPreferencePane::show3DGridLatticeChanged(const int state)
{
  auto& prefs = PreferenceManager::instance();
  prefs.set(Preferences::Show3DGridLattice, state == Qt::Checked);
}

void ViewPreferencePane::fovChanged(const int value)
{
  auto& prefs = PreferenceManager::instance();
  prefs.set(Preferences::CameraFov, float(value));
}

void ViewPreferencePane::showAxesChanged(const int state)
{
  const auto value = state == Qt::Checked;
  auto& prefs = PreferenceManager::instance();
  prefs.set(Preferences::ShowAxes, value);
}

void ViewPreferencePane::enableMsaaChanged(const int state)
{
  const auto value = state == Qt::Checked;
  auto& prefs = PreferenceManager::instance();
  prefs.set(Preferences::EnableMSAA, value);
}

void ViewPreferencePane::filterModeChanged(const int value)
{
  contract_assert(value < static_cast<int>(FilterModes.size()));

  const auto index = static_cast<size_t>(value);

  const auto minFilter = FilterModes[index].minFilter;
  const auto magFilter = FilterModes[index].magFilter;

  auto& prefs = PreferenceManager::instance();
  prefs.set(Preferences::TextureMinFilter, minFilter);
  prefs.set(Preferences::TextureMagFilter, magFilter);
}

void ViewPreferencePane::themeChanged(int /*index*/)
{
  auto& prefs = PreferenceManager::instance();
  prefs.set(Preferences::Theme, m_themeCombo->currentText().toStdString());
}

void ViewPreferencePane::chromeShapeChanged(int /*index*/)
{
  auto& prefs = PreferenceManager::instance();
  prefs.set(Preferences::ChromeShape, m_chromeShapeCombo->currentText().toStdString());
  SinkChromeStyle::applyPreferences();
}

void ViewPreferencePane::paneOpacityChanged(const int value)
{
  auto& prefs = PreferenceManager::instance();
  prefs.set(Preferences::PaneOpacity, std::clamp(value, 50, 100));
  SinkChromeStyle::applyPreferences();
}

void ViewPreferencePane::shadingIntensityChanged(const int value)
{
  auto& prefs = PreferenceManager::instance();
  prefs.set(Preferences::ShadingIntensity, std::clamp(value, 0, 100));
  SinkChromeStyle::applyPreferences();
}

void ViewPreferencePane::materialBrowserIconSizeChanged(const int index)
{
  auto& prefs = PreferenceManager::instance();

  switch (index)
  {
  case 0:
    prefs.set(Preferences::MaterialBrowserIconSize, 0.25f);
    break;
  case 1:
    prefs.set(Preferences::MaterialBrowserIconSize, 0.5f);
    break;
  case 2:
    prefs.set(Preferences::MaterialBrowserIconSize, 1.0f);
    break;
  case 3:
    prefs.set(Preferences::MaterialBrowserIconSize, 1.5f);
    break;
  case 4:
    prefs.set(Preferences::MaterialBrowserIconSize, 2.0f);
    break;
  case 5:
    prefs.set(Preferences::MaterialBrowserIconSize, 2.5f);
    break;
  case 6:
    prefs.set(Preferences::MaterialBrowserIconSize, 3.0f);
    break;
  }
}

void ViewPreferencePane::rendererFontSizeChanged(const QString& str)
{
  bool ok;
  const auto value = str.toInt(&ok);
  if (ok)
  {
    auto& prefs = PreferenceManager::instance();
    prefs.set(Preferences::RendererFontSize, value);
  }
}

void ViewPreferencePane::autosaveMaxBackupsChanged(const int value)
{
  auto& prefs = PreferenceManager::instance();
  prefs.set(Preferences::AutosaveMaxBackups, value);
}

void ViewPreferencePane::showViewportStatsChanged(const int state)
{
  auto& prefs = PreferenceManager::instance();
  prefs.set(Preferences::ShowViewportStats, state == Qt::Checked);
}

void ViewPreferencePane::maxStructuralBrushesChanged(const int value)
{
  auto& prefs = PreferenceManager::instance();
  prefs.set(Preferences::MaxStructuralBrushes, value);
}

void ViewPreferencePane::maxEntitiesChanged(const int value)
{
  auto& prefs = PreferenceManager::instance();
  prefs.set(Preferences::MaxEntities, value);
}

void ViewPreferencePane::maxEditorMemoryMBChanged(const int value)
{
  auto& prefs = PreferenceManager::instance();
  prefs.set(Preferences::MaxEditorMemoryMB, value);
}

} // namespace tb::ui
