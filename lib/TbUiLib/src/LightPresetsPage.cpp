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

#include "ui/LightPresetsPage.h"

#include <QAbstractButton>
#include <QAbstractItemView>
#include <QAbstractSlider>
#include <QAbstractSpinBox>
#include <QButtonGroup>
#include <QCheckBox>
#include <QCloseEvent>
#include <QColor>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QEvent>
#include <QFileDialog>
#include <QFrame>
#include <QHBoxLayout>
#include <QHideEvent>
#include <QLabel>
#include <QLayout>
#include <QMessageBox>
#include <QObject>
#include <QRadioButton>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSizePolicy>
#include <QSlider>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>

#include "base/Error.h"
#include "base/Logger.h"
#include "base/Macros.h"
#include "el/Value.h"
#include "fs/DiskIO.h"
#include "fs/File.h"
#include "fs/PathInfo.h"
#include "fs/Reader.h"
#include "mdl/GameConfig.h"
#include "mdl/GameInfo.h"
#include "mdl/GameManager.h"
#include "mdl/Light.h"
#include "mdl/LightVolume.h"
#include "mdl/Map.h"
#include "ui/AppController.h"
#include "ui/BorderLine.h"
#include "ui/ColorButton.h"
#include "ui/FileDialogDefaultDir.h"
#include "ui/FitWidthScrollArea.h"
#include "ui/FormWithSectionsLayout.h"
#include "ui/MapDocument.h"
#include "ui/QPathUtils.h"
#include "ui/QStyleUtils.h"
#include "ui/SpinControl.h"
#include "ui/SystemPaths.h"
#include "ui/ViewConstants.h"

#include "kd/result.h"

