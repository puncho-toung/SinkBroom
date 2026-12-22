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

#include <QAbstractItemView>
#include <QAbstractSlider>
#include <QAbstractSpinBox>
#include <QButtonGroup>
#include <QCheckBox>
#include <QColor>
#include <QComboBox>
#include <QEvent>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPointer>
#include <QRadioButton>
#include <QSignalBlocker>
#include <QSlider>
#include <QStackedWidget>
#include <QToolButton>
#include <QVBoxLayout>

#include "LightEditorPanel_local.h"

#include "base/PreferenceManager.h"
#include "mdl/Entity.h"
#include "mdl/EntityRotation.h"
#include "mdl/GameConfig.h"
#include "mdl/GameInfo.h"
#include "mdl/Light.h"
#include "mdl/LightVolume.h"
#include "mdl/Map.h"
#include "prefs/Preferences.h"
#include "ui/BitmapButton.h"
#include "ui/ColorButton.h"
#include "ui/FitWidthScrollArea.h"
#include "ui/FormWithSectionsLayout.h"
#include "ui/LightPresetsPage.h"
#include "ui/MapDocument.h"
#include "ui/QStyleUtils.h"
#include "ui/SignalDelayer.h"
#include "ui/SpinControl.h"
#include "ui/TabBar.h"
#include "ui/TabBook.h"
#include "ui/ViewConstants.h"

#include "kd/string_compare.h"

#include "vm/mat.h"
#include "vm/vec.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace tb::ui
{
using namespace light_editor_detail;

namespace
{

QWidget* createMessagePage(QLabel* label)
{
  label->setAlignment(Qt::AlignCenter);
  label->setWordWrap(true);

  auto* layout = new QVBoxLayout{};
  layout->addWidget(label, 1);

  auto* page = new QWidget{};
  page->setLayout(layout);
  return page;
}

QString controlName(const QString& name)
{
  return "LightEditorPanel_" + name;
}

struct SpinRange
{
  double min;
  double max;
  int decimals;
  double regularIncrement;
  double shiftIncrement;
  double ctrlIncrement;
};

// positions and extents in world units, written with two decimals
constexpr auto PositionRange = SpinRange{-131072.0, 131072.0, 2, 1.0, 8.0, 64.0};
constexpr auto RadiusRange = SpinRange{0.0, 131072.0, 2, 1.0, 8.0, 64.0};
constexpr auto AngleRange = SpinRange{-360.0, 360.0, 2, 1.0, 15.0, 45.0};
// the in-game editor's le_maxIntensity; written with four decimals
constexpr auto IntensityRange = SpinRange{0.0, 8.0, 4, 0.1, 0.5, 1.0};
// the emitter's floats, written with four decimals
constexpr auto PenumbraRange = SpinRange{0.0, 1.0, 4, 0.01, 0.1, 0.25};
constexpr auto SquarenessRange =
  SpinRange{mdl::MinEmitterSquareness, mdl::MaxEmitterSquareness, 4, 0.1, 1.0, 4.0};
constexpr auto PatternStrengthRange = SpinRange{0.0, 1.0, 4, 0.01, 0.1, 0.25};
// in world units since choice 5 (G0 section 5, pattern position): 1 is the reference size
constexpr auto PatternScaleRange = SpinRange{0.01, 64.0, 4, 0.1, 1.0, 4.0};
constexpr auto PatternPhaseRange = SpinRange{0.0, 100.0, 4, 0.1, 1.0, 10.0};
constexpr auto EffectSpeedRange = SpinRange{0.0, 100.0, 4, 0.1, 1.0, 10.0};
constexpr auto EffectAmountRange = SpinRange{0.0, 1.0, 4, 0.01, 0.1, 0.25};
// the effect's phase is used modulo 1
constexpr auto EffectPhaseRange = SpinRange{0.0, 1.0, 4, 0.01, 0.1, 0.25};
// the emitter's lengths in world units: a size of at least 1, a range of at least 24
constexpr auto EmitterSizeRange = SpinRange{1.0, 131072.0, 2, 1.0, 8.0, 64.0};
constexpr auto EmitterStartRange = SpinRange{0.0, 131072.0, 2, 1.0, 8.0, 64.0};
constexpr auto EmitterRangeRange =
  SpinRange{mdl::MinEmitterRange, 131072.0, 2, 1.0, 8.0, 64.0};
// a spot emitter's full cone angles in degrees
constexpr auto ConeRange =
  SpinRange{mdl::MinEmitterCone, mdl::MaxEmitterCone, 2, 1.0, 5.0, 15.0};
// the light volume handle threshold in percent, 0.01 to 0.5 (D53)
constexpr auto HandleThresholdRange = SpinRange{1.0, 50.0, 0, 1.0, 5.0, 10.0};
// how long the threshold's steps must pause before it is written
constexpr auto HandleThresholdWriteDelay = std::chrono::milliseconds{200};
// the Fog page's controls (V7), with the ranges of the engine's Fog tab: Density 0 to 100
// over a distance of 8,192 to 32 units, Distance 2 to 30,000, a faint fog's Strength,
// Albedo, Glow 0 to 8 (its slider to 2) and Soft sides 0 to 4,096 units (its slider to
// 256)
constexpr auto FogDensityRange = SpinRange{0.0, 100.0, 1, 1.0, 5.0, 12.5};
constexpr auto FogDistanceRange =
  SpinRange{mdl::MinFogDistance, mdl::MaxFogDistance, 0, 1.0, 16.0, 128.0};
constexpr auto FogStrengthRange = SpinRange{0.0, 1.0, 2, 0.01, 0.1, 0.25};
constexpr auto FogAlbedoRange = SpinRange{0.0, 1.0, 2, 0.01, 0.1, 0.25};
constexpr auto FogGlowRange = SpinRange{0.0, mdl::MaxFogEmission, 2, 0.05, 0.25, 1.0};
constexpr auto FogEdgeRange = SpinRange{0.0, mdl::MaxFogEdge, 0, 1.0, 8.0, 64.0};
constexpr auto FogGlowSliderMaximum = 2.0;
constexpr auto FogEdgeSliderMaximum = 256.0;
// the material that "Make it a fog light" gives a light, as the engine's
// LightMakeFogLight
const auto FogLightTexture = std::string{"fogs/basicFog"};

// a rotation whose entries are this close to the identity's is no rotation
constexpr auto NoRotationEpsilon = 1e-6;

MultiSpinControl* createSpin(const QString& name, const SpinRange& range)
{
  auto* spin = new MultiSpinControl{};
  spin->setObjectName(controlName(name));
  spin->setDigits(0, range.decimals);
  spin->setValueRange(range.min, range.max);
  spin->setIncrements(range.regularIncrement, range.shiftIncrement, range.ctrlIncrement);
  return spin;
}

QHBoxLayout* createRowLayout()
{
  auto* layout = new QHBoxLayout{};
  layout->setContentsMargins(0, 0, 0, 0);
  layout->setSpacing(LayoutConstants::NarrowHMargin);
  return layout;
}

QLayout* createVec3Layout(
  std::array<MultiSpinControl*, 3>& spins, const QString& name, const SpinRange& range)
{
  const auto suffixes = std::array<QString, 3>{"X", "Y", "Z"};

  auto* layout = createRowLayout();
  for (size_t i = 0; i < 3; ++i)
  {
    spins[i] = createSpin(name + suffixes[i], range);
    spins[i]->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    spins[i]->setMinimumWidth(52);
    layout->addWidget(spins[i], 1);
  }
  return layout;
}

QLayout* createSliderLayout(
  QSlider*& slider,
  MultiSpinControl*& spin,
  const QString& name,
  const SpinRange& range,
  const std::optional<double> sliderMaximum = std::nullopt)
{
  slider = new QSlider{Qt::Horizontal};
  slider->setObjectName(controlName(name + "Slider"));
  slider->setRange(0, SliderSteps);
  slider->setMinimumWidth(48);
  if (sliderMaximum)
  {
    slider->setProperty(SliderMaximumProperty, *sliderMaximum);
  }
  // an arrow key moves the value by at least the spin box's last decimal, which a write
  // rounds to: a smaller step would write the same value back
  const auto span = sliderMaximum.value_or(range.max) - range.min;
  slider->setSingleStep(
    std::max(
      1, int(std::ceil(SliderSteps * std::pow(10.0, -range.decimals) / span - 1e-9))));

  spin = createSpin(name, range);
  spin->setMinimumWidth(62);

  auto* layout = createRowLayout();
  layout->addWidget(slider, 1);
  layout->addWidget(spin);
  return layout;
}

QCheckBox* createCheckBox(const QString& name, const QString& text)
{
  auto* checkBox = new QCheckBox{text};
  checkBox->setObjectName(controlName(name));
  return checkBox;
}

QComboBox* createComboBox(const QString& name, const QStringList& items)
{
  auto* comboBox = new QComboBox{};
  comboBox->setObjectName(controlName(name));
  comboBox->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
  comboBox->setMinimumContentsLength(10);
  comboBox->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
  if (auto* view = comboBox->view())
  {
    view->setTextElideMode(Qt::ElideMiddle);
  }
  comboBox->addItems(items);
  return comboBox;
}

/**
 * Leaves a wheel event over an input that does not have the focus to the input's parents,
 * and so to the panel's scroll area: scrolling the panel must not edit the lights, one
 * command per notch. An input that has the focus still takes the wheel.
 */
class WheelGuard : public QObject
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
        // Qt passes an ignored wheel event on to the parents
        event->ignore();
        return true;
      }
    }
    return QObject::eventFilter(watched, event);
  }
};

