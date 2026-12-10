/*
 Copyright (C) 2026 Kristian Duske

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

#include "ui/SculptPaintPalette.h"

#include <QAbstractItemView>
#include <QAbstractSpinBox>
#include <QButtonGroup>
#include <QCheckBox>
#include <QCloseEvent>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QEvent>
#include <QFormLayout>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QImage>
#include <QKeyEvent>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QPainter>
#include <QPixmap>
#include <QShortcut>
#include <QSignalBlocker>
#include <QSlider>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>

#include "gl/Material.h"
#include "gl/MaterialManager.h"
#include "gl/Texture.h"
#include "gl/TextureBuffer.h"
#include "mdl/BrushFace.h"
#include "mdl/Map.h"
#include "ui/ElidedLabel.h"
#include "ui/ImageUtils.h"
#include "ui/MapDocument.h"
#include "ui/QColorUtils.h"
#include "ui/SculptPaintTool.h"
#include "ui/ViewConstants.h"

#include <algorithm>
#include <cmath>
#include <filesystem>

namespace tb::ui
{
namespace
{

constexpr int SizeSliderSteps = 1000;
constexpr double SliderMinSize = 16.0;
constexpr double SliderMaxSize = 8192.0;

class SculptSpinBoxFocusFilter : public QObject
{
private:
  QAbstractSpinBox& m_spinBox;
  std::function<void()> m_returnFocus;

public:
  SculptSpinBoxFocusFilter(QAbstractSpinBox& spinBox, std::function<void()> returnFocus)
    : QObject{&spinBox}
    , m_spinBox{spinBox}
    , m_returnFocus{std::move(returnFocus)}
  {
    m_spinBox.setFocusPolicy(Qt::ClickFocus);
    m_spinBox.installEventFilter(this);
    if (auto* edit = m_spinBox.findChild<QLineEdit*>())
    {
      edit->installEventFilter(this);
    }
  }

  bool eventFilter(QObject* watched, QEvent* event) override
  {
    if (event->type() == QEvent::KeyPress)
    {
      auto* keyEvent = static_cast<QKeyEvent*>(event);
      if (keyEvent->key() == Qt::Key_Escape)
      {
        m_spinBox.clearFocus();
        m_returnFocus();
        return true;
      }
    }
    else if (watched == &m_spinBox && event->type() == QEvent::MouseButtonRelease)
    {
      QTimer::singleShot(0, &m_spinBox, [this]() {
        m_spinBox.clearFocus();
        m_returnFocus();
      });
    }
    return QObject::eventFilter(watched, event);
  }
};

class ComboPopupHideFilter : public QObject
{
private:
  std::function<void()> m_returnFocus;

public:
  ComboPopupHideFilter(QObject* parent, std::function<void()> returnFocus)
    : QObject{parent}
    , m_returnFocus{std::move(returnFocus)}
  {
  }

  bool eventFilter(QObject* watched, QEvent* event) override
  {
    if (event->type() == QEvent::Hide)
    {
      m_returnFocus();
    }
    return QObject::eventFilter(watched, event);
  }
};

int sizeToSlider(const double size)
{
  const double clamped = std::clamp(size, SliderMinSize, SliderMaxSize);
  const double ratio =
    std::log2(clamped / SliderMinSize) / std::log2(SliderMaxSize / SliderMinSize);
  return static_cast<int>(std::llround(ratio * SizeSliderSteps));
}

double sliderToSize(const int sliderValue)
{
  const double ratio =
    std::clamp(static_cast<double>(sliderValue) / SizeSliderSteps, 0.0, 1.0);
  return std::round(SliderMinSize * std::pow(SliderMaxSize / SliderMinSize, ratio));
}

struct OpSpec
{
  mdl::SculptOperation op;
  const char* label;
  const char* iconFile;
  const char* tooltip;
};

constexpr std::array<OpSpec, 8> OperationSpecs{{
  {mdl::SculptOperation::Raise, "Raise", "SculptRaise.svg", "Raise encompassed surfaces along the hovered normal"},
  {mdl::SculptOperation::Lower, "Lower", "SculptLower.svg", "Lower encompassed surfaces opposite the hovered normal"},
  {mdl::SculptOperation::Level, "Flatten", "SculptLevel.svg", "Extend a flat plane outward from the initial contact point"},
  {mdl::SculptOperation::Ramp, "Ramp", "SculptRamp.svg", "Extend a sloped plane matching the initial clicked face's angle"},
  {mdl::SculptOperation::Smooth, "Smooth", "SculptSmooth.svg", "Relax peaks toward neighboring vertices"},
  {mdl::SculptOperation::Roughen, "Roughen", "SculptRoughen.svg", "Apply random grid-snapped height variation"},
  {mdl::SculptOperation::Paint, "Paint", "SculptPaint.svg", "Lay the current material across encompassed faces"},
  {mdl::SculptOperation::Erase, "Erase", "SculptErase.svg", "Restore encompassed faces back to their pre-paint material"},
}};

QString formatGridStep(const double step)
{
  return QString::number(step, 'g', 6);
}

QPixmap buildMaterialSwatch(const gl::Material* material, const int swatchSize)
{
  QImage img{swatchSize, swatchSize, QImage::Format_RGBA8888};
  img.fill(QColor{70, 70, 70});

  if (material != nullptr)
  {
    if (const auto* tex = material->texture())
    {
      const auto& buffers = tex->buffersIfLoaded();
      if (!buffers.empty() && tex->width() > 0u && tex->height() > 0u)
      {
        const auto& mip0 = buffers.front();
        QImage src;
        if (
          tex->format() == GL_RGBA
          && mip0.size() >= tex->width() * tex->height() * 4u)
        {
          src = QImage{
            mip0.data(),
            static_cast<int>(tex->width()),
            static_cast<int>(tex->height()),
            static_cast<int>(tex->width() * 4u),
            QImage::Format_RGBA8888};
        }
        else if (
          tex->format() == GL_RGB
          && mip0.size() >= tex->width() * tex->height() * 3u)
        {
          src = QImage{
            mip0.data(),
            static_cast<int>(tex->width()),
            static_cast<int>(tex->height()),
            static_cast<int>(tex->width() * 3u),
            QImage::Format_RGB888};
        }
        if (!src.isNull())
        {
          img = src.scaled(
            swatchSize, swatchSize, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        }
        else
        {
          img.fill(toQColor(tex->averageColor()));
        }
      }
      else
      {
        img.fill(toQColor(tex->averageColor()));
      }
    }
  }

  return QPixmap::fromImage(img);
}

} // namespace

SculptPaintPalette::SculptPaintPalette(
  MapDocument& document, SculptPaintTool& tool, QWidget* parent)
  : QWidget{parent}
  , m_document{document}
  , m_tool{tool}
{
  createGui();
  connectObservers();
  syncFromTool();
  updateMaterialIndicator();
}

mdl::SculptOperation SculptPaintPalette::selectedOperation() const
{
  return m_tool.operation();
}

mdl::SculptShape SculptPaintPalette::selectedShape() const
{
  return m_tool.shape();
}

double SculptPaintPalette::selectedSize() const
{
  return m_tool.size();
}

double SculptPaintPalette::selectedIntensity() const
{
  return m_tool.intensity();
}

bool SculptPaintPalette::snapToGridChecked() const
{
  return m_snapToGridButton && m_snapToGridButton->isChecked();
}

bool SculptPaintPalette::alsoPaintChecked() const
{
  return m_alsoPaintCheck && m_alsoPaintCheck->isChecked();
}

bool SculptPaintPalette::handleShortcutKey(const int key)
{
  if (
    (m_sizeSpin && m_sizeSpin->hasFocus())
    || (m_intensitySpin && m_intensitySpin->hasFocus()))
  {
    return false;
  }

  switch (key)
  {
  case Qt::Key_BracketLeft:
    m_tool.decreaseSize();
    return true;
  case Qt::Key_BracketRight:
    m_tool.increaseSize();
    return true;
  case Qt::Key_O:
    m_tool.cycleShape();
    return true;
  default:
    return false;
  }
}

void SculptPaintPalette::createGui()
{
  const auto queueReturnFocus = [this]() {
    QTimer::singleShot(0, this, [this]() { emit requestMapViewFocus(); });
  };

  auto* rootLayout = new QVBoxLayout{};
  rootLayout->setContentsMargins(
    LayoutConstants::NarrowHMargin,
    LayoutConstants::NarrowVMargin,
    LayoutConstants::NarrowHMargin,
    LayoutConstants::NarrowVMargin);
  rootLayout->setSpacing(LayoutConstants::NarrowVMargin);

  // Operations group (3D cross-section icons)
  auto* opBox = new QGroupBox{tr("Operation")};
  auto* opGrid = new QGridLayout{};
  opGrid->setContentsMargins(
    LayoutConstants::NarrowHMargin,
    LayoutConstants::NarrowVMargin,
    LayoutConstants::NarrowHMargin,
    LayoutConstants::NarrowVMargin);
  opGrid->setSpacing(LayoutConstants::NarrowHMargin);

  m_opGroup = new QButtonGroup{this};
  m_opGroup->setExclusive(true);

  for (size_t i = 0u; i < OperationSpecs.size(); ++i)
  {
    const auto& spec = OperationSpecs[i];
    auto* btn = new QToolButton{};
    btn->setCheckable(true);
    btn->setAutoRaise(false);
    btn->setIcon(loadSVGIcon(std::filesystem::path{spec.iconFile}));
    btn->setIconSize(QSize{24, 24});
    btn->setText(tr(spec.label));
    btn->setToolButtonStyle(Qt::ToolButtonTextUnderIcon);
    btn->setToolTip(tr(spec.tooltip));
    btn->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    btn->setFocusPolicy(Qt::NoFocus);

    m_opGroup->addButton(btn, static_cast<int>(spec.op));
    m_opButtons[i] = btn;
    opGrid->addWidget(btn, static_cast<int>(i / 4u), static_cast<int>(i % 4u));
  }

  connect(
    m_opGroup,
    &QButtonGroup::idClicked,
    this,
    [this, queueReturnFocus](const int id) {
      m_tool.setOperation(static_cast<mdl::SculptOperation>(id));
      queueReturnFocus();
    });

  m_alsoPaintCheck = new QCheckBox{tr("Also lay the current material")};
  m_alsoPaintCheck->setFocusPolicy(Qt::NoFocus);
  m_alsoPaintCheck->setToolTip(
    tr("When enabled, sculpt strokes also paint swept surfaces in the same undo step"));
  connect(m_alsoPaintCheck, &QCheckBox::toggled, this, [this](const bool checked) {
    m_tool.setAlsoPaint(checked);
  });
  connect(m_alsoPaintCheck, &QCheckBox::clicked, this, [queueReturnFocus](bool) {
    queueReturnFocus();
  });

  auto* opOuter = new QVBoxLayout{};
  opOuter->setContentsMargins(0, 0, 0, 0);
  opOuter->setSpacing(LayoutConstants::NarrowVMargin);
  opOuter->addLayout(opGrid);
  opOuter->addWidget(m_alsoPaintCheck);
  opBox->setLayout(opOuter);

  // Current Material indicator
  auto* matBox = new QGroupBox{tr("Current Material")};
  auto* matLayout = new QHBoxLayout{};
  matLayout->setContentsMargins(
    LayoutConstants::NarrowHMargin,
    LayoutConstants::NarrowVMargin,
    LayoutConstants::NarrowHMargin,
    LayoutConstants::NarrowVMargin);
  matLayout->setSpacing(LayoutConstants::MediumHMargin);

  m_materialSwatch = new QLabel{};
  m_materialSwatch->setFixedSize(36, 36);
  m_materialSwatch->setFrameShape(QFrame::Box);

  m_materialLabel = new ElidedLabel{Qt::ElideLeft};
  m_materialLabel->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);

  matLayout->addWidget(m_materialSwatch);
  matLayout->addWidget(m_materialLabel, 1);
  matBox->setLayout(matLayout);

  // Brush parameters
  auto* brushBox = new QGroupBox{tr("Brush")};
  auto* form = new QFormLayout{};
  form->setContentsMargins(
    LayoutConstants::NarrowHMargin,
    LayoutConstants::NarrowVMargin,
    LayoutConstants::NarrowHMargin,
    LayoutConstants::NarrowVMargin);
  form->setSpacing(LayoutConstants::NarrowVMargin);

  // Size row
  m_sizeSlider = new QSlider{Qt::Horizontal};
  m_sizeSlider->setRange(0, SizeSliderSteps);
  m_sizeSlider->setFocusPolicy(Qt::NoFocus);
  m_sizeSpin = new QDoubleSpinBox{};
  m_sizeSpin->setRange(SculptPaintTool::MinSize, SculptPaintTool::MaxSize);
  m_sizeSpin->setDecimals(0);
  m_sizeSpin->setSingleStep(16.0);
  m_sizeSpin->setSuffix(tr(" u"));

  connect(m_sizeSlider, &QSlider::valueChanged, this, [this](const int val) {
    m_tool.setSize(sliderToSize(val));
  });
  connect(m_sizeSlider, &QSlider::sliderReleased, this, queueReturnFocus);
  connect(m_sizeSlider, &QSlider::actionTriggered, this, [queueReturnFocus](int) {
    queueReturnFocus();
  });
  connect(
    m_sizeSpin,
    qOverload<double>(&QDoubleSpinBox::valueChanged),
    this,
    [this](const double val) { m_tool.setSize(val); });
  connect(m_sizeSpin, &QDoubleSpinBox::editingFinished, this, [this, queueReturnFocus]() {
    m_sizeSpin->clearFocus();
    queueReturnFocus();
  });
  new SculptSpinBoxFocusFilter{*m_sizeSpin, queueReturnFocus};

  auto* sizeRow = new QHBoxLayout{};
  sizeRow->setContentsMargins(0, 0, 0, 0);
  sizeRow->addWidget(m_sizeSlider, 1);
  sizeRow->addWidget(m_sizeSpin);
  form->addRow(tr("Size"), sizeRow);

  m_falloffLabel = new QLabel{};
  form->addRow(tr("Falloff"), m_falloffLabel);

  // Intensity row
  m_intensitySlider = new QSlider{Qt::Horizontal};
  m_intensitySlider->setRange(
    static_cast<int>(SculptPaintTool::MinIntensity), 256);
  m_intensitySlider->setFocusPolicy(Qt::NoFocus);
  m_intensitySpin = new QDoubleSpinBox{};
  m_intensitySpin->setRange(
    SculptPaintTool::MinIntensity, SculptPaintTool::MaxIntensity);
  m_intensitySpin->setDecimals(0);
  m_intensitySpin->setSingleStep(4.0);
  m_intensitySpin->setSuffix(tr(" u"));

  connect(m_intensitySlider, &QSlider::valueChanged, this, [this](const int val) {
    m_tool.setIntensity(static_cast<double>(val));
  });
  connect(m_intensitySlider, &QSlider::sliderReleased, this, queueReturnFocus);
  connect(m_intensitySlider, &QSlider::actionTriggered, this, [queueReturnFocus](int) {
    queueReturnFocus();
  });
  connect(
    m_intensitySpin,
    qOverload<double>(&QDoubleSpinBox::valueChanged),
    this,
    [this](const double val) { m_tool.setIntensity(val); });
  connect(
    m_intensitySpin, &QDoubleSpinBox::editingFinished, this, [this, queueReturnFocus]() {
      m_intensitySpin->clearFocus();
      queueReturnFocus();
    });
  new SculptSpinBoxFocusFilter{*m_intensitySpin, queueReturnFocus};

  auto* intensityRow = new QHBoxLayout{};
  intensityRow->setContentsMargins(0, 0, 0, 0);
  intensityRow->addWidget(m_intensitySlider, 1);
  intensityRow->addWidget(m_intensitySpin);
  form->addRow(tr("Intensity"), intensityRow);

  // Shape row
  m_shapeSlider = new QSlider{Qt::Horizontal};
  m_shapeSlider->setRange(0, 5);
  m_shapeSlider->setFocusPolicy(Qt::NoFocus);
  m_shapeSlider->setTickPosition(QSlider::TicksBelow);
  m_shapeSlider->setTickInterval(1);

  m_shapeCombo = new QComboBox{};
  m_shapeCombo->setFocusPolicy(Qt::NoFocus);
  m_shapeCombo->addItems(
    {tr("Circle"),
     tr("Square"),
     tr("Oval"),
     tr("Triangle"),
     tr("Hexagon"),
     tr("Trapezoid")});

  connect(m_shapeSlider, &QSlider::valueChanged, this, [this](const int val) {
    m_tool.setShape(static_cast<mdl::SculptShape>(val));
  });
  connect(m_shapeSlider, &QSlider::sliderReleased, this, queueReturnFocus);
  connect(m_shapeSlider, &QSlider::actionTriggered, this, [queueReturnFocus](int) {
    queueReturnFocus();
  });
  if (auto* popupView = m_shapeCombo->view())
  {
    popupView->installEventFilter(new ComboPopupHideFilter{m_shapeCombo, queueReturnFocus});
  }
  connect(
    m_shapeCombo,
    qOverload<int>(&QComboBox::currentIndexChanged),
    this,
    [this](const int idx) {
      if (idx >= 0 && idx <= 5)
      {
        m_tool.setShape(static_cast<mdl::SculptShape>(idx));
      }
    });
  connect(
    m_shapeCombo, qOverload<int>(&QComboBox::activated), this, [queueReturnFocus](int) {
      queueReturnFocus();
    });

  auto* shapeRow = new QHBoxLayout{};
  shapeRow->setContentsMargins(0, 0, 0, 0);
  shapeRow->addWidget(m_shapeSlider, 1);
  shapeRow->addWidget(m_shapeCombo);
  form->addRow(tr("Shape"), shapeRow);

  m_snapToGridButton = new QToolButton{};
  m_snapToGridButton->setObjectName("SculptPaintPalette_SnapToGrid");
  m_snapToGridButton->setCheckable(true);
  m_snapToGridButton->setAutoRaise(false);
  m_snapToGridButton->setFocusPolicy(Qt::NoFocus);
  m_snapToGridButton->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
  connect(m_snapToGridButton, &QToolButton::toggled, this, [this](const bool checked) {
    m_tool.setSnapToGrid(checked);
  });
  connect(m_snapToGridButton, &QToolButton::clicked, this, [queueReturnFocus](bool) {
    queueReturnFocus();
  });

  m_snapNowButton = new QToolButton{};
  m_snapNowButton->setObjectName("SculptPaintPalette_SnapNow");
  m_snapNowButton->setCheckable(false);
  m_snapNowButton->setAutoRaise(false);
  m_snapNowButton->setText(tr("Snap Now"));
  m_snapNowButton->setFocusPolicy(Qt::NoFocus);
  connect(m_snapNowButton, &QToolButton::clicked, this, [this, queueReturnFocus]() {
    m_tool.snapSelectionToGrid();
    queueReturnFocus();
  });

  auto* gridRow = new QHBoxLayout{};
  gridRow->setContentsMargins(0, 0, 0, 0);
  gridRow->setSpacing(LayoutConstants::NarrowHMargin);
  gridRow->addWidget(m_snapToGridButton, 1);
  gridRow->addWidget(m_snapNowButton);
  form->addRow(tr("Grid"), gridRow);

  const auto addPaletteShortcut = [this](const int key) {
    auto* shortcut = new QShortcut{QKeySequence{key}, this};
    shortcut->setContext(Qt::WidgetWithChildrenShortcut);
    connect(shortcut, &QShortcut::activated, this, [this, key]() {
      handleShortcutKey(key);
    });
  };
  addPaletteShortcut(Qt::Key_BracketLeft);
  addPaletteShortcut(Qt::Key_BracketRight);
  addPaletteShortcut(Qt::Key_O);

  brushBox->setLayout(form);

  rootLayout->addWidget(opBox);
  rootLayout->addWidget(matBox);
  rootLayout->addWidget(brushBox);
  rootLayout->addStretch(1);

  setLayout(rootLayout);
}

void SculptPaintPalette::connectObservers()
{
  m_notifierConnection += m_tool.parametersDidChangeNotifier.connect([this]() {
    syncFromTool();
  });
  m_notifierConnection += m_document.gridDidChangeNotifier.connect([this]() {
    syncFromTool();
  });
  m_notifierConnection += m_document.currentMaterialNameDidChangeNotifier.connect([this]() {
    updateMaterialIndicator();
  });
  m_notifierConnection += m_document.materialCollectionsDidChangeNotifier.connect([this]() {
    updateMaterialIndicator();
  });
}

void SculptPaintPalette::syncFromTool()
{
  const QSignalBlocker opBlock{m_opGroup};
  const QSignalBlocker alsoBlock{m_alsoPaintCheck};
  const QSignalBlocker sizeSliderBlock{m_sizeSlider};
  const QSignalBlocker sizeSpinBlock{m_sizeSpin};
  const QSignalBlocker intSliderBlock{m_intensitySlider};
  const QSignalBlocker intSpinBlock{m_intensitySpin};
  const QSignalBlocker shapeSliderBlock{m_shapeSlider};
  const QSignalBlocker shapeComboBlock{m_shapeCombo};
  const QSignalBlocker snapBlock{m_snapToGridButton};

  const int opId = static_cast<int>(m_tool.operation());
  if (auto* btn = m_opGroup->button(opId))
  {
    btn->setChecked(true);
  }

  const bool isSculptOp =
    m_tool.operation() != mdl::SculptOperation::Paint
    && m_tool.operation() != mdl::SculptOperation::Erase;
  m_alsoPaintCheck->setEnabled(isSculptOp);
  m_alsoPaintCheck->setChecked(m_tool.alsoPaint());

  m_sizeSlider->setValue(sizeToSlider(m_tool.size()));
  m_sizeSpin->setValue(m_tool.size());

  const int outerPct =
    static_cast<int>(std::llround(mdl::sculptFalloff(0.75, m_tool.size()) * 100.0));
  m_falloffLabel->setText(tr("Logarithmic (75% edge: %1%)").arg(outerPct));

  m_intensitySlider->setValue(
    std::clamp(static_cast<int>(std::llround(m_tool.intensity())), 1, 256));
  m_intensitySpin->setValue(m_tool.intensity());

  const int shapeIdx = static_cast<int>(m_tool.shape());
  m_shapeSlider->setValue(shapeIdx);
  m_shapeCombo->setCurrentIndex(shapeIdx);

  const QString stepStr = formatGridStep(m_tool.gridStep());
  const bool snapOn = m_tool.snapToGrid();
  m_snapToGridButton->setChecked(snapOn);
  m_snapToGridButton->setText(
    snapOn ? tr("Snap: On (%1 u)").arg(stepStr) : tr("Snap: Off"));
  m_snapToGridButton->setToolTip(
    tr("Snap brush cursor and sculpted vertices to the current grid (%1 u). Turn off for "
       "smooth freeform sculpting.")
      .arg(stepStr));
  if (m_snapNowButton)
  {
    m_snapNowButton->setToolTip(
      tr("Immediately snap all selected brushes' vertices to the current grid (%1 u)")
        .arg(stepStr));
  }
}

void SculptPaintPalette::updateMaterialIndicator()
{
  const auto& map = m_document.map();
  const auto& name = map.currentMaterialName();
  const bool isEmpty = name.empty() || name == mdl::BrushFace::NoMaterialName;

  m_materialLabel->setText(
    isEmpty ? tr("(none)") : QString::fromStdString(name));
  m_materialLabel->setToolTip(QString::fromStdString(name));

  const auto* material =
    isEmpty ? nullptr : map.materialManager().material(name);
  m_materialSwatch->setPixmap(buildMaterialSwatch(material, 34));
}

SculptPaintDockWidget::SculptPaintDockWidget(QWidget* parent)
  : QDockWidget{tr("Sculpt & Paint"), parent}
{
  setObjectName("SculptPaintDockWidget");
  setAllowedAreas(Qt::AllDockWidgetAreas);
  setFeatures(
    QDockWidget::DockWidgetClosable | QDockWidget::DockWidgetMovable
    | QDockWidget::DockWidgetFloatable);
}

void SculptPaintDockWidget::hideFromTool()
{
  m_suppressCloseSignal = true;
  hide();
  m_suppressCloseSignal = false;
}

void SculptPaintDockWidget::closeEvent(QCloseEvent* event)
{
  QDockWidget::closeEvent(event);
  if (!m_suppressCloseSignal)
  {
    emit closedByUser();
  }
}

void SculptPaintDockWidget::keyPressEvent(QKeyEvent* event)
{
  if (event && event->modifiers() == Qt::NoModifier && widget() != nullptr)
  {
    if (
      auto* palette = qobject_cast<SculptPaintPalette*>(widget());
      palette && palette->handleShortcutKey(event->key()))
    {
      event->accept();
      return;
    }
  }
  QDockWidget::keyPressEvent(event);
}

} // namespace tb::ui
