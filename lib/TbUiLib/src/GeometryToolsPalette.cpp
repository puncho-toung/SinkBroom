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

#include "ui/GeometryToolsPalette.h"

#include <QAbstractSpinBox>
#include <QCheckBox>
#include <QCloseEvent>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QEvent>
#include <QFormLayout>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QShowEvent>
#include <QSignalBlocker>
#include <QSize>
#include <QSpinBox>
#include <QStackedWidget>
#include <QString>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>

#include "ui/BendTool.h"
#include "ui/BevelTool.h"
#include "ui/ImageUtils.h"
#include "ui/InsetTool.h"
#include "ui/MapDocument.h"
#include "ui/MapViewToolBox.h"
#include "ui/SweepTool.h"
#include "ui/TwistTool.h"
#include "ui/ViewConstants.h"

#include "vm/scalar.h"

#include <filesystem>

namespace tb::ui
{
namespace
{

struct GeometryToolSpec
{
  GeometryToolsPalette::ToolSlot slot;
  const char* label;
  const char* iconFile;
  const char* tooltip;
};

constexpr std::array<GeometryToolSpec, 6> ToolSpecs{{
  {GeometryToolsPalette::ToolSlot::Shear, "Shear", "ShearTool.svg", "Shear selected objects and patches"},
  {GeometryToolsPalette::ToolSlot::Sweep,
   "Sweep",
   "SweepTool.svg",
   "Select edges of one face, then drag across the face: on a 3- or 4-edged face 1 edge "
   "bends and 2 fold; 3+ edges, or any edges of a face with 5 or more edges, raise "
   "panels of a dome"},
  {GeometryToolsPalette::ToolSlot::Bevel,
   "Bevel",
   "BevelTool.svg",
   "Drag an edge across a face to pull the bevel (Wheel nudges steps); Shift+Click "
   "applies preloaded Segments & Radius"},
  {GeometryToolsPalette::ToolSlot::Twist,
   "Twist",
   "TwistTool.svg",
   "Click and hold any corner vertex or face center, then drag to twist around its "
   "orthogonal axis"},
  {GeometryToolsPalette::ToolSlot::Bend, "Bend", "BendTool.svg", "Click/box-select vertex or face handles, then use Arrow keys / PgUp / PgDn or drag to bend"},
  {GeometryToolsPalette::ToolSlot::Inset,
   "Inset/Subtract",
   "InsetTool.svg",
   "Draw and sculpt a subtraction volume (Enter subtracts), or Shift+Click a brush face for Auto-Trim"},
}};

class SpinBoxFocusReturnFilter : public QObject
{
private:
  QAbstractSpinBox& m_spinBox;
  std::function<void()> m_returnFocus;

public:
  SpinBoxFocusReturnFilter(QAbstractSpinBox& spinBox, std::function<void()> returnFocus)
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
    QObject::connect(
      &m_spinBox, &QAbstractSpinBox::editingFinished, &m_spinBox, [this]() {
        if (m_spinBox.hasFocus())
        {
          m_spinBox.clearFocus();
          m_returnFocus();
        }
      });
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

enum StackPage
{
  PageEmpty = 0,
  PageShear = 1,
  PageSweep = 2,
  PageBevel = 3,
  PageTwist = 4,
  PageBend = 5,
  PageInset = 6
};

} // namespace

GeometryToolsPalette::GeometryToolsPalette(
  MapDocument& document, MapViewToolBox& toolBox, QWidget* parent)
  : QWidget{parent}
  , m_document{document}
  , m_toolBox{toolBox}
{
  createGui();
  connectObservers();
  syncFromTools();
}

QToolButton* GeometryToolsPalette::toolButton(const ToolSlot slot) const
{
  return m_toolButtons[static_cast<size_t>(slot)];
}

int GeometryToolsPalette::currentPageIndex() const
{
  return m_paramStack ? m_paramStack->currentIndex() : 0;
}

void GeometryToolsPalette::createGui()
{
  setMinimumWidth(252);

  auto* rootLayout = new QVBoxLayout{};
  rootLayout->setContentsMargins(
    LayoutConstants::NarrowHMargin,
    LayoutConstants::NarrowVMargin,
    LayoutConstants::NarrowHMargin,
    LayoutConstants::NarrowVMargin);
  rootLayout->setSpacing(LayoutConstants::NarrowVMargin);

  auto* toolBoxGroup = new QGroupBox{tr("Geometry & Patch Tools"), this};
  auto* gridLayout = new QGridLayout{};
  gridLayout->setContentsMargins(6, 6, 6, 6);
  gridLayout->setSpacing(4);

  for (size_t i = 0u; i < ToolSpecs.size(); ++i)
  {
    const auto& spec = ToolSpecs[i];
    auto* btn = new QToolButton{toolBoxGroup};
    btn->setText(tr(spec.label));
    btn->setIcon(loadSVGIcon(std::filesystem::path{spec.iconFile}));
    btn->setIconSize(QSize{20, 20});
    btn->setToolButtonStyle(Qt::ToolButtonTextUnderIcon);
    btn->setCheckable(true);
    btn->setFocusPolicy(Qt::NoFocus);
    btn->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    btn->setToolTip(tr(spec.tooltip));
    connect(btn, &QToolButton::clicked, this, [this, slot = spec.slot]() {
      toggleToolSlot(slot);
      emit requestMapViewFocus();
    });
    m_toolButtons[i] = btn;
    gridLayout->addWidget(btn, static_cast<int>(i / 3u), static_cast<int>(i % 3u));
  }
  toolBoxGroup->setLayout(gridLayout);

  m_paramStack = new QStackedWidget{this};

  // Page 0: None active
  auto* emptyPage = new QWidget{m_paramStack};
  auto* emptyLayout = new QVBoxLayout{emptyPage};
  auto* emptyLabel = new QLabel{
    tr("Select Shear, Sweep, Bevel, Twist, Bend, or Inset above to edit brushes or "
       "patches."),
    emptyPage};
  emptyLabel->setWordWrap(true);
  emptyLayout->addWidget(emptyLabel);
  emptyLayout->addStretch(1);
  m_paramStack->addWidget(emptyPage);

  // Page 1: Shear
  auto* shearPage = new QGroupBox{tr("Shear"), m_paramStack};
  auto* shearLayout = new QVBoxLayout{shearPage};
  auto* shearHint = new QLabel{
    tr("Drag any side face or edge of the selection bounding box to shear brushes and "
       "patches on grid."),
    shearPage};
  shearHint->setWordWrap(true);
  shearLayout->addWidget(shearHint);
  shearLayout->addStretch(1);
  m_paramStack->addWidget(shearPage);

  // Page 2: Sweep
  auto* sweepPage = new QGroupBox{tr("Sweep"), m_paramStack};
  auto* sweepForm = new QFormLayout{sweepPage};
  const auto degree = QString{QChar{0x00B0}};
  m_sweepStepsSpin = new QSpinBox{sweepPage};
  m_sweepStepsSpin->setRange(SweepTool::MinSteps, SweepTool::MaxSteps);
  m_sweepArcTurnAngleSpin = new QDoubleSpinBox{sweepPage};
  m_sweepArcTurnAngleSpin->setObjectName("sweepArcTurnAngleSpin");
  m_sweepArcTurnAngleSpin->setRange(
    SweepTool::MinArcTurnAngle, SweepTool::MaxArcTurnAngle);
  m_sweepArcTurnAngleSpin->setSingleStep(1.0);
  m_sweepArcTurnAngleSpin->setDecimals(0);
  m_sweepArcTurnAngleSpin->setSuffix(degree);
  m_sweepPitchAngleSpin = new QDoubleSpinBox{sweepPage};
  m_sweepPitchAngleSpin->setObjectName("sweepPitchAngleSpin");
  m_sweepPitchAngleSpin->setRange(SweepTool::MinPitchAngle, SweepTool::MaxPitchAngle);
  m_sweepPitchAngleSpin->setSingleStep(1.0);
  m_sweepPitchAngleSpin->setDecimals(0);
  m_sweepPitchAngleSpin->setSuffix(degree);
  m_sweepSnapCheck = new QCheckBox{tr("Snap to grid"), sweepPage};
  m_sweepSnapCheck->setFocusPolicy(Qt::NoFocus);
  auto* sweepHint = new QLabel{
    tr("Select edges of one face, then drag across the face: on a 3- or 4-edged face 1 "
       "edge bends that edge strip (pull up past radius to add a vertical riser; drag "
       "past the far edge to extrude along the exit tangent) and 2 fold; 3+ edges, or "
       "any edges of a 5+-edged face, raise dome panels (Alt: lift; Wheel: steps; "
       "Shift+Wheel: pitch angle \u00B115\u00B0; Alt+Wheel: arc turn angle "
       "\u00B115\u00B0; Esc: cancel)."),
    sweepPage};
  sweepHint->setWordWrap(true);
  sweepForm->addRow(tr("Steps"), m_sweepStepsSpin);
  sweepForm->addRow(tr("Arc Turn Angle"), m_sweepArcTurnAngleSpin);
  sweepForm->addRow(tr("Pitch Angle"), m_sweepPitchAngleSpin);
  sweepForm->addRow(m_sweepSnapCheck);
  sweepForm->addRow(sweepHint);
  m_paramStack->addWidget(sweepPage);

  connect(
    m_sweepStepsSpin,
    QOverload<int>::of(&QSpinBox::valueChanged),
    this,
    [this](const int val) { m_toolBox.sweepTool().setSteps(val); });
  connect(
    m_sweepArcTurnAngleSpin,
    QOverload<double>::of(&QDoubleSpinBox::valueChanged),
    this,
    [this](const double val) { m_toolBox.sweepTool().setArcTurnAngle(val); });
  connect(
    m_sweepPitchAngleSpin,
    QOverload<double>::of(&QDoubleSpinBox::valueChanged),
    this,
    [this](const double val) { m_toolBox.sweepTool().setPitchAngle(val); });
  new SpinBoxFocusReturnFilter{*m_sweepStepsSpin, [this]() { emit requestMapViewFocus(); }};
  new SpinBoxFocusReturnFilter{
    *m_sweepArcTurnAngleSpin, [this]() { emit requestMapViewFocus(); }};
  new SpinBoxFocusReturnFilter{
    *m_sweepPitchAngleSpin, [this]() { emit requestMapViewFocus(); }};
  connect(m_sweepSnapCheck, &QCheckBox::toggled, this, [this](const bool checked) {
    m_toolBox.sweepTool().setSnapToGrid(checked);
    emit requestMapViewFocus();
  });

  // Page 3: Bevel
  auto* bevelPage = new QGroupBox{tr("Bevel / Rounding"), m_paramStack};
  auto* bevelForm = new QFormLayout{bevelPage};
  m_bevelSegmentsSpin = new QSpinBox{bevelPage};
  m_bevelSegmentsSpin->setRange(BevelTool::MinSegments, BevelTool::MaxSegments);
  m_bevelRadiusSpin = new QDoubleSpinBox{bevelPage};
  m_bevelRadiusSpin->setRange(0.0, 4096.0);
  m_bevelRadiusSpin->setDecimals(1);
  m_bevelRadiusSpin->setSingleStep(4.0);
  m_bevelRadiusSpin->setSuffix(" u");
  m_bevelSnapCheck = new QCheckBox{tr("Snap to Grid"), bevelPage};
  m_bevelSnapCheck->setFocusPolicy(Qt::NoFocus);
  m_bevelApplyBtn = new QPushButton{tr("Apply"), bevelPage};
  m_bevelApplyBtn->setFocusPolicy(Qt::NoFocus);
  m_bevelClearBtn = new QPushButton{tr("Clear Edges"), bevelPage};
  m_bevelClearBtn->setFocusPolicy(Qt::NoFocus);
  m_bevelAllBtn = new QPushButton{tr("Bevel All Edges"), bevelPage};
  m_bevelAllBtn->setFocusPolicy(Qt::NoFocus);
  m_bevelAllBtn->setToolTip(
    tr("Apply the preloaded Segments and Radius to every edge of every selected brush, "
       "reducing radius/steps per brush or skipping thin brushes to avoid slivers"));
  m_bevelStatusLabel = new QLabel{bevelPage};
  m_bevelStatusLabel->setWordWrap(true);
  m_bevelStatusLabel->setVisible(false);
  auto* bevelBtnRow = new QHBoxLayout{};
  bevelBtnRow->addWidget(m_bevelApplyBtn);
  bevelBtnRow->addWidget(m_bevelClearBtn);
  auto* bevelHint = new QLabel{
    tr("Drag an edge across a face to bevel (Wheel nudges steps; applies on release, "
       "Esc cancels).\nSegments & Radius are the preloaded bevel for Shift+Click on an "
       "edge or Bevel All Edges."),
    bevelPage};
  bevelHint->setWordWrap(true);
  bevelForm->addRow(tr("Segments"), m_bevelSegmentsSpin);
  bevelForm->addRow(tr("Radius"), m_bevelRadiusSpin);
  bevelForm->addRow(m_bevelSnapCheck);
  bevelForm->addRow(bevelBtnRow);
  bevelForm->addRow(m_bevelAllBtn);
  bevelForm->addRow(m_bevelStatusLabel);
  bevelForm->addRow(bevelHint);
  m_paramStack->addWidget(bevelPage);

  connect(
    m_bevelSegmentsSpin,
    QOverload<int>::of(&QSpinBox::valueChanged),
    this,
    [this](const int val) { m_toolBox.bevelTool().setSegments(val); });
  connect(
    m_bevelRadiusSpin,
    QOverload<double>::of(&QDoubleSpinBox::valueChanged),
    this,
    [this](const double val) { m_toolBox.bevelTool().setRadius(val); });
  new SpinBoxFocusReturnFilter{*m_bevelSegmentsSpin, [this]() { emit requestMapViewFocus(); }};
  new SpinBoxFocusReturnFilter{*m_bevelRadiusSpin, [this]() { emit requestMapViewFocus(); }};
  connect(m_bevelSnapCheck, &QCheckBox::toggled, this, [this](const bool checked) {
    m_toolBox.bevelTool().setSnapToGrid(checked);
    emit requestMapViewFocus();
  });
  connect(m_bevelApplyBtn, &QPushButton::clicked, this, [this]() {
    m_toolBox.bevelTool().applyBevel();
    emit requestMapViewFocus();
  });
  connect(m_bevelClearBtn, &QPushButton::clicked, this, [this]() {
    m_toolBox.bevelTool().clearSelection();
    emit requestMapViewFocus();
  });
  connect(m_bevelAllBtn, &QPushButton::clicked, this, [this]() {
    m_toolBox.bevelTool().bevelAllEdges();
    emit requestMapViewFocus();
  });

  // Page 4: Twist
  auto* twistPage = new QGroupBox{tr("Twist"), m_paramStack};
  auto* twistForm = new QFormLayout{twistPage};
  auto* axisRow = new QHBoxLayout{};
  const char* axisLabels[3] = {"X", "Y", "Z"};
  for (size_t ax = 0u; ax < 3u; ++ax)
  {
    auto* axBtn = new QToolButton{twistPage};
    axBtn->setText(axisLabels[ax]);
    axBtn->setCheckable(true);
    axBtn->setFocusPolicy(Qt::NoFocus);
    axBtn->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    connect(axBtn, &QToolButton::clicked, this, [this, ax]() {
      m_toolBox.twistTool().setAxis(ax);
      syncFromTools();
      emit requestMapViewFocus();
    });
    m_twistAxisButtons[ax] = axBtn;
    axisRow->addWidget(axBtn);
  }
  m_twistAngleSpin = new QDoubleSpinBox{twistPage};
  m_twistAngleSpin->setRange(-720.0, 720.0);
  m_twistAngleSpin->setDecimals(1);
  m_twistAngleSpin->setSingleStep(15.0);
  m_twistAngleSpin->setSuffix(" deg");
  m_twistSlicesSpin = new QSpinBox{twistPage};
  m_twistSlicesSpin->setRange(TwistTool::MinSlices, TwistTool::MaxSlices);
  m_twistCenteredCheck = new QCheckBox{tr("Centered"), twistPage};
  m_twistCenteredCheck->setFocusPolicy(Qt::NoFocus);
  m_twistSnapCheck = new QCheckBox{tr("Snap to Grid"), twistPage};
  m_twistSnapCheck->setFocusPolicy(Qt::NoFocus);
  m_twistApplyBtn = new QPushButton{tr("Apply (Enter)"), twistPage};
  m_twistApplyBtn->setFocusPolicy(Qt::NoFocus);
  m_twistResetBtn = new QPushButton{tr("Reset"), twistPage};
  m_twistResetBtn->setFocusPolicy(Qt::NoFocus);
  auto* twistBtnRow = new QHBoxLayout{};
  twistBtnRow->addWidget(m_twistApplyBtn);
  twistBtnRow->addWidget(m_twistResetBtn);
  auto* twistHint = new QLabel{
    tr("Click and hold any corner vertex or face center, then drag to twist around its "
       "orthogonal axis."),
    twistPage};
  twistHint->setWordWrap(true);
  twistForm->addRow(tr("Axis"), axisRow);
  twistForm->addRow(tr("Angle"), m_twistAngleSpin);
  twistForm->addRow(tr("Slices"), m_twistSlicesSpin);
  twistForm->addRow(m_twistCenteredCheck);
  twistForm->addRow(m_twistSnapCheck);
  twistForm->addRow(twistBtnRow);
  twistForm->addRow(twistHint);
  m_paramStack->addWidget(twistPage);

  connect(
    m_twistAngleSpin,
    QOverload<double>::of(&QDoubleSpinBox::valueChanged),
    this,
    [this](const double deg) { m_toolBox.twistTool().setAngle(vm::to_radians(deg)); });
  connect(
    m_twistSlicesSpin,
    QOverload<int>::of(&QSpinBox::valueChanged),
    this,
    [this](const int val) { m_toolBox.twistTool().setSlices(val); });
  new SpinBoxFocusReturnFilter{*m_twistAngleSpin, [this]() { emit requestMapViewFocus(); }};
  new SpinBoxFocusReturnFilter{*m_twistSlicesSpin, [this]() { emit requestMapViewFocus(); }};
  connect(m_twistCenteredCheck, &QCheckBox::toggled, this, [this](const bool checked) {
    m_toolBox.twistTool().setCentered(checked);
    emit requestMapViewFocus();
  });
  connect(m_twistSnapCheck, &QCheckBox::toggled, this, [this](const bool checked) {
    m_toolBox.twistTool().setSnapToGrid(checked);
    emit requestMapViewFocus();
  });
  connect(m_twistApplyBtn, &QPushButton::clicked, this, [this]() {
    m_toolBox.twistTool().commitTwist();
    emit requestMapViewFocus();
  });
  connect(m_twistResetBtn, &QPushButton::clicked, this, [this]() {
    m_toolBox.twistTool().reset();
    emit requestMapViewFocus();
  });

  // Page 5: Bend
  auto* bendPage = new QGroupBox{tr("Cantilever Bend"), m_paramStack};
  auto* bendForm = new QFormLayout{bendPage};
  m_bendSlicesSpin = new QSpinBox{bendPage};
  m_bendSlicesSpin->setRange(BendTool::MinSlices, BendTool::MaxSlices);
  m_bendSnapCheck = new QCheckBox{tr("Snap to Grid"), bendPage};
  m_bendSnapCheck->setFocusPolicy(Qt::NoFocus);
  auto* bendHint = new QLabel{
    tr("Click or box-select any vertex or face handle, then use Arrow keys + PgUp/PgDn "
       "or drag (Alt for vertical in 3D) to arc the selection."),
    bendPage};
  bendHint->setWordWrap(true);
  bendForm->addRow(tr("Slices"), m_bendSlicesSpin);
  bendForm->addRow(m_bendSnapCheck);
  bendForm->addRow(bendHint);
  m_paramStack->addWidget(bendPage);

  connect(
    m_bendSlicesSpin,
    QOverload<int>::of(&QSpinBox::valueChanged),
    this,
    [this](const int val) { m_toolBox.bendTool().setSlices(val); });
  new SpinBoxFocusReturnFilter{*m_bendSlicesSpin, [this]() { emit requestMapViewFocus(); }};
  connect(m_bendSnapCheck, &QCheckBox::toggled, this, [this](const bool checked) {
    m_toolBox.bendTool().setSnapToGrid(checked);
    emit requestMapViewFocus();
  });

  // Page 6: Inset/Subtract
  auto* insetPage = new QGroupBox{tr("Inset/Subtract"), m_paramStack};
  auto* insetForm = new QFormLayout{insetPage};
  m_insetSnapCheck = new QCheckBox{tr("Snap to Grid"), insetPage};
  m_insetSnapCheck->setFocusPolicy(Qt::NoFocus);
  m_insetVolumeLabel = new QLabel{tr("No active volume"), insetPage};
  m_insetSubtractBtn = new QPushButton{tr("Subtract (Enter)"), insetPage};
  m_insetSubtractBtn->setFocusPolicy(Qt::NoFocus);
  m_insetClearBtn = new QPushButton{tr("Clear (Esc)"), insetPage};
  m_insetClearBtn->setFocusPolicy(Qt::NoFocus);
  auto* insetBtnRow = new QHBoxLayout{};
  insetBtnRow->addWidget(m_insetSubtractBtn);
  insetBtnRow->addWidget(m_insetClearBtn);

  m_trimWidthPresetCombo = new QComboBox{insetPage};
  m_trimWidthPresetCombo->setObjectName("trimWidthPresetCombo");
  m_trimWidthPresetCombo->setFocusPolicy(Qt::NoFocus);
  m_trimWidthPresetCombo->addItems({"4", "8", "12", "16", "24", "32", "64", "Custom"});
  m_trimWidthPresetCombo->setCurrentText("16");

  m_trimWidthSpin = new QDoubleSpinBox{insetPage};
  m_trimWidthSpin->setObjectName("trimWidthSpin");
  m_trimWidthSpin->setRange(1.0, 1024.0);
  m_trimWidthSpin->setDecimals(0);
  m_trimWidthSpin->setSingleStep(4.0);
  m_trimWidthSpin->setValue(16.0);

  auto* trimWidthRow = new QHBoxLayout{};
  trimWidthRow->addWidget(m_trimWidthPresetCombo);
  trimWidthRow->addWidget(m_trimWidthSpin);

  m_trimFullDepthCheck = new QCheckBox{tr("Full Depth"), insetPage};
  m_trimFullDepthCheck->setObjectName("trimFullDepthCheck");
  m_trimFullDepthCheck->setFocusPolicy(Qt::NoFocus);
  m_trimFullDepthCheck->setChecked(true);

  m_trimDepthSpin = new QDoubleSpinBox{insetPage};
  m_trimDepthSpin->setObjectName("trimDepthSpin");
  m_trimDepthSpin->setRange(1.0, 1024.0);
  m_trimDepthSpin->setDecimals(0);
  m_trimDepthSpin->setSingleStep(4.0);
  m_trimDepthSpin->setValue(16.0);
  m_trimDepthSpin->setEnabled(false);

  m_autoTrimBtn = new QPushButton{tr("Auto-Trim"), insetPage};
  m_autoTrimBtn->setObjectName("autoTrimButton");
  m_autoTrimBtn->setFocusPolicy(Qt::NoFocus);
  m_autoTrimBtn->setEnabled(false);

  auto* insetHint = new QLabel{
    tr("Click/drag to draw a 2D shape (Ctrl+Z undoes vertices), Shift+Drag to extrude "
       "volume, then drag faces, edges, or vertices (Alt+Drag moves volume). Shift+Click "
       "any brush face to set an Auto-Trim target, then click Auto-Trim or press Enter."),
    insetPage};
  insetHint->setWordWrap(true);
  insetForm->addRow(tr("Volume"), m_insetVolumeLabel);
  insetForm->addRow(m_insetSnapCheck);
  insetForm->addRow(insetBtnRow);
  insetForm->addRow(tr("Trim Width"), trimWidthRow);
  insetForm->addRow(m_trimFullDepthCheck);
  insetForm->addRow(tr("Depth"), m_trimDepthSpin);
  insetForm->addRow(m_autoTrimBtn);
  insetForm->addRow(insetHint);
  m_paramStack->addWidget(insetPage);

  connect(m_insetSnapCheck, &QCheckBox::toggled, this, [this](const bool checked) {
    m_toolBox.insetTool().setSnapToGrid(checked);
    emit requestMapViewFocus();
  });
  connect(m_insetSubtractBtn, &QPushButton::clicked, this, [this]() {
    m_toolBox.insetTool().performInset();
    emit requestMapViewFocus();
  });
  connect(m_insetClearBtn, &QPushButton::clicked, this, [this]() {
    m_toolBox.insetTool().clearVolume();
    emit requestMapViewFocus();
  });
  connect(
    m_trimWidthPresetCombo,
    QOverload<int>::of(&QComboBox::currentIndexChanged),
    this,
    [this](const int idx) {
      static constexpr std::array<double, 7> PresetWidths{
        4.0, 8.0, 12.0, 16.0, 24.0, 32.0, 64.0};
      if (idx >= 0 && static_cast<size_t>(idx) < PresetWidths.size())
      {
        m_toolBox.insetTool().setTrimWidth(PresetWidths[static_cast<size_t>(idx)]);
        emit requestMapViewFocus();
      }
    });
  connect(
    m_trimWidthSpin,
    QOverload<double>::of(&QDoubleSpinBox::valueChanged),
    this,
    [this](const double val) { m_toolBox.insetTool().setTrimWidth(val); });
  new SpinBoxFocusReturnFilter{*m_trimWidthSpin, [this]() { emit requestMapViewFocus(); }};
  connect(m_trimFullDepthCheck, &QCheckBox::toggled, this, [this](const bool checked) {
    m_toolBox.insetTool().setTrimFullDepth(checked);
    emit requestMapViewFocus();
  });
  connect(
    m_trimDepthSpin,
    QOverload<double>::of(&QDoubleSpinBox::valueChanged),
    this,
    [this](const double val) { m_toolBox.insetTool().setTrimDepth(val); });
  new SpinBoxFocusReturnFilter{*m_trimDepthSpin, [this]() { emit requestMapViewFocus(); }};
  connect(m_autoTrimBtn, &QPushButton::clicked, this, [this]() {
    m_toolBox.insetTool().performAutoTrim();
    emit requestMapViewFocus();
  });

  rootLayout->addWidget(toolBoxGroup);
  rootLayout->addWidget(m_paramStack);
  rootLayout->addStretch(1);
  setLayout(rootLayout);
}

void GeometryToolsPalette::connectObservers()
{
  m_notifierConnection += m_toolBox.toolActivatedNotifier.connect([this](Tool&) {
    requestSyncFromTools();
  });
  m_notifierConnection += m_toolBox.toolDeactivatedNotifier.connect([this](Tool&) {
    requestSyncFromTools();
  });
  m_notifierConnection += m_document.selectionDidChangeNotifier.connect(
    [this](const mdl::SelectionChange&) { requestSyncFromTools(); });
  m_notifierConnection += m_document.nodeLockingDidChangeNotifier.connect(
    [this](const std::vector<mdl::Node*>&) { requestSyncFromTools(); });
  m_notifierConnection += m_toolBox.bevelTool().parametersDidChangeNotifier.connect(
    [this]() { requestSyncFromTools(); });
  m_notifierConnection += m_toolBox.bevelTool().selectionDidChangeNotifier.connect(
    [this]() { requestSyncFromTools(); });
  m_notifierConnection += m_toolBox.sweepTool().parametersDidChangeNotifier.connect(
    [this]() { requestSyncFromTools(); });
  m_notifierConnection += m_toolBox.twistTool().parametersDidChangeNotifier.connect(
    [this]() { requestSyncFromTools(); });
  m_notifierConnection += m_toolBox.bendTool().parametersDidChangeNotifier.connect(
    [this]() { requestSyncFromTools(); });
  m_notifierConnection += m_toolBox.insetTool().parametersDidChangeNotifier.connect(
    [this]() { requestSyncFromTools(); });
  m_notifierConnection += m_toolBox.insetTool().volumeDidChangeNotifier.connect(
    [this]() { requestSyncFromTools(); });
}

void GeometryToolsPalette::showEvent(QShowEvent* event)
{
  QWidget::showEvent(event);
  if (m_syncPending)
  {
    m_syncPending = false;
    syncFromTools();
  }
}

void GeometryToolsPalette::requestSyncFromTools()
{
  if (parentWidget() != nullptr && !isVisible())
  {
    m_syncPending = true;
    return;
  }
  m_syncPending = false;
  syncFromTools();
}

void GeometryToolsPalette::syncFromTools()
{
  const auto updateBtn = [](QToolButton* btn, const bool enabled, const bool active) {
    const QSignalBlocker block{btn};
    btn->setEnabled(enabled);
    btn->setChecked(active);
  };

  updateBtn(
    m_toolButtons[0], m_toolBox.canToggleShearTool(), m_toolBox.shearToolActive());
  updateBtn(
    m_toolButtons[1], m_toolBox.canToggleSweepTool(), m_toolBox.sweepToolActive());
  updateBtn(
    m_toolButtons[2], m_toolBox.canToggleBevelTool(), m_toolBox.bevelToolActive());
  updateBtn(
    m_toolButtons[3], m_toolBox.canToggleTwistTool(), m_toolBox.twistToolActive());
  updateBtn(
    m_toolButtons[4], m_toolBox.canToggleBendTool(), m_toolBox.bendToolActive());
  updateBtn(
    m_toolButtons[5], m_toolBox.canToggleInsetTool(), m_toolBox.insetToolActive());

  int page = PageEmpty;
  if (m_toolBox.shearToolActive())
  {
    page = PageShear;
  }
  else if (m_toolBox.sweepToolActive())
  {
    page = PageSweep;
  }
  else if (m_toolBox.bevelToolActive())
  {
    page = PageBevel;
  }
  else if (m_toolBox.twistToolActive())
  {
    page = PageTwist;
  }
  else if (m_toolBox.bendToolActive())
  {
    page = PageBend;
  }
  else if (m_toolBox.insetToolActive())
  {
    page = PageInset;
  }
  m_paramStack->setCurrentIndex(page);

  {
    const QSignalBlocker b1{m_sweepStepsSpin};
    const QSignalBlocker b2{m_sweepArcTurnAngleSpin};
    const QSignalBlocker b3{m_sweepPitchAngleSpin};
    const QSignalBlocker b4{m_sweepSnapCheck};
    const auto& sweep = m_toolBox.sweepTool();
    m_sweepStepsSpin->setValue(sweep.steps());
    m_sweepArcTurnAngleSpin->setValue(sweep.arcTurnAngle());
    m_sweepPitchAngleSpin->setValue(sweep.pitchAngle());
    m_sweepSnapCheck->setChecked(sweep.snapToGrid());
  }

  {
    const QSignalBlocker b1{m_bevelSegmentsSpin};
    const QSignalBlocker b2{m_bevelRadiusSpin};
    const QSignalBlocker b3{m_bevelSnapCheck};
    const auto& bevel = m_toolBox.bevelTool();
    m_bevelSegmentsSpin->setValue(bevel.segments());
    m_bevelRadiusSpin->setValue(bevel.radius());
    m_bevelSnapCheck->setChecked(bevel.snapToGrid());
    m_bevelApplyBtn->setEnabled(bevel.hasSelectedEdges() && bevel.radius() > 0.0);
    m_bevelClearBtn->setEnabled(
      bevel.hasSelectedEdges() || bevel.hasPreview() || bevel.previewFailed());
    m_bevelAllBtn->setEnabled(bevel.hasUnlockedSelectedBrushes() && bevel.radius() > 0.0);
    const auto& statusMsg = bevel.lastBevelAllSummary().message;
    m_bevelStatusLabel->setText(QString::fromStdString(statusMsg));
    m_bevelStatusLabel->setVisible(!statusMsg.empty());
  }

  {
    const QSignalBlocker b1{m_twistAngleSpin};
    const QSignalBlocker b2{m_twistSlicesSpin};
    const QSignalBlocker b3{m_twistCenteredCheck};
    const QSignalBlocker b4{m_twistSnapCheck};
    const auto& twist = m_toolBox.twistTool();
    for (size_t ax = 0u; ax < 3u; ++ax)
    {
      const QSignalBlocker ab{m_twistAxisButtons[ax]};
      m_twistAxisButtons[ax]->setChecked(twist.axis() == ax);
    }
    m_twistAngleSpin->setValue(vm::to_degrees(twist.angle()));
    m_twistSlicesSpin->setValue(twist.slices());
    m_twistCenteredCheck->setChecked(twist.centered());
    m_twistSnapCheck->setChecked(twist.snapToGrid());
  }

  {
    const QSignalBlocker b1{m_bendSlicesSpin};
    const QSignalBlocker b2{m_bendSnapCheck};
    const auto& bend = m_toolBox.bendTool();
    m_bendSlicesSpin->setValue(bend.slices());
    m_bendSnapCheck->setChecked(bend.snapToGrid());
  }

  {
    const QSignalBlocker b1{m_insetSnapCheck};
    const QSignalBlocker b2{m_trimWidthPresetCombo};
    const QSignalBlocker b3{m_trimWidthSpin};
    const QSignalBlocker b4{m_trimFullDepthCheck};
    const QSignalBlocker b5{m_trimDepthSpin};
    const auto& inset = m_toolBox.insetTool();
    m_insetSnapCheck->setChecked(inset.snapToGrid());
    if (inset.hasVolume() && inset.volumeBrush())
    {
      const auto sz = inset.volumeBrush()->bounds().size();
      m_insetVolumeLabel->setText(QString::number(sz.x(), 'f', 0) + " x "
                                  + QString::number(sz.y(), 'f', 0) + " x "
                                  + QString::number(sz.z(), 'f', 0) + " u");
      m_insetSubtractBtn->setEnabled(true);
      m_insetClearBtn->setEnabled(true);
    }
    else if (inset.hasDrawingShape())
    {
      m_insetVolumeLabel->setText(
        tr("Drawing shape (%1 vertices) \u2014 Shift+Drag to extrude")
          .arg(static_cast<int>(inset.polyhedron().vertexCount())));
      m_insetSubtractBtn->setEnabled(false);
      m_insetClearBtn->setEnabled(true);
    }
    else if (inset.hasTrimFace())
    {
      m_insetVolumeLabel->setText(tr("Auto-Trim face selected"));
      m_insetSubtractBtn->setEnabled(false);
      m_insetClearBtn->setEnabled(true);
    }
    else
    {
      m_insetVolumeLabel->setText(tr("No active volume"));
      m_insetSubtractBtn->setEnabled(false);
      m_insetClearBtn->setEnabled(false);
    }

    const double trimW = inset.trimWidth();
    m_trimWidthSpin->setValue(trimW);
    static constexpr std::array<double, 7> PresetWidths{
      4.0, 8.0, 12.0, 16.0, 24.0, 32.0, 64.0};
    int matchedIdx = static_cast<int>(PresetWidths.size()); // "Custom"
    for (size_t i = 0u; i < PresetWidths.size(); ++i)
    {
      if (vm::is_equal(trimW, PresetWidths[i], 1e-4))
      {
        matchedIdx = static_cast<int>(i);
        break;
      }
    }
    m_trimWidthPresetCombo->setCurrentIndex(matchedIdx);

    m_trimFullDepthCheck->setChecked(inset.trimFullDepth());
    m_trimDepthSpin->setValue(inset.trimDepth());
    m_trimDepthSpin->setEnabled(!inset.trimFullDepth());
    m_autoTrimBtn->setEnabled(inset.canPerformAutoTrim());
  }
}

void GeometryToolsPalette::toggleToolSlot(const ToolSlot slot)
{
  switch (slot)
  {
  case ToolSlot::Shear:
    m_toolBox.toggleShearTool();
    break;
  case ToolSlot::Sweep:
    m_toolBox.toggleSweepTool();
    break;
  case ToolSlot::Bevel:
    m_toolBox.toggleBevelTool();
    break;
  case ToolSlot::Twist:
    m_toolBox.toggleTwistTool();
    break;
  case ToolSlot::Bend:
    m_toolBox.toggleBendTool();
    break;
  case ToolSlot::Inset:
    m_toolBox.toggleInsetTool();
    break;
  }
}

GeometryToolsDockWidget::GeometryToolsDockWidget(QWidget* parent)
  : QDockWidget{tr("Geometry Tools"), parent}
{
  setObjectName("GeometryToolsDockWidget");
  setAllowedAreas(Qt::AllDockWidgetAreas);
  setFeatures(
    QDockWidget::DockWidgetClosable | QDockWidget::DockWidgetMovable
    | QDockWidget::DockWidgetFloatable);
}

void GeometryToolsDockWidget::hideFromTool()
{
  m_suppressCloseSignal = true;
  hide();
  m_suppressCloseSignal = false;
}

void GeometryToolsDockWidget::closeEvent(QCloseEvent* event)
{
  QDockWidget::closeEvent(event);
  if (!m_suppressCloseSignal)
  {
    emit closedByUser();
  }
}

} // namespace tb::ui