/**
 * Gives the spin boxes, sliders and combo boxes among the given inputs the guard, and a
 * focus policy without the wheel: a wheel that gave them the focus would get past it.
 */
void guardWheel(const std::vector<QObject*>& inputs, WheelGuard* guard)
{
  for (auto* input : inputs)
  {
    if (
      qobject_cast<QAbstractSpinBox*>(input) || qobject_cast<QAbstractSlider*>(input)
      || qobject_cast<QComboBox*>(input))
    {
      auto* widget = static_cast<QWidget*>(input);
      widget->setFocusPolicy(Qt::StrongFocus);
      widget->installEventFilter(guard);
    }
  }
}

FormWithSectionsLayout* createForm()
{
  auto* form = new FormWithSectionsLayout{LayoutConstants::WideHMargin};
  form->setContentsMargins(0, LayoutConstants::WideVMargin, 0, 0);
  form->setHorizontalSpacing(LayoutConstants::NarrowHMargin);
  form->setVerticalSpacing(LayoutConstants::NarrowVMargin);
  return form;
}

QWidget* createFormWidget(QLayout* form)
{
  auto* widget = new QWidget{};
  widget->setLayout(form);
  return widget;
}

TabBookPage* createTabPage(const QString& name, QLayout* form)
{
  auto* page = new TabBookPage{};
  page->setObjectName(controlName(name));
  page->setLayout(form);
  return page;
}

/**
 * Sizes the tab book to the page that it shows: a stacked layout is as large as its
 * largest page, unless the other pages ignore their sizes.
 */
void fitTabPages(const std::array<TabBookPage*, 3>& pages, const int currentIndex)
{
  for (size_t i = 0; i < pages.size(); ++i)
  {
    const auto policy =
      int(i) == currentIndex ? QSizePolicy::Preferred : QSizePolicy::Ignored;
    pages[i]->setSizePolicy(policy, policy);
  }
}

QToolButton* createTextButton(const QString& name, const QString& text)
{
  // a tool button, unlike a push button, takes no focus when it is clicked, so the map
  // view keeps it and the next click in the view is not swallowed
  auto* button = new QToolButton{};
  button->setObjectName(controlName(name));
  button->setText(text);
  button->setToolButtonStyle(Qt::ToolButtonTextOnly);
  return button;
}

QToolButton* createVolumeToolButton(
  const QString& name, const std::filesystem::path& imagePath, const QString& text)
{
  auto* button = createBitmapButton(imagePath, text);
  button->setObjectName(controlName(name));
  button->setText(text);
  button->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
  return button;
}

/**
 * A notice in the editor's header: a text and, if given, the button that fixes what it
 * says.
 */
QWidget* createNotice(QLabel* label, QToolButton* button = nullptr)
{
  label->setWordWrap(true);

  auto* layout = new QVBoxLayout{};
  layout->setContentsMargins(0, 0, 0, 0);
  layout->setSpacing(LayoutConstants::NarrowVMargin);
  layout->addWidget(label);
  if (button)
  {
    layout->addWidget(button, 0, Qt::AlignLeft);
  }

  auto* notice = new QWidget{};
  notice->setLayout(layout);
  return notice;
}

QLabel* createNoticeLabel(const QString& name, const QString& text)
{
  auto* label = new QLabel{text};
  label->setObjectName(controlName(name));
  return label;
}

int addRow(FormWithSectionsLayout& form, const QString& label, QWidget* field)
{
  const auto row = form.rowCount();
  form.addRow(label, field);
  return row;
}

int addRow(FormWithSectionsLayout& form, const QString& label, QLayout* field)
{
  const auto row = form.rowCount();
  form.addRow(label, field);
  return row;
}

int addRow(FormWithSectionsLayout& form, QWidget* label, QWidget* field)
{
  const auto row = form.rowCount();
  form.addRow(label, field);
  return row;
}

int addRow(FormWithSectionsLayout& form, QWidget* label, QLayout* field)
{
  const auto row = form.rowCount();
  form.addRow(label, field);
  return row;
}

int addRow(FormWithSectionsLayout& form, QWidget* field)
{
  const auto row = form.rowCount();
  form.addRow(field);
  return row;
}

double sliderValue(
  const QSlider& slider, const MultiSpinControl& spin, const int position)
{
  const auto minimum = spin.rangeMinimum();
  const auto value =
    minimum + (sliderMaximum(slider, spin) - minimum) * position / SliderSteps;
  const auto scale = std::pow(10.0, spin.decimals());
  return std::round(value * scale) / scale;
}

/**
 * Resets the light's volume to the engine's default for its type, an emitter's to its
 * shape's defaults (a spot's cone too, its range from auto range), and keeps everything
 * else.
 */
void resetLightVolume(mdl::LightProperties& light)
{
  const auto defaults = mdl::defaultLight(light.type, light);
  light.radius = defaults.radius;
  light.equalRadius = defaults.equalRadius;
  light.hasCenter = defaults.hasCenter;
  light.center = defaults.center;
  light.target = defaults.target;
  light.right = defaults.right;
  light.up = defaults.up;
  light.explicitStartEnd = defaults.explicitStartEnd;
  light.start = defaults.start;
  light.end = defaults.end;
  // an emitter spot's cone is part of its volume; for any other light it is unchanged
  light.emitter.coneH = defaults.emitter.coneH;
  light.emitter.coneV = defaults.emitter.coneV;
}

/**
 * Fills the effect combo box with the display names of the emitter effects, each with
 * its value as its data: "None" first, then the three waveforms (Strobe, Pulse,
 * Flicker), a separator, and the eleven named styles of the engine.
 */
void setEffectItems(QComboBox& comboBox)
{
  const auto addEffect = [&](const int effect) {
    comboBox.addItem(
      QString::fromStdString(std::string{mdl::emitterEffectDisplayName(effect)}), effect);
  };

  addEffect(0);
  for (int effect = mdl::LightStyleCount; effect < mdl::EmitterEffectCount; ++effect)
  {
    addEffect(effect);
  }
  comboBox.insertSeparator(comboBox.count());
  for (int effect = 1; effect < mdl::LightStyleCount; ++effect)
  {
    addEffect(effect);
  }
}

/**
 * Fills the falloff combo box with the curves, each with its value as its data: the
 * default, the clamped inverse square, first, the others in the order of their values.
 */
void setFalloffItems(QComboBox& comboBox)
{
  comboBox.addItem(
    QObject::tr("Inverse Square (clamped) - PBR safe"),
    int(mdl::LightFalloff::InvSquareClamped));
  comboBox.addItem(
    QObject::tr("Inverse Square (unbounded)"), int(mdl::LightFalloff::InvSquare));
  comboBox.addItem(QObject::tr("Linear"), int(mdl::LightFalloff::Linear));
  comboBox.addItem(QObject::tr("Smooth"), int(mdl::LightFalloff::Smooth));
  comboBox.addItem(QObject::tr("Exponential"), int(mdl::LightFalloff::Exponential));
}

} // namespace