#include "vm/vec.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <memory>
#include <sstream>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace tb::ui
{
namespace
{

QString presetControlName(const QString& name)
{
  return "LightPresetsPage_" + name;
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

constexpr auto PositionRange = SpinRange{-131072.0, 131072.0, 2, 1.0, 8.0, 64.0};
constexpr auto RadiusRange = SpinRange{1.0, 131072.0, 2, 1.0, 8.0, 64.0};
constexpr auto IntensityRange = SpinRange{0.0, 8.0, 4, 0.1, 0.5, 1.0};
constexpr auto PenumbraRange = SpinRange{0.0, 1.0, 4, 0.01, 0.1, 0.25};
constexpr auto SquarenessRange =
  SpinRange{mdl::MinEmitterSquareness, mdl::MaxEmitterSquareness, 4, 0.1, 1.0, 4.0};
constexpr auto PatternStrengthRange = SpinRange{0.0, 1.0, 4, 0.01, 0.1, 0.25};
constexpr auto PatternScaleRange = SpinRange{0.01, 64.0, 4, 0.1, 1.0, 4.0};
constexpr auto PatternPhaseRange = SpinRange{0.0, 100.0, 4, 0.1, 1.0, 10.0};
constexpr auto EffectSpeedRange = SpinRange{0.0, 100.0, 4, 0.1, 1.0, 10.0};
constexpr auto EffectAmountRange = SpinRange{0.0, 1.0, 4, 0.01, 0.1, 0.25};
constexpr auto EffectPhaseRange = SpinRange{0.0, 1.0, 4, 0.01, 0.1, 0.25};
constexpr auto EmitterSizeRange = SpinRange{1.0, 131072.0, 2, 1.0, 8.0, 64.0};
constexpr auto EmitterStartRange = SpinRange{0.0, 131072.0, 2, 1.0, 8.0, 64.0};
constexpr auto EmitterRangeRange =
  SpinRange{mdl::MinEmitterRange, 131072.0, 2, 1.0, 8.0, 64.0};
constexpr auto ConeRange =
  SpinRange{mdl::MinEmitterCone, mdl::MaxEmitterCone, 2, 1.0, 5.0, 15.0};

constexpr auto SliderSteps = 1000;
constexpr auto CommitDelay = std::chrono::milliseconds{200};

class PresetWheelGuard : public QObject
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

void guardWheel(const std::vector<QObject*>& inputs, PresetWheelGuard* guard)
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

QHBoxLayout* createRowLayout()
{
  auto* layout = new QHBoxLayout{};
  layout->setContentsMargins(0, 0, 0, 0);
  layout->setSpacing(LayoutConstants::NarrowHMargin);
  return layout;
}

SpinControl* createSpin(const QString& name, const SpinRange& range)
{
  auto* spin = new SpinControl{};
  spin->setObjectName(presetControlName(name));
  spin->setDigits(0, range.decimals);
  spin->setRange(range.min, range.max);
  spin->setIncrements(range.regularIncrement, range.shiftIncrement, range.ctrlIncrement);
  return spin;
}

QWidget* createVec3Widget(
  std::array<SpinControl*, 3>& spins, const QString& name, const SpinRange& range)
{
  const auto suffixes = std::array<QString, 3>{"X", "Y", "Z"};
  auto* layout = createRowLayout();
  for (std::size_t i = 0; i < 3; ++i)
  {
    spins[i] = createSpin(name + suffixes[i], range);
    spins[i]->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    spins[i]->setMinimumWidth(52);
    layout->addWidget(spins[i], 1);
  }
  auto* widget = new QWidget{};
  widget->setLayout(layout);
  return widget;
}

QLayout* createSliderLayout(
  QSlider*& slider, SpinControl*& spin, const QString& name, const SpinRange& range)
{
  slider = new QSlider{Qt::Horizontal};
  slider->setObjectName(presetControlName(name + "Slider"));
  slider->setRange(0, SliderSteps);
  slider->setMinimumWidth(48);
  const auto span = range.max - range.min;
  slider->setSingleStep(
    std::max(
      1,
      static_cast<int>(
        std::ceil(SliderSteps * std::pow(10.0, -range.decimals) / span - 1e-9))));

  spin = createSpin(name, range);
  spin->setMinimumWidth(62);

  auto* layout = createRowLayout();
  layout->addWidget(slider, 1);
  layout->addWidget(spin);
  return layout;
}

QCheckBox* createValueCheckBox(const QString& name, const QString& text)
{
  auto* checkBox = new QCheckBox{text};
  checkBox->setObjectName(presetControlName(name));
  return checkBox;
}

QComboBox* createComboBox(const QString& name, const QStringList& items)
{
  auto* comboBox = new QComboBox{};
  comboBox->setObjectName(presetControlName(name));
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

QToolButton* createTextButton(const QString& name, const QString& text)
{
  auto* button = new QToolButton{};
  button->setObjectName(presetControlName(name));
  button->setText(text);
  button->setToolButtonStyle(Qt::ToolButtonTextOnly);
  button->setMinimumWidth(0);
  return button;
}

void setFalloffItems(QComboBox& comboBox)
{
  comboBox.addItem(
    QObject::tr("Inverse Square (clamped) - PBR safe"),
    static_cast<int>(mdl::LightFalloff::InvSquareClamped));
  comboBox.addItem(
    QObject::tr("Inverse Square (unbounded)"),
    static_cast<int>(mdl::LightFalloff::InvSquare));
  comboBox.addItem(QObject::tr("Linear"), static_cast<int>(mdl::LightFalloff::Linear));
  comboBox.addItem(QObject::tr("Smooth"), static_cast<int>(mdl::LightFalloff::Smooth));
  comboBox.addItem(
    QObject::tr("Exponential"), static_cast<int>(mdl::LightFalloff::Exponential));
}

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

double sliderValue(const SpinControl& spin, const int position)
{
  const auto minimum = spin.minimum();
  const auto value = minimum + (spin.maximum() - minimum) * position / SliderSteps;
  const auto scale = std::pow(10.0, spin.decimals());
  return std::round(value * scale) / scale;
}

int sliderPosition(const SpinControl& spin, const double value)
{
  const auto minimum = spin.minimum();
  const auto maximum = spin.maximum();
  const auto t = (std::clamp(value, minimum, maximum) - minimum) / (maximum - minimum);
  return static_cast<int>(std::lround(t * SliderSteps));
}

double intensityOf(const vm::vec3d& color)
{
  return std::max(mdl::lightIntensity(color), 0.0);
}

vm::vec3d hueOf(const vm::vec3d& color)
{
  const auto intensity = intensityOf(color);
  return intensity > 0.0 ? color / intensity : vm::vec3d{1, 1, 1};
}

QColor toQColor(const vm::vec3d& hue)
{
  return QColor::fromRgbF(
    static_cast<float>(std::clamp(hue.x(), 0.0, 1.0)),
    static_cast<float>(std::clamp(hue.y(), 0.0, 1.0)),
    static_cast<float>(std::clamp(hue.z(), 0.0, 1.0)));
}

QString kindNameLower(const mdl::LightType type)
{
  switch (type)
  {
  case mdl::LightType::Point:
    return QObject::tr("point");
  case mdl::LightType::Spot:
    return QObject::tr("spot");
  case mdl::LightType::Sun:
    return QObject::tr("sun");
    switchDefault();
  }
}

QString applyButtonCaption(const mdl::LightType type)
{
  switch (type)
  {
  case mdl::LightType::Point:
    return QObject::tr("Apply to all point lights");
  case mdl::LightType::Spot:
    return QObject::tr("Apply to all spot lights");
  case mdl::LightType::Sun:
    return QObject::tr("Apply to all sun lights");
    switchDefault();
  }
}

QString formatApplyStatus(
  const mdl::LightType type, const mdl::ApplyLightPresetResult& result)
{
  if (!result.succeeded)
  {
    return QObject::tr("Could not apply preset: conflicting linked groups.");
  }

  const auto kind = kindNameLower(type);
  auto text = QString{};
  if (result.changedCount == 0u)
  {
    text = QObject::tr("No %1 lights changed").arg(kind);
  }
  else
  {
    const auto lightWord =
      result.changedCount == 1u ? QObject::tr("light") : QObject::tr("lights");
    text = QObject::tr("Updated %1 %2 %3").arg(result.changedCount).arg(kind, lightWord);
    if (result.convertedCount > 0u)
    {
      text += QObject::tr(" (%1 converted from texture)").arg(result.convertedCount);
    }
  }

  auto skippedParts = QStringList{};
  if (result.skippedFogCount > 0u)
  {
    skippedParts.push_back(QObject::tr("%1 fog").arg(result.skippedFogCount));
  }
  if (result.skippedLegacyCount > 0u)
  {
    skippedParts.push_back(QObject::tr("%1 legacy").arg(result.skippedLegacyCount));
  }
  if (result.skippedLockedCount > 0u)
  {
    skippedParts.push_back(QObject::tr("%1 locked").arg(result.skippedLockedCount));
  }
  if (!skippedParts.isEmpty())
  {
    text += QObject::tr("; skipped %1").arg(skippedParts.join(", "));
  }

  if (result.usedFogPrefixHeuristic)
  {
    text += QObject::tr(" (materials not loaded: fog check used fogs/ prefix)");
  }

  return text;
}

} // namespace

struct LightPresetsPage::Controls
{
  QComboBox* defaultKind = nullptr;
  QToolButton* saveButton = nullptr;
  QToolButton* loadButton = nullptr;

  QButtonGroup* kindGroup = nullptr;
  std::array<QRadioButton*, 3> kindRadios = {};

  QToolButton* selectAllButton = nullptr;
  QToolButton* selectNoneButton = nullptr;

  FormWithSectionsLayout* form = nullptr;
  std::unordered_map<mdl::LightPresetField, QCheckBox*> applyChecks;
  std::vector<QObject*> inputs;

  // Volume
  SpinControl* range = nullptr;
  QCheckBox* autoRange = nullptr;
  SpinControl* emitSize = nullptr;
  SpinControl* emitStart = nullptr;
  QCheckBox* equalRadius = nullptr;
  SpinControl* radius = nullptr;
  QWidget* radiusXyzContainer = nullptr;
  std::array<SpinControl*, 3> radiusXyz = {};
  QCheckBox* center = nullptr;
  std::array<SpinControl*, 3> centerXyz = {};
  SpinControl* coneH = nullptr;
  SpinControl* coneV = nullptr;

  // Color
  ColorButton* color = nullptr;
  SpinControl* intensity = nullptr;

  // Emitter
  QComboBox* falloff = nullptr;
  QSlider* penumbraSlider = nullptr;
  SpinControl* penumbra = nullptr;
  QSlider* squarenessSlider = nullptr;
  SpinControl* squareness = nullptr;
  QComboBox* pattern = nullptr;
  QSlider* patternStrengthSlider = nullptr;
  SpinControl* patternStrength = nullptr;
  QSlider* patternScaleSlider = nullptr;
  SpinControl* patternScale = nullptr;
  QSlider* patternPhaseSlider = nullptr;
  SpinControl* patternPhase = nullptr;
  QCheckBox* energyClamp = nullptr;
  QComboBox* effect = nullptr;
  SpinControl* effectSpeed = nullptr;
  QSlider* effectAmountSlider = nullptr;
  SpinControl* effectAmount = nullptr;
  SpinControl* effectPhase = nullptr;

  // Misc & volumetric
  QCheckBox* castShadows = nullptr;
  QCheckBox* skipSpecular = nullptr;
  QComboBox* lightInTheFog = nullptr;

  // Footer
  QToolButton* applyButton = nullptr;
  QLabel* statusLabel = nullptr;

  // Conditional rows
  int rangeRow = -1;
  int autoRangeRow = -1;
  int emitSizeRow = -1;
  int emitStartRow = -1;
  int autoRangeNoteRow = -1;
  int equalRadiusRow = -1;
  int radiusRow = -1;
  int centerRow = -1;
  int centerXyzRow = -1;
  int coneRow = -1;
  int falloffRow = -1;
  int penumbraRow = -1;
  int squarenessRow = -1;
  int patternStrengthRow = -1;
  int patternScaleRow = -1;
  int patternPhaseRow = -1;
  int effectSpeedRow = -1;
  int effectAmountRow = -1;
  int effectPhaseRow = -1;
};

LightPresetsPage::LightPresetsPage(
  AppController& appController, MapDocument& document, QWidget* parent)
  : TabBookPage{parent}
  , m_appController{appController}
  , m_document{document}
  , m_config{mdl::defaultLightPresetConfig()}
  , m_commitTimer{new QTimer{this}}
  , m_controls{std::make_unique<Controls>()}
{
  setObjectName("LightEditorPanel_PresetsPage");
  m_commitTimer->setSingleShot(true);
  m_commitTimer->setInterval(CommitDelay);
  connect(
    m_commitTimer, &QTimer::timeout, this, &LightPresetsPage::flushPendingCommit);

  createGui();
  loadFromGameInfo();
  connectControls();
  connectObservers();
  updateControls();
}

LightPresetsPage::~LightPresetsPage()
{
  flushPendingCommit();
}

void LightPresetsPage::hideEvent(QHideEvent* event)
{
  flushPendingCommit();
  TabBookPage::hideEvent(event);
}

void LightPresetsPage::closeEvent(QCloseEvent* event)
{
  flushPendingCommit();
  TabBookPage::closeEvent(event);
}

const mdl::LightPresetConfig& LightPresetsPage::config() const
{
  return m_config;
}

mdl::LightType LightPresetsPage::selectedKind() const
{
  return m_selectedKind;
}

void LightPresetsPage::createGui()
{
  auto& c = *m_controls;

  auto* form = new FormWithSectionsLayout{LayoutConstants::WideHMargin};
  form->setContentsMargins(0, 0, 0, 0);
  form->setHorizontalSpacing(LayoutConstants::NarrowHMargin);
  form->setVerticalSpacing(LayoutConstants::NarrowVMargin);
  c.form = form;

  const auto makeApplyCheck = [&](const mdl::LightPresetField field, const QString& label) {
    auto* check = new QCheckBox{label};
    check->setObjectName(
      presetControlName(
        "Apply_" + QString::fromStdString(std::string{mdl::lightPresetFieldName(field)})));
    check->setToolTip(
      tr("Include %1 when clicking Apply to all").arg(label.toLower()));
    c.applyChecks.emplace(field, check);
    c.inputs.push_back(check);
    return check;
  };

  const auto addFieldRowWidget =
    [&](const mdl::LightPresetField field, const QString& label, QWidget* widget) {
      const auto row = form->rowCount();
      form->addRow(makeApplyCheck(field, label), widget);
      return row;
    };

  const auto addFieldRowLayout =
    [&](const mdl::LightPresetField field, const QString& label, QLayout* layout) {
      const auto row = form->rowCount();
      form->addRow(makeApplyCheck(field, label), layout);
      return row;
    };

  // New lights & file actions
  form->addSection(tr("New lights"));
  c.defaultKind = createComboBox("DefaultKind", {});
  c.defaultKind->addItem(tr("Point"), static_cast<int>(mdl::LightType::Point));
  c.defaultKind->addItem(tr("Spot"), static_cast<int>(mdl::LightType::Spot));
  c.defaultKind->addItem(tr("Sun"), static_cast<int>(mdl::LightType::Sun));
  c.defaultKind->setToolTip(
    tr("Light kind and preset applied to every newly placed light"));
  auto* defaultKindLabel = new QLabel{tr("Default kind")};
  defaultKindLabel->setToolTip(tr("Default kind for new lights"));
  form->addRow(defaultKindLabel, c.defaultKind);

  c.saveButton = createTextButton("Save", tr("Save presets..."));
  c.loadButton = createTextButton("Load", tr("Load presets..."));
  auto* fileRow = createRowLayout();
  fileRow->addWidget(c.saveButton);
  fileRow->addWidget(c.loadButton);
  fileRow->addStretch(1);
  form->addRow(fileRow);

  // Preset kind selector + Apply field All/None controls
  form->addSection(
    tr("Preset"),
    tr("Tick the fields you want Apply to all to overwrite. Position and angles are "
       "never overwritten."));
  c.kindGroup = new QButtonGroup{this};
  auto* kindRow = createRowLayout();
  const auto kindLabels = std::array<QString, 3>{tr("Point"), tr("Spot"), tr("Sun")};
  const auto kindNames =
    std::array<QString, 3>{"KindPoint", "KindSpot", "KindSun"};
  for (std::size_t i = 0; i < 3; ++i)
  {
    c.kindRadios[i] = new QRadioButton{kindLabels[i]};
    c.kindRadios[i]->setObjectName(presetControlName(kindNames[i]));
    c.kindGroup->addButton(c.kindRadios[i], static_cast<int>(i));
    kindRow->addWidget(c.kindRadios[i]);
  }
  kindRow->addStretch(1);
  form->addRow(tr("Kind"), kindRow);

  c.selectAllButton = createTextButton("SelectAll", tr("All"));
  c.selectNoneButton = createTextButton("SelectNone", tr("None"));
  auto* toggleRow = createRowLayout();
  toggleRow->addWidget(c.selectAllButton);
  toggleRow->addWidget(c.selectNoneButton);
  toggleRow->addStretch(1);
  form->addRow(tr("Apply fields"), toggleRow);

  // Volume
  form->addSection(tr("Volume"));
  c.range = createSpin("Range", EmitterRangeRange);
  c.range->setToolTip(tr("How far the light reaches from the bulb: its largest radius"));
  c.rangeRow = addFieldRowWidget(mdl::LightPresetField::Range, tr("Range"), c.range);

  c.autoRange = createValueCheckBox("AutoRange", tr("Enabled"));
  c.autoRange->setToolTip(
    tr("The range follows the intensity, the size, the start and the falloff"));
  c.autoRangeRow =
    addFieldRowWidget(mdl::LightPresetField::AutoRange, tr("Auto range"), c.autoRange);

  c.emitSize = createSpin("EmitSize", EmitterSizeRange);
  c.emitSizeRow =
    addFieldRowWidget(mdl::LightPresetField::Size, tr("Size"), c.emitSize);

  c.emitStart = createSpin("EmitStart", EmitterStartRange);
  c.emitStartRow =
    addFieldRowWidget(mdl::LightPresetField::Start, tr("Start"), c.emitStart);

  auto* autoRangeNote = new QLabel{
    tr("With auto range on, Range follows Intensity, Size, Start and Falloff, and "
       "editing Range sets Size.")};
  autoRangeNote->setWordWrap(true);
  setInfoStyle(autoRangeNote);
  c.autoRangeNoteRow = form->rowCount();
  form->addRow(autoRangeNote);

  c.equalRadius = createValueCheckBox("EqualRadius", tr("Enabled"));
  c.equalRadiusRow = addFieldRowWidget(
    mdl::LightPresetField::EqualRadius, tr("Equilateral"), c.equalRadius);

  c.radius = createSpin("Radius", RadiusRange);
  c.radiusXyzContainer = createVec3Widget(c.radiusXyz, "Radius", RadiusRange);
  auto* radiusLayout = createRowLayout();
  radiusLayout->addWidget(c.radius, 1);
  radiusLayout->addWidget(c.radiusXyzContainer, 1);
  c.radiusRow =
    addFieldRowLayout(mdl::LightPresetField::Radius, tr("Radius"), radiusLayout);

  c.center = createValueCheckBox("Center", tr("Enabled"));
  c.centerRow =
    addFieldRowWidget(mdl::LightPresetField::Center, tr("Bulb offset"), c.center);

  c.centerXyzRow = form->rowCount();
  form->addRow(
    QString{}, createVec3Widget(c.centerXyz, "Center", PositionRange));

  c.coneH = createSpin("ConeH", ConeRange);
  c.coneH->setMinimumWidth(52);
  c.coneH->setToolTip(tr("The full horizontal angle of the beam in degrees"));
  c.coneV = createSpin("ConeV", ConeRange);
  c.coneV->setMinimumWidth(52);
  c.coneV->setToolTip(tr("The full vertical angle of the beam in degrees"));
  auto* coneLayout = createRowLayout();
  coneLayout->addWidget(new QLabel{tr("H")});
  coneLayout->addWidget(c.coneH, 1);
  coneLayout->addWidget(new QLabel{tr("V")});
  coneLayout->addWidget(c.coneV, 1);
  c.coneRow = addFieldRowLayout(mdl::LightPresetField::Cone, tr("Cone"), coneLayout);

  // Color
  form->addSection(tr("Color"));
  c.color = new ColorButton{};
  c.color->setObjectName(presetControlName("Color"));
  addFieldRowWidget(mdl::LightPresetField::Hue, tr("Color"), c.color);

  c.intensity = createSpin("Intensity", IntensityRange);
  c.intensity->setToolTip(tr("The brightest component of the color"));
  addFieldRowWidget(mdl::LightPresetField::Intensity, tr("Intensity"), c.intensity);

  // Emitter
  form->addSection(tr("Emitter"));
  c.falloff = createComboBox("Falloff", {});
  setFalloffItems(*c.falloff);
  c.falloffRow =
    addFieldRowWidget(mdl::LightPresetField::Falloff, tr("Falloff"), c.falloff);

  c.penumbraRow = addFieldRowLayout(
    mdl::LightPresetField::Penumbra,
    tr("Penumbra"),
    createSliderLayout(c.penumbraSlider, c.penumbra, "Penumbra", PenumbraRange));

  c.squarenessRow = addFieldRowLayout(
    mdl::LightPresetField::Squareness,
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
  addFieldRowWidget(mdl::LightPresetField::Pattern, tr("Pattern"), c.pattern);

  c.patternStrengthRow = addFieldRowLayout(
    mdl::LightPresetField::PatternStrength,
    tr("Strength"),
    createSliderLayout(
      c.patternStrengthSlider,
      c.patternStrength,
      "PatternStrength",
      PatternStrengthRange));

  c.patternScaleRow = addFieldRowLayout(
    mdl::LightPresetField::PatternScale,
    tr("Scale"),
    createSliderLayout(
      c.patternScaleSlider, c.patternScale, "PatternScale", PatternScaleRange));

  c.patternPhaseRow = addFieldRowLayout(
    mdl::LightPresetField::PatternPhase,
    tr("Phase"),
    createSliderLayout(
      c.patternPhaseSlider, c.patternPhase, "PatternPhase", PatternPhaseRange));

  c.energyClamp = createValueCheckBox("EnergyClamp", tr("PBR safe"));
  addFieldRowWidget(
    mdl::LightPresetField::EnergyClamp, tr("Energy clamp"), c.energyClamp);

  c.effect = createComboBox("Effect", {});
  setEffectItems(*c.effect);
  c.effect->setToolTip(tr("Varies the light's brightness over time"));
  addFieldRowWidget(mdl::LightPresetField::Effect, tr("Effect"), c.effect);

  c.effectSpeed = createSpin("EffectSpeed", EffectSpeedRange);
  c.effectSpeedRow =
    addFieldRowWidget(mdl::LightPresetField::EffectSpeed, tr("Speed"), c.effectSpeed);

  c.effectAmountRow = addFieldRowLayout(
    mdl::LightPresetField::EffectAmount,
    tr("Amount"),
    createSliderLayout(
      c.effectAmountSlider, c.effectAmount, "EffectAmount", EffectAmountRange));

  c.effectPhase = createSpin("EffectPhase", EffectPhaseRange);
  c.effectPhaseRow =
    addFieldRowWidget(mdl::LightPresetField::EffectPhase, tr("Phase"), c.effectPhase);

  // Misc & volumetric
  form->addSection(tr("Misc"));
  c.castShadows = createValueCheckBox("CastShadows", tr("Enabled"));
  addFieldRowWidget(
    mdl::LightPresetField::CastShadows, tr("Cast shadows"), c.castShadows);

  c.skipSpecular = createValueCheckBox("SkipSpecular", tr("Enabled"));
  addFieldRowWidget(
    mdl::LightPresetField::SkipSpecular, tr("Skip specular"), c.skipSpecular);

  form->addSection(tr("Volumetric fog"));
  c.lightInTheFog =
    createComboBox("LightInTheFog", {tr("Automatic"), tr("Always"), tr("Never")});
  addFieldRowWidget(
    mdl::LightPresetField::Volumetric, tr("Light in the fog"), c.lightInTheFog);

  for (QObject* input : std::vector<QObject*>{
         c.defaultKind,
         c.range,
         c.autoRange,
         c.emitSize,
         c.emitStart,
         c.equalRadius,
         c.radius,
         c.center,
         c.coneH,
         c.coneV,
         c.color,
         c.intensity,
         c.falloff,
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
         c.castShadows,
         c.skipSpecular,
         c.lightInTheFog,
       })
  {
    c.inputs.push_back(input);
  }
  c.inputs.insert(c.inputs.end(), c.kindRadios.begin(), c.kindRadios.end());
  c.inputs.insert(c.inputs.end(), c.radiusXyz.begin(), c.radiusXyz.end());
  c.inputs.insert(c.inputs.end(), c.centerXyz.begin(), c.centerXyz.end());

  guardWheel(c.inputs, new PresetWheelGuard{this});

  auto* contentLayout = new QVBoxLayout{};
  contentLayout->setContentsMargins(
    LayoutConstants::WideHMargin,
    LayoutConstants::WideVMargin,
    LayoutConstants::MediumHMargin,
    LayoutConstants::WideVMargin);
  contentLayout->setSpacing(LayoutConstants::MediumVMargin);
  contentLayout->addLayout(form);
  contentLayout->addStretch(1);

  auto* content = new QWidget{};
  content->setLayout(contentLayout);

  auto* scrollArea = new FitWidthScrollArea{};
  scrollArea->setWidget(content);

  // Footer bar pinned below scroll area: Apply button + status line
  c.applyButton =
    createTextButton("ApplyToAll", applyButtonCaption(m_selectedKind));
  c.applyButton->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);

  c.statusLabel = new QLabel{};
  c.statusLabel->setObjectName(presetControlName("Status"));
  c.statusLabel->setWordWrap(true);
  setInfoStyle(c.statusLabel);

  auto* footerLayout = new QVBoxLayout{};
  footerLayout->setContentsMargins(
    LayoutConstants::WideHMargin,
    LayoutConstants::MediumVMargin,
    LayoutConstants::WideHMargin,
    LayoutConstants::WideVMargin);
  footerLayout->setSpacing(LayoutConstants::NarrowVMargin);
  footerLayout->addWidget(c.applyButton);
  footerLayout->addWidget(c.statusLabel);

  auto* outerLayout = new QVBoxLayout{};
  outerLayout->setContentsMargins(0, 0, 0, 0);
  outerLayout->setSpacing(0);
  outerLayout->addWidget(scrollArea, 1);
  outerLayout->addWidget(new BorderLine{BorderLine::Direction::Horizontal});
  outerLayout->addLayout(footerLayout);
  setLayout(outerLayout);
}

void LightPresetsPage::connectControls()
{
  auto& c = *m_controls;

  const auto editPreset =
    [this](const auto& mutate, const bool commitImmediately = true) {
      auto& preset = mdl::presetForType(m_config, m_selectedKind);
      mutate(preset);
      updateControls();
      if (commitImmediately)
      {
        commitConfig();
      }
      else
      {
        scheduleCommit();
      }
    };

  const auto connectSpin = [&](SpinControl* spin, auto set) {
    connect(
      spin,
      &QDoubleSpinBox::valueChanged,
      this,
      [editPreset, set](const double value) {
        editPreset(
          [&](mdl::LightPreset& preset) { set(preset.properties, value); }, false);
      });
    connect(
      spin,
      &QAbstractSpinBox::editingFinished,
      this,
      &LightPresetsPage::flushPendingCommit);
  };

  const auto connectSlider = [&](QSlider* slider, SpinControl* spin, auto set) {
    connectSpin(spin, set);

    const auto pressedPosition = std::make_shared<int>(slider->value());
    connect(slider, &QSlider::sliderPressed, this, [slider, pressedPosition]() {
      *pressedPosition = slider->value();
    });
    connect(
      slider,
      &QSlider::valueChanged,
      this,
      [this, slider, spin, editPreset, set](const int position) {
        const auto value = sliderValue(*spin, position);
        if (slider->isSliderDown())
        {
          if (m_commitTimer)
          {
            m_commitTimer->stop();
          }
          const auto blocker = QSignalBlocker{spin};
          spin->setValue(value);
          auto& preset = mdl::presetForType(m_config, m_selectedKind);
          set(preset.properties, value);
          m_commitPending = true;
        }
        else
        {
          editPreset(
            [&](mdl::LightPreset& preset) { set(preset.properties, value); }, false);
        }
      });
    connect(
      slider,
      &QSlider::sliderReleased,
      this,
      [this, slider, spin, pressedPosition, set]() {
        if (slider->value() != *pressedPosition)
        {
          const auto value = sliderValue(*spin, slider->value());
          auto& preset = mdl::presetForType(m_config, m_selectedKind);
          set(preset.properties, value);
          updateControls();
          m_commitPending = true;
        }
        flushPendingCommit();
      });
  };

  // Default kind for new lights
  connect(c.defaultKind, &QComboBox::activated, this, [this](const int index) {
    auto ok = false;
    const auto val = m_controls->defaultKind->itemData(index).toInt(&ok);
    if (ok)
    {
      m_config.defaultCreateType = static_cast<mdl::LightType>(val);
      commitConfig();
    }
  });

  // Save / Load buttons
  connect(
    c.saveButton, &QAbstractButton::clicked, this, &LightPresetsPage::savePresetsToFile);
  connect(
    c.loadButton,
    &QAbstractButton::clicked,
    this,
    &LightPresetsPage::loadPresetsFromFile);

  // Kind selector radios
  for (const auto type :
       {mdl::LightType::Point, mdl::LightType::Spot, mdl::LightType::Sun})
  {
    connect(
      c.kindRadios[static_cast<std::size_t>(type)],
      &QAbstractButton::clicked,
      this,
      [this, type]() {
        m_selectedKind = type;
        updateControls();
      });
  }

  // All / None toggles
  connect(c.selectAllButton, &QAbstractButton::clicked, this, [this]() {
    setAllApplyFields(true);
  });
  connect(c.selectNoneButton, &QAbstractButton::clicked, this, [this]() {
    setAllApplyFields(false);
  });

  // Per-field apply checkboxes
  for (const auto& [field, checkBox] : c.applyChecks)
  {
    const auto presetField = field;
    connect(
      checkBox, &QAbstractButton::clicked, this, [this, presetField](const bool checked) {
        auto& preset = mdl::presetForType(m_config, m_selectedKind);
        mdl::setApplyField(preset, presetField, checked);
        commitConfig();
      });
  }

  // Volume fields
  connectSpin(c.range, [](mdl::LightProperties& light, const double value) {
    light = mdl::withEmitterRange(light, value);
    light = mdl::applyEmitterAutoRange(light, mdl::EmitterEdit::Range);
    light.emitter.start =
      mdl::clampEmitterStart(light.emitter.start, mdl::emitterRange(light.radius));
  });
  connect(
    c.autoRange, &QAbstractButton::clicked, this, [editPreset](const bool checked) {
      editPreset([&](mdl::LightPreset& preset) {
        auto& light = preset.properties;
        light.emitter.autoRange = checked;
        light = mdl::applyEmitterAutoRange(light, mdl::EmitterEdit::Reach);
        light.emitter.start =
          mdl::clampEmitterStart(light.emitter.start, mdl::emitterRange(light.radius));
      });
    });
  connectSpin(c.emitSize, [](mdl::LightProperties& light, const double value) {
    light.emitter.size = value;
    light = mdl::applyEmitterAutoRange(light, mdl::EmitterEdit::Reach);
    light.emitter.start =
      mdl::clampEmitterStart(light.emitter.start, mdl::emitterRange(light.radius));
  });
  connectSpin(c.emitStart, [](mdl::LightProperties& light, const double value) {
    light.emitter.start = value;
    light = mdl::applyEmitterAutoRange(light, mdl::EmitterEdit::Reach);
    light.emitter.start =
      mdl::clampEmitterStart(light.emitter.start, mdl::emitterRange(light.radius));
  });
  connect(
    c.equalRadius, &QAbstractButton::clicked, this, [editPreset](const bool checked) {
      editPreset([&](mdl::LightPreset& preset) {
        auto& light = preset.properties;
        light.equalRadius = checked;
        if (checked)
        {
          const auto r = light.type == mdl::LightType::Point
                           ? mdl::emitterRange(light.radius)
                           : light.radius.x();
          light.radius = vm::vec3d{r, r, r};
          light = mdl::applyEmitterOmniRangeFloor(light);
          light = mdl::applyEmitterAutoRange(light, mdl::EmitterEdit::Range);
        }
      });
    });
  connectSpin(c.radius, [](mdl::LightProperties& light, const double value) {
    light.radius = vm::vec3d{value, value, value};
    light.equalRadius = true;
  });
  for (std::size_t i = 0; i < 3; ++i)
  {
    connectSpin(c.radiusXyz[i], [i](mdl::LightProperties& light, const double value) {
      light.radius[i] = value;
      light.equalRadius = false;
      light = mdl::applyEmitterOmniRangeFloor(light);
      light = mdl::applyEmitterAutoRange(light, mdl::EmitterEdit::Range);
    });
  }
  connect(c.center, &QAbstractButton::clicked, this, [editPreset](const bool checked) {
    editPreset([&](mdl::LightPreset& preset) { preset.properties.hasCenter = checked; });
  });
  for (std::size_t i = 0; i < 3; ++i)
  {
    connectSpin(c.centerXyz[i], [i](mdl::LightProperties& light, const double value) {
      light.center[i] = value;
    });
  }
  connectSpin(c.coneH, [](mdl::LightProperties& light, const double value) {
    light.emitter.coneH = value;
  });
  connectSpin(c.coneV, [](mdl::LightProperties& light, const double value) {
    light.emitter.coneV = value;
  });

  // Color
  connect(
    c.color, &ColorButton::colorChangedByUser, this, [editPreset](const QColor& col) {
      const auto hue = vm::vec3d{col.redF(), col.greenF(), col.blueF()};
      editPreset([&](mdl::LightPreset& preset) {
        auto& light = preset.properties;
        const auto intensity = intensityOf(light.color);
        light.color = hue * intensity;
        if (intensityOf(light.color) != intensity)
        {
          light = mdl::applyEmitterAutoRange(light, mdl::EmitterEdit::Reach);
        }
      });
    });
  connectSpin(c.intensity, [](mdl::LightProperties& light, const double value) {
    light.color = hueOf(light.color) * value;
    light = mdl::applyEmitterAutoRange(light, mdl::EmitterEdit::Reach);
  });

  // Emitter
  connect(
    c.falloff, &QComboBox::activated, this, [this, editPreset](const int index) {
      auto ok = false;
      const auto falloff = m_controls->falloff->itemData(index).toInt(&ok);
      if (ok)
      {
        editPreset([&](mdl::LightPreset& preset) {
          auto& light = preset.properties;
          light =
            mdl::applyEmitterFalloff(light, static_cast<mdl::LightFalloff>(falloff));
          light.emitter.start =
            mdl::clampEmitterStart(light.emitter.start, mdl::emitterRange(light.radius));
        });
      }
    });
  connectSlider(
    c.penumbraSlider, c.penumbra, [](mdl::LightProperties& light, const double value) {
      light.emitter.penumbra = value;
    });
  connectSlider(
    c.squarenessSlider,
    c.squareness,
    [](mdl::LightProperties& light, const double value) {
      light.emitter.squareness = value;
    });
  connect(c.pattern, &QComboBox::activated, this, [editPreset](const int index) {
    editPreset([&](mdl::LightPreset& preset) {
      preset.properties.emitter.pattern = static_cast<mdl::LightPattern>(index);
    });
  });
  connectSlider(
    c.patternStrengthSlider,
    c.patternStrength,
    [](mdl::LightProperties& light, const double value) {
      light.emitter.patternStrength = value;
    });
  connectSlider(
    c.patternScaleSlider,
    c.patternScale,
    [](mdl::LightProperties& light, const double value) {
      light.emitter.patternScale = value;
    });
  connectSlider(
    c.patternPhaseSlider,
    c.patternPhase,
    [](mdl::LightProperties& light, const double value) {
      light.emitter.patternPhase = value;
    });
  connect(
    c.energyClamp, &QAbstractButton::clicked, this, [editPreset](const bool checked) {
      editPreset([&](mdl::LightPreset& preset) {
        preset.properties.emitter.energyClamp = checked;
      });
    });
  connect(
    c.effect, &QComboBox::activated, this, [this, editPreset](const int index) {
      auto ok = false;
      const auto effect = m_controls->effect->itemData(index).toInt(&ok);
      if (ok)
      {
        editPreset(
          [&](mdl::LightPreset& preset) { preset.properties.emitter.effect = effect; });
      }
    });
  connectSpin(c.effectSpeed, [](mdl::LightProperties& light, const double value) {
    light.emitter.effectSpeed = value;
  });
  connectSlider(
    c.effectAmountSlider,
    c.effectAmount,
    [](mdl::LightProperties& light, const double value) {
      light.emitter.effectAmount = value;
    });
  connectSpin(c.effectPhase, [](mdl::LightProperties& light, const double value) {
    light.emitter.effectPhase = value;
  });

  // Misc & volumetric
  connect(
    c.castShadows, &QAbstractButton::clicked, this, [editPreset](const bool checked) {
      editPreset(
        [&](mdl::LightPreset& preset) { preset.properties.castShadows = checked; });
    });
  connect(
    c.skipSpecular, &QAbstractButton::clicked, this, [editPreset](const bool checked) {
      editPreset(
        [&](mdl::LightPreset& preset) { preset.properties.skipSpecular = checked; });
    });
  connect(c.lightInTheFog, &QComboBox::activated, this, [editPreset](const int index) {
    editPreset(
      [&](mdl::LightPreset& preset) { preset.properties.fog.volumetric = index; });
  });

  // Apply to all button
  connect(c.applyButton, &QAbstractButton::clicked, this, [this]() {
    applyPresetToMap(m_selectedKind);
  });
}

void LightPresetsPage::connectObservers()
{
  m_notifierConnection += m_document.documentWasLoadedNotifier.connect([this]() {
    flushPendingCommit();
    loadFromGameInfo();
    updateControls();
  });

  m_notifierConnection +=
    m_appController.gameManager().lightPresetConfigDidChangeNotifier.connect(
      [this](const mdl::GameInfo& gameInfo) {
        if (!m_committing && gameInfo.gameConfig.name == m_gameName)
        {
          if (m_commitTimer)
          {
            m_commitTimer->stop();
          }
          m_commitPending = false;
          m_config = gameInfo.lightPresetConfig;
          updateControls();
        }
      });
}

void LightPresetsPage::loadFromGameInfo()
{
  const auto& mapGameInfo = m_document.map().gameInfo();
  m_gameName = mapGameInfo.gameConfig.name;
  if (
    const auto* managedInfo = m_appController.gameManager().gameInfo(m_gameName))
  {
    m_config = managedInfo->lightPresetConfig;
  }
  else
  {
    m_config = mapGameInfo.lightPresetConfig;
  }
}

void LightPresetsPage::updateControls()
{
  auto& c = *m_controls;
  const auto& preset = mdl::presetForType(m_config, m_selectedKind);
  const auto& p = preset.properties;
  const auto& e = p.emitter;

  auto blockers = std::vector<QSignalBlocker>{};
  blockers.reserve(c.inputs.size());
  for (auto* input : c.inputs)
  {
    blockers.emplace_back(input);
  }

  // Default kind & active preset kind
  c.defaultKind->setCurrentIndex(
    c.defaultKind->findData(static_cast<int>(m_config.defaultCreateType)));
  c.kindRadios[static_cast<std::size_t>(m_selectedKind)]->setChecked(true);

  // Per-field apply checkboxes
  for (const auto& [field, checkBox] : c.applyChecks)
  {
    checkBox->setChecked(mdl::hasApplyField(preset, field));
  }

  // Row visibility by kind and emitter options
  const auto isPoint = m_selectedKind == mdl::LightType::Point;
  const auto isSpot = m_selectedKind == mdl::LightType::Spot;
  const auto isSun = m_selectedKind == mdl::LightType::Sun;
  const auto isPointOrSun = !isSpot;
  const auto isPointOrSpot = !isSun;
  const auto hasReachCurve = mdl::emitterCurveHasReach(e.falloff);
  const auto patterned = e.pattern != mdl::LightPattern::None;
  const auto animated = e.effect != 0;

  c.form->setRowVisible(c.rangeRow, isPointOrSpot);
  c.form->setRowVisible(c.autoRangeRow, isPointOrSpot && hasReachCurve);
  c.form->setRowVisible(c.emitSizeRow, isPointOrSpot && hasReachCurve);
  c.form->setRowVisible(c.emitStartRow, isPointOrSpot);
  c.form->setRowVisible(c.autoRangeNoteRow, isPointOrSpot && hasReachCurve);
  c.form->setRowVisible(c.equalRadiusRow, isPointOrSun);
  const auto showRadiusRow = isSun || (isPoint && !p.equalRadius);
  c.form->setRowVisible(c.radiusRow, showRadiusRow);
  c.radius->setVisible(showRadiusRow && isSun && p.equalRadius);
  c.radiusXyzContainer->setVisible(showRadiusRow && !p.equalRadius);
  c.form->setRowVisible(c.centerRow, isPointOrSun);
  c.form->setRowVisible(c.centerXyzRow, isPointOrSun && p.hasCenter);
  c.form->setRowVisible(c.coneRow, isSpot);

  c.form->setRowVisible(c.falloffRow, isPointOrSpot);
  c.form->setRowVisible(c.penumbraRow, isSpot);
  c.form->setRowVisible(c.squarenessRow, isSpot);
  c.form->setRowVisible(c.patternStrengthRow, patterned);
  c.form->setRowVisible(c.patternScaleRow, patterned);
  c.form->setRowVisible(c.patternPhaseRow, patterned);
  c.form->setRowVisible(c.effectSpeedRow, animated);
  c.form->setRowVisible(c.effectAmountRow, animated);
  c.form->setRowVisible(c.effectPhaseRow, animated);

  // Dynamic labels matching LightEditorPanel
  c.applyChecks.at(mdl::LightPresetField::Range)
    ->setText(
      isPointOrSpot && mdl::emitterAutoRangeInForce(p) ? tr("Range (auto)")
                                                       : tr("Range"));
  c.applyChecks.at(mdl::LightPresetField::Center)
    ->setText(isPoint ? tr("Bulb offset") : tr("Center"));

  // Populate field values
  c.range->setValue(mdl::emitterRange(p.radius));
  c.autoRange->setChecked(e.autoRange);
  c.emitSize->setValue(e.size);
  c.emitStart->setValue(e.start);
  c.equalRadius->setChecked(p.equalRadius);
  c.radius->setValue(p.radius.x());
  for (std::size_t i = 0; i < 3; ++i)
  {
    c.radiusXyz[i]->setValue(p.radius[i]);
    c.centerXyz[i]->setValue(p.center[i]);
  }
  c.center->setChecked(p.hasCenter);
  c.coneH->setValue(e.coneH);
  c.coneV->setValue(e.coneV);

  c.color->setColor(toQColor(hueOf(p.color)));
  c.intensity->setValue(intensityOf(p.color));

  c.falloff->setCurrentIndex(c.falloff->findData(static_cast<int>(e.falloff)));
  c.penumbra->setValue(e.penumbra);
  if (!c.penumbraSlider->isSliderDown())
  {
    c.penumbraSlider->setValue(sliderPosition(*c.penumbra, e.penumbra));
  }
  c.squareness->setValue(e.squareness);
  if (!c.squarenessSlider->isSliderDown())
  {
    c.squarenessSlider->setValue(sliderPosition(*c.squareness, e.squareness));
  }
  c.pattern->setCurrentIndex(static_cast<int>(e.pattern));
  c.patternStrength->setValue(e.patternStrength);
  if (!c.patternStrengthSlider->isSliderDown())
  {
    c.patternStrengthSlider->setValue(
      sliderPosition(*c.patternStrength, e.patternStrength));
  }
  c.patternScale->setValue(e.patternScale);
  if (!c.patternScaleSlider->isSliderDown())
  {
    c.patternScaleSlider->setValue(sliderPosition(*c.patternScale, e.patternScale));
  }
  c.patternPhase->setValue(e.patternPhase);
  if (!c.patternPhaseSlider->isSliderDown())
  {
    c.patternPhaseSlider->setValue(sliderPosition(*c.patternPhase, e.patternPhase));
  }
  c.energyClamp->setChecked(e.energyClamp);
  c.effect->setCurrentIndex(c.effect->findData(e.effect));
  c.effectSpeed->setValue(e.effectSpeed);
  c.effectAmount->setValue(e.effectAmount);
  if (!c.effectAmountSlider->isSliderDown())
  {
    c.effectAmountSlider->setValue(sliderPosition(*c.effectAmount, e.effectAmount));
  }
  c.effectPhase->setValue(std::clamp(e.effectPhase, 0.0, 1.0));

  c.castShadows->setChecked(p.castShadows);
  c.skipSpecular->setChecked(p.skipSpecular);
  c.lightInTheFog->setCurrentIndex(p.fog.volumetric);

  c.applyButton->setText(applyButtonCaption(m_selectedKind));
}

void LightPresetsPage::scheduleCommit()
{
  m_commitPending = true;
  if (m_commitTimer)
  {
    m_commitTimer->start();
  }
}

void LightPresetsPage::flushPendingCommit()
{
  if (m_commitTimer)
  {
    m_commitTimer->stop();
  }
  if (m_commitPending)
  {
    m_commitPending = false;
    commitConfig();
  }
}

void LightPresetsPage::commitConfig()
{
  if (m_commitTimer)
  {
    m_commitTimer->stop();
  }
  m_commitPending = false;

  auto& gameManager = m_appController.gameManager();
  if (!gameManager.gameInfo(m_gameName))
  {
    return;
  }

  m_committing = true;
  gameManager.updateLightPresetConfig(m_gameName, m_config, m_document.logger())
    | kdl::transform_error([this](const auto& e) {
        m_document.logger().error()
          << "Could not save light presets: " << e.msg;
      });
  m_committing = false;
}

void LightPresetsPage::setAllApplyFields(const bool checked)
{
  auto& preset = mdl::presetForType(m_config, m_selectedKind);
  preset.applyFields = checked ? mdl::availablePresetFields(m_selectedKind)
                               : std::vector<mdl::LightPresetField>{};
  updateControls();
  commitConfig();
}

Result<void> LightPresetsPage::savePresetsToPath(const std::filesystem::path& path)
{
  flushPendingCommit();

  const auto writeFile = [&]() -> Result<void> {
    auto stream = std::stringstream{};
    stream << mdl::toValue(m_config) << "\n";
    const auto text = stream.str();

    return fs::Disk::withOutputStream(path, [&](auto& out) -> Result<void> {
      out << text;
      if (!out)
      {
        return Error{"Failed to write light presets file"};
      }
      return Result<void>{};
    });
  };

  if (const auto parent = path.parent_path(); !parent.empty())
  {
    return fs::Disk::createDirectory(parent)
           | kdl::and_then([&](auto) { return writeFile(); });
  }

  return writeFile();
}

Result<void> LightPresetsPage::loadPresetsFromPath(const std::filesystem::path& path)
{
  return fs::Disk::openFile(path) | kdl::and_then([](const auto& file) {
           auto reader = file->reader().buffer();
           return mdl::parseLightPresetConfig(reader.stringView());
         })
         | kdl::transform([&](auto loaded) {
             m_config = std::move(loaded);
             updateControls();
             commitConfig();
           });
}

void LightPresetsPage::savePresetsToFile()
{
  flushPendingCommit();

  auto defaultDir = fileDialogDefaultDirectory(FileDialogDir::LightPresets);
  if (defaultDir.isEmpty())
  {
    const auto gameDir =
      SystemPaths::userGamesDirectory()
      / m_document.map().gameInfo().gameConfig.configFileFolder();
    defaultDir = pathAsQString(
      fs::Disk::pathInfo(gameDir) == fs::PathInfo::Directory
        ? gameDir
        : SystemPaths::userGamesDirectory());
  }

  const auto suggestedPath =
    pathAsQString(pathFromQString(defaultDir) / "light_presets.txt");
  const auto fileName = QFileDialog::getSaveFileName(
    this,
    tr("Save Light Presets"),
    suggestedPath,
    tr("Light preset files (*.txt *.cfg);;All files (*)"));
  if (fileName.isEmpty())
  {
    return;
  }

  updateFileDialogDefaultDirectoryWithFilename(FileDialogDir::LightPresets, fileName);
  const auto path = pathFromQString(fileName);
  savePresetsToPath(path) | kdl::transform([&]() {
    m_controls->statusLabel->setText(
      tr("Saved presets to %1").arg(pathAsQString(path.filename())));
  }) | kdl::transform_error([&](const auto& e) {
    m_document.logger().error() << "Could not save light presets: " << e.msg;
    QMessageBox::warning(
      this,
      tr("Save Light Presets"),
      tr("Could not save light presets: %1").arg(QString::fromStdString(e.msg)));
  });
}

void LightPresetsPage::loadPresetsFromFile()
{
  auto defaultDir = fileDialogDefaultDirectory(FileDialogDir::LightPresets);
  if (defaultDir.isEmpty())
  {
    const auto gameDir =
      SystemPaths::userGamesDirectory()
      / m_document.map().gameInfo().gameConfig.configFileFolder();
    defaultDir = pathAsQString(
      fs::Disk::pathInfo(gameDir) == fs::PathInfo::Directory
        ? gameDir
        : SystemPaths::userGamesDirectory());
  }

  const auto fileName = QFileDialog::getOpenFileName(
    this,
    tr("Load Light Presets"),
    defaultDir,
    tr("Light preset files (*.txt *.cfg);;All files (*)"));
  if (fileName.isEmpty())
  {
    return;
  }

  updateFileDialogDefaultDirectoryWithFilename(FileDialogDir::LightPresets, fileName);
  const auto path = pathFromQString(fileName);
  loadPresetsFromPath(path) | kdl::transform([&]() {
    m_controls->statusLabel->setText(
      tr("Loaded presets from %1").arg(pathAsQString(path.filename())));
  }) | kdl::transform_error([&](const auto& e) {
    m_document.logger().error() << "Could not load light presets: " << e.msg;
    QMessageBox::warning(
      this,
      tr("Load Light Presets"),
      tr("Could not load light presets: %1").arg(QString::fromStdString(e.msg)));
  });
}

void LightPresetsPage::applyPresetToMap(const mdl::LightType type)
{
  flushPendingCommit();
  const auto& preset = mdl::presetForType(m_config, type);
  const auto result = mdl::applyLightPresetToMap(m_document.map(), preset);
  m_controls->statusLabel->setText(formatApplyStatus(type, result));
}

} // namespace tb::ui