void LightEditorPanel::createGui()
{
  m_messageLabel = new QLabel{};
  m_messageLabel->setObjectName("LightEditorPanel_Message");

  m_stack = new QStackedWidget{};
  m_stack->setObjectName("LightEditorPanel_Stack");
  m_stack->addWidget(createMessagePage(m_messageLabel));
  m_stack->addWidget(createEditorPage());

  auto* selectedPageLayout = new QVBoxLayout{};
  selectedPageLayout->setContentsMargins(0, 0, 0, 0);
  selectedPageLayout->addWidget(m_stack);

  auto* selectedPage = new TabBookPage{};
  selectedPage->setObjectName("LightEditorPanel_SelectedPage");
  selectedPage->setLayout(selectedPageLayout);

  m_presetsPage = new LightPresetsPage{m_appController, m_document};

  m_modeTabs = new TabBook{};
  m_modeTabs->setObjectName("LightEditorPanel_ModeTabs");
  m_modeTabs->addPage(selectedPage, tr("Selected"));
  m_modeTabs->addPage(m_presetsPage, tr("Presets"));

  m_noLightEditorLabel = new QLabel{tr("This game has no light editor")};
  m_noLightEditorLabel->setObjectName("LightEditorPanel_NoLightEditorMessage");

  m_rootStack = new QStackedWidget{};
  m_rootStack->setObjectName("LightEditorPanel_RootStack");
  m_rootStack->addWidget(createMessagePage(m_noLightEditorLabel));
  m_rootStack->addWidget(m_modeTabs);

  auto* layout = new QVBoxLayout{};
  layout->setContentsMargins(0, 0, 0, 0);
  layout->addWidget(m_rootStack);
  setLayout(layout);
}

QWidget* LightEditorPanel::createEditorPage()
{
  auto& c = *m_controls;

  c.header = new QLabel{};
  c.header->setObjectName(controlName("Header"));
  c.header->setWordWrap(true);
  setEmphasizedStyle(c.header);

  auto* badTargetText = createNoticeLabel(
    "BadTargetNotice",
    tr("Bad target info: some, but not all, of light_target, light_right and "
       "light_up are set, so the engine lights a point light."));
  setErrorStyle(badTargetText);
  c.fixBadTarget = createTextButton("FixBadTarget", tr("Fix: remove the partial keys"));
  c.badTargetNotice = createNotice(badTargetText, c.fixBadTarget);

  auto* staleSpotKeysText = createNoticeLabel(
    "StaleSpotKeysNotice",
    tr("Stale spot keys on a parallel light: while light_target, light_right and "
       "light_up are set, the engine reads neither light_radius nor light_center."));
  setErrorStyle(staleSpotKeysText);
  c.fixStaleSpotKeys =
    createTextButton("FixStaleSpotKeys", tr("Fix: remove the spot keys"));
  c.staleSpotKeysNotice = createNotice(staleSpotKeysText, c.fixStaleSpotKeys);

  c.offCentreText = createNoticeLabel("OffCentreNotice", {});
  setInfoStyle(c.offCentreText);
  c.offCentreNotice = createNotice(c.offCentreText);

  auto* lightOriginText = createNoticeLabel(
    "LightOriginNotice",
    tr("Legacy light_origin: the light is read-only until light_origin is moved "
       "into origin."));
  c.convertLightOrigin =
    createTextButton("ConvertLightOrigin", tr("Convert: move light_origin into origin"));
  c.lightOriginNotice = createNotice(lightOriginText, c.convertLightOrigin);

  auto* styledText =
    createNoticeLabel("StyledNotice", tr("Styled: drawn at full radius"));
  setInfoStyle(styledText);
  c.styledNotice = createNotice(styledText);

  // volume tools, first (D50): the only entry point to the light volume tool's draw mode
  // (D20); its handles and surfaces work without it (D56)
  c.drawVolumeButton =
    createVolumeToolButton("DrawVolume", "BrushTool.svg", tr("Draw volume"));
  c.drawVolumeButton->setMinimumWidth(0);
  c.drawVolumeButton->setToolTip(
    tr("Draw a new volume for the light, aligned with the world, in the map views"));
  c.drawVolumeButton->setCheckable(true);
  c.resetVolumeButton =
    createVolumeToolButton("ResetVolume", "ResetUV.svg", tr("Reset volume to default"));
  c.resetVolumeButton->setMinimumWidth(0);
  c.resetVolumeButton->setToolTip(
    tr("Reset the volume to the engine's default for the light's type"));
  c.handleThreshold = createSpin("HandleThreshold", HandleThresholdRange);
  c.handleThreshold->setMinimumWidth(58);
  c.handleThreshold->setSuffix(" %");
  c.handleThreshold->setToolTip(
    tr("A point light's handle box lies where its falloff drops below this share of "
       "its brightness"));
  c.handleThresholdDelayer = new SignalDelayer{HandleThresholdWriteDelay, this};

  auto* toolLayout = createRowLayout();
  toolLayout->addWidget(c.drawVolumeButton);
  toolLayout->addStretch(1);

  auto* resetLayout = createRowLayout();
  resetLayout->addWidget(c.resetVolumeButton);
  resetLayout->addStretch(1);
  resetLayout->addWidget(new QLabel{tr("Handles at")});
  resetLayout->addWidget(c.handleThreshold);

  auto* volumeToolsLayout = new QVBoxLayout{};
  volumeToolsLayout->setContentsMargins(0, 0, LayoutConstants::WideHMargin, 0);
  volumeToolsLayout->setSpacing(LayoutConstants::NarrowVMargin);
  volumeToolsLayout->addLayout(toolLayout);
  volumeToolsLayout->addLayout(resetLayout);

  auto* volumeTools = new QWidget{};
  volumeTools->setObjectName(controlName("VolumeTools"));
  volumeTools->setLayout(volumeToolsLayout);

  auto* form = createForm();
  c.form = form;

  // type
  form->addSection(tr("Type"));
  c.type = new QButtonGroup{this};
  auto* typeLayout = createRowLayout();
  const auto typeNames = std::array<QString, 3>{tr("Point"), tr("Spot"), tr("Sun")};
  const auto typeObjectNames = std::array<QString, 3>{"Point", "Spot", "Sun"};
  for (size_t i = 0; i < 3; ++i)
  {
    c.typeRadios[i] = new QRadioButton{typeNames[i]};
    c.typeRadios[i]->setObjectName(controlName(typeObjectNames[i]));
    c.type->addButton(c.typeRadios[i], int(i));
    typeLayout->addWidget(c.typeRadios[i]);
  }
  typeLayout->addStretch(1);
  form->addRow(typeLayout);

  // volume
  form->addSection(tr("Volume"));
  auto* mixedTypesText = createNoticeLabel(
    "MixedTypesNotice",
    tr("The selected lights are of different types: select lights of one type to "
       "edit their volumes."));
  mixedTypesText->setWordWrap(true);
  setInfoStyle(mixedTypesText);
  c.mixedTypesRow = addRow(*form, mixedTypesText);
  c.equalRadius = createCheckBox("EqualRadius", tr("Equilateral"));
  c.equalRadiusRow = addRow(*form, c.equalRadius);
  c.radius = createSpin("Radius", RadiusRange);
  c.radiusRow = addRow(*form, tr("Radius"), c.radius);
  c.radiusXyzRow =
    addRow(*form, tr("Radius"), createVec3Layout(c.radiusXyz, "Radius", RadiusRange));
  // the rows that set an emitter omni's or spot's extent, together and in this order
  // (G0 section 9, range and reach in the panel): its range, the largest radius, and what
  // the range follows under auto range
  c.range = createSpin("Range", EmitterRangeRange);
  c.range->setToolTip(tr("How far the light reaches from the bulb: its largest radius"));
  c.rangeLabel = new QLabel{tr("Range")};
  c.rangeLabel->setObjectName(controlName("RangeLabel"));
  c.rangeRow = addRow(*form, c.rangeLabel, c.range);
  c.autoRange = createCheckBox("AutoRange", tr("Auto range"));
  c.autoRange->setToolTip(
    tr("The range follows the intensity, the size, the start and the falloff"));
  c.autoRangeRow = addRow(*form, c.autoRange);
  c.emitSize = createSpin("EmitSize", EmitterSizeRange);
  c.emitSize->setToolTip(
    tr("The length of the falloff in world units: one size past the start, the clamped "
       "inverse square is at about half its brightness and the exponential at about "
       "37 %"));
  c.emitSizeRow = addRow(*form, tr("Size"), c.emitSize);
  c.emitStart = createSpin("EmitStart", EmitterStartRange);
  c.emitStart->setToolTip(tr("Where the falloff starts, in world units from the bulb"));
  c.emitStartRow = addRow(*form, tr("Start"), c.emitStart);
  auto* autoRangeNote = createNoticeLabel(
    "AutoRangeNote",
    tr("With auto range on, Range follows Intensity, Size, Start and Falloff, and "
       "editing Range sets Size."));
  autoRangeNote->setWordWrap(true);
  setInfoStyle(autoRangeNote);
  c.autoRangeNoteRow = addRow(*form, autoRangeNote);
  c.center = createCheckBox("Center", tr("Center"));
  c.centerRow = addRow(*form, c.center);
  c.centerLabel = new QLabel{tr("Center")};
  c.centerLabel->setObjectName(controlName("CenterLabel"));
  c.centerXyzRow =
    addRow(*form, c.centerLabel, createVec3Layout(c.centerXyz, "Center", PositionRange));
  c.targetRow =
    addRow(*form, tr("Target"), createVec3Layout(c.target, "Target", PositionRange));
  c.rightRow =
    addRow(*form, tr("Right"), createVec3Layout(c.right, "Right", PositionRange));
  c.upRow = addRow(*form, tr("Up"), createVec3Layout(c.up, "Up", PositionRange));
  c.explicitStartEnd =
    createCheckBox("ExplicitStartEnd", tr("Explicit start and end points"));
  c.explicitStartEndRow = addRow(*form, c.explicitStartEnd);
  c.startRow =
    addRow(*form, tr("Start"), createVec3Layout(c.start, "Start", PositionRange));
  c.endRow = addRow(*form, tr("End"), createVec3Layout(c.end, "End", PositionRange));
  // an emitter spot's cone, which with its range takes the place of the spot vectors
  c.coneH = createSpin("ConeH", ConeRange);
  c.coneH->setToolTip(tr("The full horizontal angle of the beam in degrees"));
  c.coneHRow = addRow(*form, tr("Cone h"), c.coneH);
  c.coneV = createSpin("ConeV", ConeRange);
  c.coneV->setToolTip(tr("The full vertical angle of the beam in degrees"));
  c.coneVRow = addRow(*form, tr("Cone v"), c.coneV);

  // transform
  form->addSection(tr("Transform"));
  form->addRow(tr("Origin"), createVec3Layout(c.origin, "Origin", PositionRange));
  form->addRow(tr("Angles"), createVec3Layout(c.angles, "Angles", AngleRange));
  c.angles[0]->setToolTip(tr("Pitch, positive points down"));
  c.angles[1]->setToolTip(tr("Yaw"));
  c.angles[2]->setToolTip(tr("Roll"));

  // colour
  form->addSection(tr("Color"));
  c.color = new ColorButton{};
  c.color->setObjectName(controlName("Color"));
  form->addRow(tr("Color"), c.color);
  c.intensity = createSpin("Intensity", IntensityRange);
  c.intensity->setToolTip(tr("The brightest component of the color"));
  form->addRow(tr("Intensity"), c.intensity);

  // the emitter page: the emitter block
  auto* emitterForm = createForm();
  c.emitterForm = emitterForm;
  auto* mixedEmitterText = createNoticeLabel(
    "MixedEmitterNotice",
    tr("The selected lights are emitters and texture lights: choose a tab to make all "
       "of them lights of its kind."));
  mixedEmitterText->setWordWrap(true);
  setInfoStyle(mixedEmitterText);
  c.mixedEmitterRow = addRow(*emitterForm, mixedEmitterText);
  c.falloff = createComboBox("Falloff", {});
  setFalloffItems(*c.falloff);
  c.falloffRow = addRow(*emitterForm, tr("Falloff"), c.falloff);
  c.penumbraRow = addRow(
    *emitterForm,
    tr("Penumbra"),
    createSliderLayout(c.penumbraSlider, c.penumbra, "Penumbra", PenumbraRange));
  c.squarenessRow = addRow(
    *emitterForm,
    tr("Squareness"),
    createSliderLayout(c.squarenessSlider, c.squareness, "Squareness", SquarenessRange));
  c.squareness->setToolTip(tr("2 is an ellipse, 16 a rectangle"));
  c.pattern = createComboBox(
    "Pattern",
    {
      tr("None"),
      tr("Subsurface (warm halo)"),
      tr("Ice (cool noise)"),
      tr("Caustic (sharp noise)"),
      tr("Banded (sine rings)"),
      tr("Granular (stippled)"),
    });
  c.patternRow = addRow(*emitterForm, tr("Pattern"), c.pattern);
  c.patternStrengthRow = addRow(
    *emitterForm,
    tr("Strength"),
    createSliderLayout(
      c.patternStrengthSlider,
      c.patternStrength,
      "PatternStrength",
      PatternStrengthRange));
  c.patternScaleRow = addRow(
    *emitterForm,
    tr("Scale"),
    createSliderLayout(
      c.patternScaleSlider, c.patternScale, "PatternScale", PatternScaleRange));
  c.patternScale->setToolTip(
    tr("The pattern's size in the world, whatever the light's range: at 1 an ice cell is "
       "about 32 units across, as on a light of radius 256 before; 2 is twice as fine"));
  c.patternPhaseRow = addRow(
    *emitterForm,
    tr("Phase"),
    createSliderLayout(
      c.patternPhaseSlider, c.patternPhase, "PatternPhase", PatternPhaseRange));
  c.energyClamp = createCheckBox("EnergyClamp", tr("Energy clamp (PBR safe)"));
  c.energyClampRow = addRow(*emitterForm, c.energyClamp);
  c.effect = createComboBox("Effect", {});
  setEffectItems(*c.effect);
  c.effect->setToolTip(tr("Varies the light's brightness over time"));
  c.effectRow = addRow(*emitterForm, tr("Effect"), c.effect);
  c.effectSpeed = createSpin("EffectSpeed", EffectSpeedRange);
  c.effectSpeedRow = addRow(*emitterForm, tr("Speed"), c.effectSpeed);
  c.effectAmountRow = addRow(
    *emitterForm,
    tr("Amount"),
    createSliderLayout(
      c.effectAmountSlider, c.effectAmount, "EffectAmount", EffectAmountRange));
  c.effectPhase = createSpin("EffectPhase", EffectPhaseRange);
  c.effectPhase->setToolTip(tr(
    "Where in its cycle the effect starts, 0 to 1, so that neighbouring lights differ"));
  c.effectPhaseRow = addRow(*emitterForm, tr("Phase"), c.effectPhase);

  // the texture light page: the light material and the engine's style
  auto* textureForm = createForm();
  c.textureForm = textureForm;
  c.texture = createComboBox("Texture", {EngineDefaultTexture});
  c.texture->setEditable(true);
  c.texture->setInsertPolicy(QComboBox::NoInsert);
  c.texture->setItemData(0, "lights/squarelight1", Qt::ToolTipRole);
  textureForm->addRow(tr("Texture"), c.texture);
  // the choices of the entity definition, else the engine's predefined styles
  c.styleChoice = createComboBox("StyleChoice", {});
  textureForm->addRow(tr("Style"), c.styleChoice);

  // the Fog page (V7), the engine's Fog tab in its words and order: on lights that are
  // not fog lights a button that makes them fog lights; on fog lights the material, the
  // density and what shows only in the game's volumetric fog
  auto* fogForm = createForm();
  c.fogForm = fogForm;
  c.fogNoticeText = createNoticeLabel("FogNotice", tr("This light is not a fog light."));
  c.makeFogLight = createTextButton("MakeFogLight", tr("Make it a fog light"));
  c.fogNoticeRow = addRow(*fogForm, createNotice(c.fogNoticeText, c.makeFogLight));
  // the 3D preview draws fog lights by the classic fog pass's rules (row 212)
  auto* fogStatusText = createNoticeLabel(
    "FogStatus",
    tr(
      "The 3D preview draws fog lights as the classic fog pass does: Colour and "
      "Density show here. Albedo, Glow and Soft sides show only in the game, with the "
      "volumetric fog on."));
  fogStatusText->setWordWrap(true);
  setInfoStyle(fogStatusText);
  c.fogStatusRow = addRow(*fogForm, fogStatusText);
  c.fogMaterial = createComboBox("FogMaterial", {});
  c.fogMaterialRow = addRow(*fogForm, tr("Fog material"), c.fogMaterial);

  c.fogDensitySectionRow = fogForm->rowCount();
  fogForm->addSection(tr("Density"));
  auto* ownFogDistanceText = createNoticeLabel(
    "OwnFogDistanceNotice",
    tr(
      "This material sets its own fog distance: the light's density does not change "
      "it."));
  ownFogDistanceText->setWordWrap(true);
  setInfoStyle(ownFogDistanceText);
  c.ownFogDistanceRow = addRow(*fogForm, ownFogDistanceText);
  c.fogDensityForm =
    createComboBox("FogDensityForm", {tr("Distance"), tr("Faint ( fixed 500 units )")});
  c.fogDensityFormRow = addRow(*fogForm, tr("Form"), c.fogDensityForm);
  c.fogDensityRow = addRow(
    *fogForm,
    tr("Density"),
    createSliderLayout(c.fogDensitySlider, c.fogDensity, "FogDensity", FogDensityRange));
  c.fogDistance = createSpin("FogDistance", FogDistanceRange);
  c.fogDistance->setSuffix(" units");
  c.fogDistanceRow = addRow(*fogForm, tr("Distance"), c.fogDistance);
  c.fogDistanceText = createNoticeLabel("FogDistanceText", {});
  c.fogDistanceText->setWordWrap(true);
  setInfoStyle(c.fogDistanceText);
  c.fogDistanceTextRow = addRow(*fogForm, c.fogDistanceText);
  c.fogStrengthRow = addRow(
    *fogForm,
    tr("Strength"),
    createSliderLayout(
      c.fogStrengthSlider, c.fogStrength, "FogStrength", FogStrengthRange));

  c.fogMediumSectionRow = fogForm->rowCount();
  fogForm->addSection(tr("In the volumetric fog"));
  c.fogAlbedoRow = addRow(
    *fogForm,
    tr("Albedo"),
    createSliderLayout(c.fogAlbedoSlider, c.fogAlbedo, "FogAlbedo", FogAlbedoRange));
  c.fogGlowRow = addRow(
    *fogForm,
    tr("Glow"),
    createSliderLayout(
      c.fogGlowSlider, c.fogGlow, "FogGlow", FogGlowRange, FogGlowSliderMaximum));
  c.fogGlow->setToolTip(tr("The slider runs to 2; type a value up to 8"));
  c.fogEdgeRow = addRow(
    *fogForm,
    tr("Soft sides"),
    createSliderLayout(
      c.fogEdgeSlider, c.fogEdge, "FogEdge", FogEdgeRange, FogEdgeSliderMaximum));
  c.fogEdge->setSuffix(" units");
  c.fogEdge->setToolTip(tr("The slider runs to 256; type a value up to 4,096"));
  c.fogColourText = createNoticeLabel("FogColourText", {});
  c.fogColourText->setWordWrap(true);
  setInfoStyle(c.fogColourText);
  c.fogColourTextRow = addRow(*fogForm, c.fogColourText);
  // "Always" is a third item only while a selected fog light says volumetric 1
  c.fogDrawnBy = createComboBox("FogDrawnBy", {});
  c.fogDrawnBy->addItem(tr("Automatic"), 0);
  c.fogDrawnBy->addItem(tr("Classic fog pass only"), 2);
  c.fogDrawnByRow = addRow(*fogForm, tr("Drawn by"), c.fogDrawnBy);

  c.emitterPage = createTabPage("EmitterPage", emitterForm);
  c.texturePage = createTabPage("TexturePage", textureForm);
  c.fogPage = createTabPage("FogPage", fogForm);
  c.tabs = new TabBook{};
  c.tabs->setObjectName(controlName("Tabs"));
  c.tabs->addPage(c.emitterPage, tr("Emitter"));
  c.tabs->addPage(c.texturePage, tr("Texture"));
  c.tabs->addPage(c.fogPage, tr("Fog"));
  fitTabPages({c.emitterPage, c.texturePage, c.fogPage}, EmitterPageIndex);

  // misc
  auto* miscForm = createForm();
  c.miscForm = miscForm;
  miscForm->addSection(tr("Misc"));
  c.castShadows = createCheckBox("CastShadows", tr("Cast shadows"));
  miscForm->addRow(c.castShadows);
  c.skipSpecular = createCheckBox("SkipSpecular", tr("Skip specular"));
  miscForm->addRow(c.skipSpecular);
  // the key volumetric of a light that is not a fog light (row 51); a fog light's is the
  // Fog page's Drawn by
  c.volumetricSectionRow = miscForm->rowCount();
  miscForm->addSection(tr("Volumetric fog"));
  c.lightInTheFog =
    createComboBox("LightInTheFog", {tr("Automatic"), tr("Always"), tr("Never")});
  c.lightInTheFogRow = addRow(*miscForm, tr("Light in the fog"), c.lightInTheFog);

  c.inputs = {
    c.handleThreshold,
    c.equalRadius,
    c.radius,
    c.center,
    c.explicitStartEnd,
    c.color,
    c.intensity,
    c.texture,
    c.styleChoice,
    c.falloff,
    c.emitSize,
    c.emitStart,
    c.autoRange,
    c.range,
    c.coneH,
    c.coneV,
    c.penumbraSlider,
    c.penumbra,
    c.squarenessSlider,
    c.squareness,
    c.pattern,
    c.patternStrengthSlider,
    c.patternStrength,
    c.patternScaleSlider,
    c.patternScale,
    c.patternPhaseSlider,
    c.patternPhase,
    c.energyClamp,
    c.effect,
    c.effectSpeed,
    c.effectAmountSlider,
    c.effectAmount,
    c.effectPhase,
    c.fogMaterial,
    c.fogDensityForm,
    c.fogDensitySlider,
    c.fogDensity,
    c.fogDistance,
    c.fogStrengthSlider,
    c.fogStrength,
    c.fogAlbedoSlider,
    c.fogAlbedo,
    c.fogGlowSlider,
    c.fogGlow,
    c.fogEdgeSlider,
    c.fogEdge,
    c.fogDrawnBy,
    c.lightInTheFog,
    c.castShadows,
    c.skipSpecular,
  };
  c.inputs.insert(c.inputs.end(), c.typeRadios.begin(), c.typeRadios.end());
  for (const auto* spins :
       {&c.radiusXyz,
        &c.centerXyz,
        &c.target,
        &c.right,
        &c.up,
        &c.start,
        &c.end,
        &c.origin,
        &c.angles})
  {
    c.inputs.insert(c.inputs.end(), spins->begin(), spins->end());
  }

  // the wheel scrolls the panel unless the input under it has the focus
  guardWheel(c.inputs, new WheelGuard{this});

  // top to bottom: the volume tools, the light's geometry and colour, the page of its
  // kind, the flags (D50)
  auto* editorLayout = new QVBoxLayout{};
  editorLayout->setContentsMargins(0, 0, 0, 0);
  editorLayout->setSpacing(LayoutConstants::WideVMargin);
  editorLayout->addWidget(volumeTools);
  editorLayout->addWidget(createFormWidget(form));
  editorLayout->addWidget(c.tabs);
  editorLayout->addWidget(createFormWidget(miscForm));

  c.editor = new QWidget{};
  c.editor->setObjectName(controlName("Editor"));
  c.editor->setLayout(editorLayout);

  auto* contentLayout = new QVBoxLayout{};
  contentLayout->setContentsMargins(
    LayoutConstants::WideHMargin,
    LayoutConstants::WideVMargin,
    LayoutConstants::MediumHMargin,
    LayoutConstants::WideVMargin);
  contentLayout->setSpacing(LayoutConstants::MediumVMargin);
  contentLayout->addWidget(c.header);
  contentLayout->addWidget(c.lightOriginNotice);
  contentLayout->addWidget(c.badTargetNotice);
  contentLayout->addWidget(c.staleSpotKeysNotice);
  contentLayout->addWidget(c.offCentreNotice);
  contentLayout->addWidget(c.styledNotice);
  contentLayout->addWidget(c.editor);
  contentLayout->addStretch(1);

  auto* content = new QWidget{};
  content->setLayout(contentLayout);

  auto* scrollArea = new FitWidthScrollArea{};
  scrollArea->setWidget(content);

  const auto updateTabMinWidth =
    [scrollPtr = QPointer<FitWidthScrollArea>{scrollArea},
     pages = std::array<TabBookPage*, 3>{c.emitterPage, c.texturePage, c.fogPage}]() {
      if (!scrollPtr)
      {
        return;
      }
      int maxPageW = 0;
      for (auto* page : pages)
      {
        if (page)
        {
          const auto layoutMinW =
            page->layout() ? page->layout()->minimumSize().width() : 0;
          maxPageW = std::max({maxPageW, page->minimumSizeHint().width(), layoutMinW});
        }
      }
      scrollPtr->setExtraMinimumContentWidth(
        maxPageW + LayoutConstants::WideHMargin + LayoutConstants::MediumHMargin);
    };

  class TabMinWidthSync : public QObject
  {
  private:
    std::function<void()> m_update;

  public:
    explicit TabMinWidthSync(std::function<void()> update, QObject* parent)
      : QObject{parent}
      , m_update{std::move(update)}
    {
    }

    bool eventFilter(QObject* watched, QEvent* event) override
    {
      if (
        event
        && (event->type() == QEvent::FontChange || event->type() == QEvent::StyleChange))
      {
        m_update();
      }
      return QObject::eventFilter(watched, event);
    }
  };

  auto* tabMinWidthSync = new TabMinWidthSync{updateTabMinWidth, scrollArea};
  content->installEventFilter(tabMinWidthSync);
  connect(c.tabs, &TabBook::pageChanged, scrollArea, [updateTabMinWidth](int) {
    updateTabMinWidth();
  });
  updateTabMinWidth();

  return scrollArea;
}

void LightEditorPanel::connectEditor()
{
  auto& c = *m_controls;

  const auto connectSpin =
    [&](SpinControl* spin, const std::string& commandName, auto set) {
      connect(spin, &QDoubleSpinBox::valueChanged, this, [=, this](const double value) {
        editLights(commandName, [&](mdl::LightProperties& light) { set(light, value); });
      });
    };

  const auto connectVec3 = [&](
                             const std::array<MultiSpinControl*, 3>& spins,
                             const std::string& commandName,
                             vm::vec3d mdl::LightProperties::* member) {
    for (size_t i = 0; i < 3; ++i)
    {
      connectSpin(
        spins[i], commandName, [=](mdl::LightProperties& light, const double value) {
          (light.*member)[i] = value;
        });
    }
  };

  // a slider writes whenever the keyboard, a click on its groove or the wheel moves it,
  // but not while it is dragged; on release it writes only if the drag moved it, because
  // its position is the first light's value rounded to its steps, so a click on the
  // handle alone would write that rounded value to every selected light
  const auto connectSlider =
    [&](
      QSlider* slider, MultiSpinControl* spin, const std::string& commandName, auto set) {
      connectSpin(spin, commandName, set);

      const auto write = [=, this](const int position) {
        const auto value = sliderValue(*slider, *spin, position);
        editLights(commandName, [&](mdl::LightProperties& light) { set(light, value); });
      };
      // the position at which the handle was pressed
      const auto pressedPosition = std::make_shared<int>(slider->value());
      connect(slider, &QSlider::valueChanged, this, [=](const int position) {
        if (slider->isSliderDown())
        {
          const auto blocker = QSignalBlocker{spin};
          spin->setValue(sliderValue(*slider, *spin, position));
        }
        else
        {
          write(position);
        }
      });
      connect(slider, &QSlider::sliderPressed, this, [=]() {
        *pressedPosition = slider->value();
      });
      connect(slider, &QSlider::sliderReleased, this, [=, this]() {
        if (slider->value() != *pressedPosition)
        {
          write(slider->value());
        }
        else
        {
          // the drag set the spin box without writing; it shows the lights again,
          // "multi" too
          refresh();
        }
      });
    };

  const auto connectCheckBox =
    [&](QCheckBox* checkBox, const std::string& commandName, auto set) {
      connect(checkBox, &QAbstractButton::clicked, this, [=, this](const bool checked) {
        editLights(
          commandName, [&](mdl::LightProperties& light) { set(light, checked); });
      });
    };

  for (const auto type :
       {mdl::LightType::Point, mdl::LightType::Spot, mdl::LightType::Sun})
  {
    connect(c.typeRadios[size_t(type)], &QAbstractButton::clicked, this, [=, this]() {
      const auto policy =
        m_document.map().gameInfo().gameConfig.entityConfig.rotationPolicy;
      editOrientedLights(
        "Set Light Type",
        [&](const mdl::Entity& entity, mdl::LightProperties& light)
          -> std::optional<vm::mat3x3d> {
          // like the in-game editor: a change of type resets the light to the default
          // of the new type, keeping its colour and its emitter block; an
          // emitter keeps its range with auto range off and its rotation, and only one
          // without a rotation points down when it becomes a spot (G0 section 9)
          if (light.type == type)
          {
            return std::nullopt;
          }
          light = mdl::emitterShapeSwitch(type, light);
          return mdl::lightUsesEmitter(light) && type == mdl::LightType::Spot
                     && vm::is_equal(
                       mdl::lightRotation(entity, policy),
                       vm::mat3x3d::identity(),
                       NoRotationEpsilon)
                   ? std::optional{mdl::emitterSpotRotation()}
                   : std::nullopt;
        });
    });
  }

  connect(c.equalRadius, &QAbstractButton::clicked, this, [this](const bool checked) {
    auto& controls = *m_controls;
    if (controls.emitterOmnis)
    {
      // an emitter omni's Range row stays; unticking shows the three radii and writes
      // nothing, ticking sets all three to the range (G0 section 9)
      controls.emitterRadiiShown = !checked;
      controls.form->setRowVisible(controls.radiusXyzRow, !checked);
      if (checked)
      {
        editLights("Set Light Radius", [](mdl::LightProperties& light) {
          const auto range = mdl::emitterRange(light.radius);
          light.radius = vm::vec3d{range, range, range};
          light.equalRadius = true;
          light = mdl::applyEmitterOmniRangeFloor(light);
          light = mdl::applyEmitterAutoRange(light, mdl::EmitterEdit::Range);
        });
      }
      return;
    }

    controls.equilateral = checked;
    controls.form->setRowVisible(controls.radiusRow, checked);
    controls.form->setRowVisible(controls.radiusXyzRow, !checked);

    // unchecking writes nothing: the three components are equal until one of them is
    // edited
    if (checked)
    {
      editLights("Set Light Radius", [](mdl::LightProperties& light) {
        light.radius = vm::vec3d{light.radius.x(), light.radius.x(), light.radius.x()};
        light.equalRadius = true;
        light = mdl::applyEmitterOmniRangeFloor(light);
        light = mdl::applyEmitterAutoRange(light, mdl::EmitterEdit::Range);
      });
    }
  });
  connectSpin(
    c.radius, "Set Light Radius", [](mdl::LightProperties& light, const double value) {
      light.radius = vm::vec3d{value, value, value};
      light.equalRadius = true;
      // an emitter omni's range is at least 24, and its size follows its range
      light = mdl::applyEmitterOmniRangeFloor(light);
      light = mdl::applyEmitterAutoRange(light, mdl::EmitterEdit::Range);
    });
  for (size_t i = 0; i < 3; ++i)
  {
    connectSpin(
      c.radiusXyz[i],
      "Set Light Radius",
      [=](mdl::LightProperties& light, const double value) {
        light.radius[i] = value;
        light.equalRadius = false;
        light = mdl::applyEmitterOmniRangeFloor(light);
        light = mdl::applyEmitterAutoRange(light, mdl::EmitterEdit::Range);
      });
  }
  connectCheckBox(
    c.center, "Set Light Center", [](mdl::LightProperties& light, const bool checked) {
      light.hasCenter = checked;
    });
  connectVec3(c.centerXyz, "Set Light Center", &mdl::LightProperties::center);

  connectVec3(c.target, "Set Light Target", &mdl::LightProperties::target);
  connectVec3(c.right, "Set Light Right", &mdl::LightProperties::right);
  connectVec3(c.up, "Set Light Up", &mdl::LightProperties::up);
  connectCheckBox(
    c.explicitStartEnd,
    "Set Light Start and End",
    [](mdl::LightProperties& light, const bool checked) {
      light.explicitStartEnd = checked;
    });
  connectVec3(c.start, "Set Light Start", &mdl::LightProperties::start);
  connectVec3(c.end, "Set Light End", &mdl::LightProperties::end);

  connectVec3(c.origin, "Set Light Origin", &mdl::LightProperties::origin);
  for (size_t i = 0; i < 3; ++i)
  {
    connect(
      c.angles[i], &QDoubleSpinBox::valueChanged, this, [=, this](const double value) {
        editAngles(i, value);
      });
  }

  connect(c.color, &ColorButton::colorChangedByUser, this, [this](const QColor& color) {
    const auto hue = vm::vec3d{color.redF(), color.greenF(), color.blueF()};
    editLights("Set Light Color", [&](mdl::LightProperties& light) {
      const auto intensity = intensityOf(light.color);
      light.color = hue * intensity;
      // a darker colour is a lower intensity, which an emitter's range follows
      if (intensityOf(light.color) != intensity)
      {
        light = mdl::applyEmitterAutoRange(light, mdl::EmitterEdit::Reach);
      }
    });
  });
  connectSpin(
    c.intensity,
    "Set Light Intensity",
    [](mdl::LightProperties& light, const double value) {
      light.color = hueOf(light.color) * value;
      // the range of an emitter follows its intensity
      light = mdl::applyEmitterAutoRange(light, mdl::EmitterEdit::Reach);
    });

  connect(c.texture, &QComboBox::activated, this, [this](const int index) {
    const auto texture =
      index == 0 ? std::string{} : m_controls->texture->itemText(index).toStdString();
    editLights(
      "Set Light Texture", [&](mdl::LightProperties& light) { light.texture = texture; });
  });
  connect(c.texture->lineEdit(), &QLineEdit::returnPressed, this, [this]() {
    // an empty text is a placeholder: the engine default is chosen from the list
    const auto text = m_controls->texture->currentText().trimmed();
    if (!text.isEmpty())
    {
      const auto texture =
        text == EngineDefaultTexture ? std::string{} : text.toStdString();
      editLights("Set Light Texture", [&](mdl::LightProperties& light) {
        light.texture = texture;
      });
    }
  });
  connect(c.styleChoice, &QComboBox::activated, this, [this](const int index) {
    auto ok = false;
    const auto style = m_controls->styleChoice->itemData(index).toString().toInt(&ok);
    if (ok)
    {
      editLights(
        "Set Light Style", [&](mdl::LightProperties& light) { light.style = style; });
    }
  });

  // the tab is the switch between the two kinds of light: a click on it writes, the page
  // change of a refresh does not
  connect(
    c.tabs->tabBar(), &TabBar::tabClicked, this, &LightEditorPanel::switchLightKind);

  // an emitter control edits emitters only; after an edit of the reach or the range, auto
  // range recomputes each light from its own values; the start then stays below the range
  // (G0 section 5), which auto range ensures only where it applies
  const auto followReach = std::optional{mdl::EmitterEdit::Reach};
  const auto followRange = std::optional{mdl::EmitterEdit::Range};
  const auto followNothing = std::optional<mdl::EmitterEdit>{};
  const auto forEmitters = [](const std::optional<mdl::EmitterEdit> follow, auto set) {
    return [=](mdl::LightProperties& light, const auto value) {
      if (mdl::lightUsesEmitter(light))
      {
        set(light, value);
        if (follow)
        {
          light = mdl::applyEmitterAutoRange(light, *follow);
          light.emitter.start =
            mdl::clampEmitterStart(light.emitter.start, mdl::emitterRange(light.radius));
        }
      }
    };
  };

  // a curve that gains a reach factor tests the range again (G0 section 5)
  const auto setFalloff =
    forEmitters(followReach, [](mdl::LightProperties& light, const int falloff) {
      light = mdl::applyEmitterFalloff(light, mdl::LightFalloff(falloff));
    });
  connect(c.falloff, &QComboBox::activated, this, [=, this](const int index) {
    auto ok = false;
    const auto falloff = m_controls->falloff->itemData(index).toInt(&ok);
    if (ok)
    {
      editLights("Set Light Falloff", [&](mdl::LightProperties& light) {
        setFalloff(light, falloff);
      });
    }
  });
  connectSpin(
    c.emitSize,
    "Set Light Size",
    forEmitters(followReach, [](mdl::LightProperties& light, const double value) {
      light.emitter.size = value;
    }));
  connectSpin(
    c.emitStart,
    "Set Light Start",
    forEmitters(followReach, [](mdl::LightProperties& light, const double value) {
      light.emitter.start = value;
    }));
  connectCheckBox(
    c.autoRange,
    "Set Light Auto Range",
    forEmitters(followReach, [](mdl::LightProperties& light, const bool checked) {
      light.emitter.autoRange = checked;
    }));
  connectSpin(
    c.range,
    "Set Light Range",
    forEmitters(followRange, [](mdl::LightProperties& light, const double value) {
      light = mdl::withEmitterRange(light, value);
    }));
  connectSpin(
    c.coneH,
    "Set Light Cone",
    forEmitters(followNothing, [](mdl::LightProperties& light, const double value) {
      light.emitter.coneH = value;
    }));
  connectSpin(
    c.coneV,
    "Set Light Cone",
    forEmitters(followNothing, [](mdl::LightProperties& light, const double value) {
      light.emitter.coneV = value;
    }));
  connectSlider(
    c.penumbraSlider,
    c.penumbra,
    "Set Light Penumbra",
    forEmitters(followNothing, [](mdl::LightProperties& light, const double value) {
      light.emitter.penumbra = value;
    }));
  connectSlider(
    c.squarenessSlider,
    c.squareness,
    "Set Light Squareness",
    forEmitters(followNothing, [](mdl::LightProperties& light, const double value) {
      light.emitter.squareness = value;
    }));
  const auto setPattern =
    forEmitters(followNothing, [](mdl::LightProperties& light, const int index) {
      light.emitter.pattern = mdl::LightPattern(index);
    });
  connect(c.pattern, &QComboBox::activated, this, [=, this](const int index) {
    editLights("Set Light Pattern", [&](mdl::LightProperties& light) {
      setPattern(light, index);
    });
  });
  connectSlider(
    c.patternStrengthSlider,
    c.patternStrength,
    "Set Light Pattern Strength",
    forEmitters(followNothing, [](mdl::LightProperties& light, const double value) {
      light.emitter.patternStrength = value;
    }));
  connectSlider(
    c.patternScaleSlider,
    c.patternScale,
    "Set Light Pattern Scale",
    forEmitters(followNothing, [](mdl::LightProperties& light, const double value) {
      light.emitter.patternScale = value;
    }));
  connectSlider(
    c.patternPhaseSlider,
    c.patternPhase,
    "Set Light Pattern Phase",
    forEmitters(followNothing, [](mdl::LightProperties& light, const double value) {
      light.emitter.patternPhase = value;
    }));
  connectCheckBox(
    c.energyClamp,
    "Set Light Energy Clamp",
    forEmitters(followNothing, [](mdl::LightProperties& light, const bool checked) {
      light.emitter.energyClamp = checked;
    }));
  const auto setEffect = forEmitters(
    followNothing,
    [](mdl::LightProperties& light, const int effect) { light.emitter.effect = effect; });
  connect(c.effect, &QComboBox::activated, this, [=, this](const int index) {
    auto ok = false;
    const auto effect = m_controls->effect->itemData(index).toInt(&ok);
    if (ok)
    {
      editLights("Set Light Effect", [&](mdl::LightProperties& light) {
        setEffect(light, effect);
      });
    }
  });
  connectSpin(
    c.effectSpeed,
    "Set Light Effect Speed",
    forEmitters(followNothing, [](mdl::LightProperties& light, const double value) {
      light.emitter.effectSpeed = value;
    }));
  connectSlider(
    c.effectAmountSlider,
    c.effectAmount,
    "Set Light Effect Amount",
    forEmitters(followNothing, [](mdl::LightProperties& light, const double value) {
      light.emitter.effectAmount = value;
    }));
  connectSpin(
    c.effectPhase,
    "Set Light Effect Phase",
    forEmitters(followNothing, [](mdl::LightProperties& light, const double value) {
      light.emitter.effectPhase = value;
    }));

  // the Fog page (V7): every fog control edits fog lights only
  const auto forFogLights = [this](auto set) {
    return [this, set](mdl::LightProperties& light, const auto value) {
      if (isFogLight(m_document.map(), light))
      {
        set(light, value);
      }
    };
  };
  connect(c.makeFogLight, &QAbstractButton::clicked, this, [this]() {
    // without materials no light is a fog light, so every light would be rewritten
    if (!materialsLoaded(m_document.map()))
    {
      return;
    }
    editLights("Make Fog Light", [this](mdl::LightProperties& light) {
      // the stock fog material, an emitter made a texture light as the Texture tab makes
      // it one (LightMakeFogLight); a fog light keeps its material
      if (!isFogLight(m_document.map(), light))
      {
        if (mdl::lightUsesEmitter(light))
        {
          light = mdl::asTextureLight(light);
        }
        light.texture = FogLightTexture;
      }
    });
  });
  const auto setFogMaterial =
    forFogLights([](mdl::LightProperties& light, const std::string& texture) {
      // the list holds lowercase decl names: a re-pick of the material shown keeps the
      // light's own spelling
      if (!kdl::ci::str_is_equal(light.texture, texture))
      {
        light.texture = texture;
      }
    });
  connect(c.fogMaterial, &QComboBox::activated, this, [=, this](const int index) {
    const auto texture = m_controls->fogMaterial->itemText(index).toStdString();
    editLights("Set Light Texture", [&](mdl::LightProperties& light) {
      setFogMaterial(light, texture);
    });
  });
  // the form of the density: a distance, or a faint fog's strength at 500 units; picking
  // a light's own form changes nothing
  const auto setFogDensityForm =
    forFogLights([](mdl::LightProperties& light, const int index) {
      const auto faint = index == 1;
      if (mdl::fogIsFaint(light.fog.distance.value_or(1.0)) != faint)
      {
        light.fog.distance = faint ? mdl::FaintFogStrength : mdl::DefaultFogDistance;
      }
    });
  connect(c.fogDensityForm, &QComboBox::activated, this, [=, this](const int index) {
    editLights("Set Fog Density", [&](mdl::LightProperties& light) {
      setFogDensityForm(light, index);
    });
  });
  // whole units in the map, as the engine writes the slider's distance
  connectSlider(
    c.fogDensitySlider,
    c.fogDensity,
    "Set Fog Density",
    forFogLights([](mdl::LightProperties& light, const double value) {
      light.fog.distance = std::round(mdl::fogDensityToDistance(value));
    }));
  connectSpin(
    c.fogDistance,
    "Set Fog Density",
    forFogLights([](mdl::LightProperties& light, const double value) {
      light.fog.distance = value;
    }));
  connectSlider(
    c.fogStrengthSlider,
    c.fogStrength,
    "Set Fog Density",
    forFogLights([](mdl::LightProperties& light, const double value) {
      light.fog.distance = value;
    }));
  connectSlider(
    c.fogAlbedoSlider,
    c.fogAlbedo,
    "Set Fog Albedo",
    forFogLights(
      [](mdl::LightProperties& light, const double value) { light.fog.albedo = value; }));
  connectSlider(
    c.fogGlowSlider,
    c.fogGlow,
    "Set Fog Glow",
    forFogLights([](mdl::LightProperties& light, const double value) {
      light.fog.emission = value;
    }));
  connectSlider(
    c.fogEdgeSlider,
    c.fogEdge,
    "Set Fog Soft Sides",
    forFogLights(
      [](mdl::LightProperties& light, const double value) { light.fog.edge = value; }));
  const auto setFogDrawnBy = forFogLights(
    [](mdl::LightProperties& light, const int value) { light.fog.volumetric = value; });
  connect(c.fogDrawnBy, &QComboBox::activated, this, [=, this](const int index) {
    auto ok = false;
    const auto value = m_controls->fogDrawnBy->itemData(index).toInt(&ok);
    if (ok)
    {
      editLights("Set Fog Drawn By", [&](mdl::LightProperties& light) {
        setFogDrawnBy(light, value);
      });
    }
  });
  connect(c.lightInTheFog, &QComboBox::activated, this, [this](const int index) {
    editLights("Set Light In The Fog", [&](mdl::LightProperties& light) {
      light.fog.volumetric = index;
    });
  });

  connectCheckBox(
    c.castShadows,
    "Set Light Shadows",
    [](mdl::LightProperties& light, const bool checked) { light.castShadows = checked; });
  connectCheckBox(
    c.skipSpecular,
    "Set Light Specular",
    [](
      mdl::LightProperties& light, const bool checked) { light.skipSpecular = checked; });

  connect(c.resetVolumeButton, &QAbstractButton::clicked, this, [this]() {
    editLights("Reset Light Volume", resetLightVolume);
  });
  // not a light property: the threshold of every point light's handle box (D53); each
  // write saves the preferences and makes every map view and the map window reset their
  // shortcuts, so a burst of steps is written once, when the steps pause
  connect(
    c.handleThreshold, &QDoubleSpinBox::valueChanged, this, [this](const double value) {
      m_controls->pendingHandleThreshold = value;
      m_controls->handleThresholdDelayer->queueSignal();
    });
  // a write still pending when the panel is destroyed is dropped: at shutdown, the
  // preference manager may be gone already
  connect(c.handleThresholdDelayer, &SignalDelayer::processSignal, this, [this]() {
    if (auto& pending = m_controls->pendingHandleThreshold)
    {
      const auto value = *std::exchange(pending, std::nullopt);
      setPref(Preferences::LightVolumeHandleThreshold, float(value / 100.0));
    }
  });
  connect(
    c.drawVolumeButton,
    &QAbstractButton::clicked,
    this,
    &LightEditorPanel::toggleVolumeDrawing);

  connect(c.fixBadTarget, &QAbstractButton::clicked, this, [this]() {
    removeTargetProperties(
      "Remove Partial Spot Properties",
      [](const mdl::Entity&, const mdl::LightProperties& light) {
        return light.badTargetInfo;
      });
  });
  connect(c.fixStaleSpotKeys, &QAbstractButton::clicked, this, [this]() {
    removeTargetProperties("Remove Stale Spot Properties", hasStaleSpotKeys);
  });
  connect(
    c.convertLightOrigin,
    &QAbstractButton::clicked,
    this,
    &LightEditorPanel::convertLightOrigins);

  connect(m_modeTabs, &TabBook::pageChanged, this, [this](const int index) {
    m_controls->modePage = index;
    if (index == SelectedModePageIndex && !isOutOfSight())
    {
      updateControls();
    }
  });

  connect(c.tabs, &TabBook::pageChanged, this, [this](const int index) {
    auto& controls = *m_controls;
    controls.page = index;
    fitTabPages({controls.emitterPage, controls.texturePage, controls.fogPage}, index);
  });
}

} // namespace tb::ui
