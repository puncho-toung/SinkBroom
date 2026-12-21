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
#include "ui/BooleanTool.h"
#include "ui/ClipTool.h"
#include "ui/ImageUtils.h"
#include "ui/MapDocument.h"
#include "ui/MapViewToolBox.h"
#include "ui/SpinBoxFocusReturnFilter.h"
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

constexpr std::array<GeometryToolSpec, 9> ToolSpecs{{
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
  {GeometryToolsPalette::ToolSlot::Clip,
   "Clip / Inset",
   "ClipTool.svg",
   "Place 1-3 points (or double-click an intersecting brush face) to clip; Shift+Click a "
   "face for Auto-Trim Inset (double-click an intersecting face for depth); add 4+ points "
   "or close the loop for polygon subtraction (Shift+Drag extrudes a 3D volume)"},
  {GeometryToolsPalette::ToolSlot::Subtract,
   "Subtract",
   "BooleanSubtractTool.svg",
   "Select cutter brush(es), then click an overlapping brush to carve it or press Enter to "
   "carve all overlapping brushes"},
  {GeometryToolsPalette::ToolSlot::Union,
   "Union",
   "BooleanUnionTool.svg",
   "Select brush(es) and click an overlapping brush or press Enter to weld into a true "
   "non-overlapping boolean union (or convex hull)"},
  {GeometryToolsPalette::ToolSlot::Intersect,
   "Intersect",
   "BooleanIntersectTool.svg",
   "Select brush(es) and click an overlapping brush or press Enter to keep only the shared "
   "overlapping volume"},
}};

enum StackPage
{
  PageEmpty = 0,
  PageShear = 1,
  PageSweep = 2,
  PageBevel = 3,
  PageTwist = 4,
  PageBend = 5,
  PageClip = 6,
  PageBooleanSubtract = 7,
  PageBooleanUnion = 8,
  PageBooleanIntersect = 9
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
    tr("Select Shear, Sweep, Bevel, Twist, Bend, Clip / Inset, or a Boolean tool above "
       "to edit brushes or patches."),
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
  m_sweepElbowSpin = new QSpinBox{sweepPage};
  m_sweepElbowSpin->setObjectName("sweepElbowSpin");
  m_sweepElbowSpin->setRange(SweepTool::MinElbowSegments, SweepTool::MaxElbowSegments);
  m_sweepElbowSpin->setSpecialValueText(tr("1 (Straight)"));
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
       "edge bends that edge strip (pull up past radius to add a vertical riser or curved "
       "elbow; drag past the far edge to extrude along the exit tangent) and 2 fold; 3+ "
       "edges, or any edges of a 5+-edged face, raise dome panels (Alt: lift; Wheel: "
       "steps; Ctrl+Wheel: elbow segments; Shift+Wheel: pitch angle \u00B115\u00B0; "
       "Alt+Wheel: arc turn angle \u00B115\u00B0; Esc: cancel)."),
    sweepPage};
  sweepHint->setWordWrap(true);
  sweepForm->addRow(tr("Steps"), m_sweepStepsSpin);
  sweepForm->addRow(tr("Elbow"), m_sweepElbowSpin);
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
    m_sweepElbowSpin,
    QOverload<int>::of(&QSpinBox::valueChanged),
    this,
    [this](const int val) { m_toolBox.sweepTool().setElbowSegments(val); });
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
  new SpinBoxFocusReturnFilter{*m_sweepElbowSpin, [this]() { emit requestMapViewFocus(); }};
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

  // Page 6: Clip / Inset
  auto* clipPage = new QGroupBox{tr("Clip / Inset"), m_paramStack};
  auto* clipForm = new QFormLayout{clipPage};

  auto* sideRow = new QHBoxLayout{};
  struct ClipSideSpec
  {
    ClipTool::ClipSide side;
    const char* label;
    const char* objectName;
  };
  constexpr std::array<ClipSideSpec, 3> SideSpecs{{
    {ClipTool::ClipSide::Front, "Front", "clipSideFrontBtn"},
    {ClipTool::ClipSide::Both, "Both", "clipSideBothBtn"},
    {ClipTool::ClipSide::Back, "Back", "clipSideBackBtn"},
  }};
  for (size_t i = 0u; i < SideSpecs.size(); ++i)
  {
    auto* sideBtn = new QToolButton{clipPage};
    sideBtn->setText(tr(SideSpecs[i].label));
    sideBtn->setObjectName(SideSpecs[i].objectName);
    sideBtn->setCheckable(true);
    sideBtn->setFocusPolicy(Qt::NoFocus);
    sideBtn->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    connect(sideBtn, &QToolButton::clicked, this, [this, side = SideSpecs[i].side]() {
      m_toolBox.clipTool().setClipSide(side);
      emit requestMapViewFocus();
    });
    m_clipSideButtons[i] = sideBtn;
    sideRow->addWidget(sideBtn);
  }

  m_clipStatusLabel = new QLabel{tr("Click brush to place clip/polygon points"), clipPage};
  m_clipStatusLabel->setObjectName("clipStatusLabel");
  m_clipStatusLabel->setWordWrap(true);

  m_clipApplyBtn = new QPushButton{tr("Clip / Inset (Enter)"), clipPage};
  m_clipApplyBtn->setObjectName("clipApplyButton");
  m_clipApplyBtn->setFocusPolicy(Qt::NoFocus);
  m_clipClearBtn = new QPushButton{tr("Clear (Esc)"), clipPage};
  m_clipClearBtn->setObjectName("clipClearButton");
  m_clipClearBtn->setFocusPolicy(Qt::NoFocus);
  auto* clipBtnRow = new QHBoxLayout{};
  clipBtnRow->addWidget(m_clipApplyBtn);
  clipBtnRow->addWidget(m_clipClearBtn);

  m_clipSnapCheck = new QCheckBox{tr("Snap to Grid"), clipPage};
  m_clipSnapCheck->setFocusPolicy(Qt::NoFocus);

  auto* trimGroup = new QGroupBox{tr("Auto-Trim (Shift+Click Face)"), clipPage};
  auto* trimForm = new QFormLayout{trimGroup};

  m_trimWidthPresetCombo = new QComboBox{trimGroup};
  m_trimWidthPresetCombo->setObjectName("trimWidthPresetCombo");
  m_trimWidthPresetCombo->setFocusPolicy(Qt::NoFocus);
  m_trimWidthPresetCombo->addItems({"4", "8", "12", "16", "24", "32", "64", "Custom"});
  m_trimWidthPresetCombo->setCurrentText("16");

  m_trimWidthSpin = new QDoubleSpinBox{trimGroup};
  m_trimWidthSpin->setObjectName("trimWidthSpin");
  m_trimWidthSpin->setRange(1.0, 1024.0);
  m_trimWidthSpin->setDecimals(0);
  m_trimWidthSpin->setSingleStep(4.0);
  m_trimWidthSpin->setValue(16.0);

  auto* trimWidthRow = new QHBoxLayout{};
  trimWidthRow->addWidget(m_trimWidthPresetCombo);
  trimWidthRow->addWidget(m_trimWidthSpin);

  m_trimFullDepthCheck = new QCheckBox{tr("Full Depth"), trimGroup};
  m_trimFullDepthCheck->setObjectName("trimFullDepthCheck");
  m_trimFullDepthCheck->setFocusPolicy(Qt::NoFocus);
  m_trimFullDepthCheck->setChecked(true);

  m_trimDepthSpin = new QDoubleSpinBox{trimGroup};
  m_trimDepthSpin->setObjectName("trimDepthSpin");
  m_trimDepthSpin->setRange(1.0, 1024.0);
  m_trimDepthSpin->setDecimals(0);
  m_trimDepthSpin->setSingleStep(4.0);
  m_trimDepthSpin->setValue(16.0);
  m_trimDepthSpin->setEnabled(false);

  m_autoTrimBtn = new QPushButton{tr("Auto-Trim"), trimGroup};
  m_autoTrimBtn->setObjectName("autoTrimButton");
  m_autoTrimBtn->setFocusPolicy(Qt::NoFocus);
  m_autoTrimBtn->setEnabled(false);

  trimForm->addRow(tr("Trim Width"), trimWidthRow);
  trimForm->addRow(m_trimFullDepthCheck);
  trimForm->addRow(tr("Depth"), m_trimDepthSpin);
  trimForm->addRow(m_autoTrimBtn);

  auto* clipHint = new QLabel{
    tr("2-3 points clip (Ctrl+Enter cycles side). Click point #1 or add 4+ points for a "
       "concave subtraction polygon: Enter cuts through, Shift+Drag extrudes a 3D volume "
       "(Alt+Drag or Arrow keys move volume). Shift+Click any brush face for Auto-Trim."),
    clipPage};
  clipHint->setWordWrap(true);

  clipForm->addRow(tr("Clip Side"), sideRow);
  clipForm->addRow(tr("Status"), m_clipStatusLabel);
  clipForm->addRow(clipBtnRow);
  clipForm->addRow(m_clipSnapCheck);
  clipForm->addRow(trimGroup);
  clipForm->addRow(clipHint);
  m_paramStack->addWidget(clipPage);

  connect(m_clipSnapCheck, &QCheckBox::toggled, this, [this](const bool checked) {
    m_toolBox.clipTool().setSnapToGrid(checked);
    emit requestMapViewFocus();
  });
  connect(m_clipApplyBtn, &QPushButton::clicked, this, [this]() {
    m_toolBox.clipTool().performClip();
    emit requestMapViewFocus();
  });
  connect(m_clipClearBtn, &QPushButton::clicked, this, [this]() {
    m_toolBox.clipTool().reset();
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
        m_toolBox.clipTool().setTrimWidth(PresetWidths[static_cast<size_t>(idx)]);
        emit requestMapViewFocus();
      }
    });
  connect(
    m_trimWidthSpin,
    QOverload<double>::of(&QDoubleSpinBox::valueChanged),
    this,
    [this](const double val) { m_toolBox.clipTool().setTrimWidth(val); });
  new SpinBoxFocusReturnFilter{*m_trimWidthSpin, [this]() { emit requestMapViewFocus(); }};
  connect(m_trimFullDepthCheck, &QCheckBox::toggled, this, [this](const bool checked) {
    m_toolBox.clipTool().setTrimFullDepth(checked);
    emit requestMapViewFocus();
  });
  connect(
    m_trimDepthSpin,
    QOverload<double>::of(&QDoubleSpinBox::valueChanged),
    this,
    [this](const double val) { m_toolBox.clipTool().setTrimDepth(val); });
  new SpinBoxFocusReturnFilter{*m_trimDepthSpin, [this]() { emit requestMapViewFocus(); }};
  connect(m_autoTrimBtn, &QPushButton::clicked, this, [this]() {
    m_toolBox.clipTool().performAutoTrim();
    emit requestMapViewFocus();
  });

  // Page 7: Boolean Subtract
  auto* subtractPage = new QGroupBox{tr("Boolean Subtract"), m_paramStack};
  auto* subtractLayout = new QVBoxLayout{subtractPage};
  auto* subtractHint = new QLabel{
    tr("Select brush A, then click an overlapping brush B \u2014 or press Enter to carve "
       "all overlapping brushes."),
    subtractPage};
  subtractHint->setWordWrap(true);
  m_booleanSubtractKeepSourceCheck = new QCheckBox{tr("Keep Source Brush"), subtractPage};
  m_booleanSubtractKeepSourceCheck->setObjectName("booleanSubtractKeepSourceCheck");
  m_booleanSubtractKeepSourceCheck->setFocusPolicy(Qt::NoFocus);
  m_booleanSubtractApplyBtn = new QPushButton{tr("Apply (Enter)"), subtractPage};
  m_booleanSubtractApplyBtn->setObjectName("booleanSubtractApplyBtn");
  m_booleanSubtractApplyBtn->setFocusPolicy(Qt::NoFocus);
  m_booleanSubtractStatusLabel = new QLabel{subtractPage};
  m_booleanSubtractStatusLabel->setObjectName("booleanSubtractStatusLabel");
  m_booleanSubtractStatusLabel->setWordWrap(true);
  subtractLayout->addWidget(subtractHint);
  subtractLayout->addWidget(m_booleanSubtractKeepSourceCheck);
  subtractLayout->addWidget(m_booleanSubtractApplyBtn);
  subtractLayout->addWidget(m_booleanSubtractStatusLabel);
  subtractLayout->addStretch(1);
  m_paramStack->addWidget(subtractPage);

  connect(
    m_booleanSubtractKeepSourceCheck,
    &QCheckBox::toggled,
    this,
    [this](const bool checked) {
      m_toolBox.booleanSubtractTool().setKeepSource(checked);
      emit requestMapViewFocus();
    });
  connect(m_booleanSubtractApplyBtn, &QPushButton::clicked, this, [this]() {
    m_toolBox.booleanSubtractTool().applyToSelectionOrOverlapping();
    emit requestMapViewFocus();
  });

  // Page 8: Boolean Union
  auto* unionPage = new QGroupBox{tr("Boolean Union"), m_paramStack};
  auto* unionLayout = new QVBoxLayout{unionPage};
  auto* unionHint = new QLabel{
    tr("Select brush A, then click an overlapping brush B \u2014 or press Enter with 2+ "
       "selected brushes."),
    unionPage};
  unionHint->setWordWrap(true);
  m_booleanUnionConvexHullCheck = new QCheckBox{tr("Convex Hull Merge"), unionPage};
  m_booleanUnionConvexHullCheck->setObjectName("booleanUnionConvexHullCheck");
  m_booleanUnionConvexHullCheck->setFocusPolicy(Qt::NoFocus);
  m_booleanUnionApplyBtn = new QPushButton{tr("Apply (Enter)"), unionPage};
  m_booleanUnionApplyBtn->setObjectName("booleanUnionApplyBtn");
  m_booleanUnionApplyBtn->setFocusPolicy(Qt::NoFocus);
  m_booleanUnionStatusLabel = new QLabel{unionPage};
  m_booleanUnionStatusLabel->setObjectName("booleanUnionStatusLabel");
  m_booleanUnionStatusLabel->setWordWrap(true);
  unionLayout->addWidget(unionHint);
  unionLayout->addWidget(m_booleanUnionConvexHullCheck);
  unionLayout->addWidget(m_booleanUnionApplyBtn);
  unionLayout->addWidget(m_booleanUnionStatusLabel);
  unionLayout->addStretch(1);
  m_paramStack->addWidget(unionPage);

  connect(
    m_booleanUnionConvexHullCheck,
    &QCheckBox::toggled,
    this,
    [this](const bool checked) {
      m_toolBox.booleanUnionTool().setConvexHullUnion(checked);
      emit requestMapViewFocus();
    });
  connect(m_booleanUnionApplyBtn, &QPushButton::clicked, this, [this]() {
    m_toolBox.booleanUnionTool().applyToSelectionOrOverlapping();
    emit requestMapViewFocus();
  });

  // Page 9: Boolean Intersect
  auto* intersectPage = new QGroupBox{tr("Boolean Intersect"), m_paramStack};
  auto* intersectLayout = new QVBoxLayout{intersectPage};
  auto* intersectHint = new QLabel{
    tr("Select brush A, then click an overlapping brush B \u2014 or press Enter with 2+ "
       "selected brushes."),
    intersectPage};
  intersectHint->setWordWrap(true);
  m_booleanIntersectKeepSourceCheck =
    new QCheckBox{tr("Keep Source Brush"), intersectPage};
  m_booleanIntersectKeepSourceCheck->setObjectName("booleanIntersectKeepSourceCheck");
  m_booleanIntersectKeepSourceCheck->setFocusPolicy(Qt::NoFocus);
  m_booleanIntersectApplyBtn = new QPushButton{tr("Apply (Enter)"), intersectPage};
  m_booleanIntersectApplyBtn->setObjectName("booleanIntersectApplyBtn");
  m_booleanIntersectApplyBtn->setFocusPolicy(Qt::NoFocus);
  m_booleanIntersectStatusLabel = new QLabel{intersectPage};
  m_booleanIntersectStatusLabel->setObjectName("booleanIntersectStatusLabel");
  m_booleanIntersectStatusLabel->setWordWrap(true);
  intersectLayout->addWidget(intersectHint);
  intersectLayout->addWidget(m_booleanIntersectKeepSourceCheck);
  intersectLayout->addWidget(m_booleanIntersectApplyBtn);
  intersectLayout->addWidget(m_booleanIntersectStatusLabel);
  intersectLayout->addStretch(1);
  m_paramStack->addWidget(intersectPage);

  connect(
    m_booleanIntersectKeepSourceCheck,
    &QCheckBox::toggled,
    this,
    [this](const bool checked) {
      m_toolBox.booleanIntersectTool().setKeepSource(checked);
      emit requestMapViewFocus();
    });
  connect(m_booleanIntersectApplyBtn, &QPushButton::clicked, this, [this]() {
    m_toolBox.booleanIntersectTool().applyToSelectionOrOverlapping();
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
  m_notifierConnection += m_toolBox.dragDidEndNotifier.connect([this]() {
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
  m_notifierConnection += m_toolBox.clipTool().parametersDidChangeNotifier.connect(
    [this]() { requestSyncFromTools(); });
  m_notifierConnection += m_toolBox.clipTool().volumeDidChangeNotifier.connect(
    [this]() { requestSyncFromTools(); });
  m_notifierConnection += m_toolBox.booleanSubtractTool().parametersDidChangeNotifier.connect(
    [this]() { requestSyncFromTools(); });
  m_notifierConnection += m_toolBox.booleanUnionTool().parametersDidChangeNotifier.connect(
    [this]() { requestSyncFromTools(); });
  m_notifierConnection += m_toolBox.booleanIntersectTool().parametersDidChangeNotifier.connect(
    [this]() { requestSyncFromTools(); });
  m_notifierConnection += m_document.nodeVisibilityDidChangeNotifier.connect(
    [this](const std::vector<mdl::Node*>&) { requestSyncFromTools(); });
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
    m_toolButtons[5], m_toolBox.canToggleClipTool(), m_toolBox.clipToolActive());
  updateBtn(
    m_toolButtons[6],
    m_toolBox.canToggleBooleanSubtractTool(),
    m_toolBox.booleanSubtractToolActive());
  updateBtn(
    m_toolButtons[7],
    m_toolBox.canToggleBooleanUnionTool(),
    m_toolBox.booleanUnionToolActive());
  updateBtn(
    m_toolButtons[8],
    m_toolBox.canToggleBooleanIntersectTool(),
    m_toolBox.booleanIntersectToolActive());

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
  else if (m_toolBox.clipToolActive())
  {
    page = PageClip;
  }
  else if (m_toolBox.booleanSubtractToolActive())
  {
    page = PageBooleanSubtract;
  }
  else if (m_toolBox.booleanUnionToolActive())
  {
    page = PageBooleanUnion;
  }
  else if (m_toolBox.booleanIntersectToolActive())
  {
    page = PageBooleanIntersect;
  }
  m_paramStack->setCurrentIndex(page);

  {
    const QSignalBlocker b1{m_sweepStepsSpin};
    const QSignalBlocker b1e{m_sweepElbowSpin};
    const QSignalBlocker b2{m_sweepArcTurnAngleSpin};
    const QSignalBlocker b3{m_sweepPitchAngleSpin};
    const QSignalBlocker b4{m_sweepSnapCheck};
    const auto& sweep = m_toolBox.sweepTool();
    m_sweepStepsSpin->setValue(sweep.steps());
    m_sweepElbowSpin->setValue(sweep.elbowSegments());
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
    const QSignalBlocker b1{m_clipSnapCheck};
    const QSignalBlocker b2{m_trimWidthPresetCombo};
    const QSignalBlocker b3{m_trimWidthSpin};
    const QSignalBlocker b4{m_trimFullDepthCheck};
    const QSignalBlocker b5{m_trimDepthSpin};
    const auto& clip = m_toolBox.clipTool();

    const std::array<ClipTool::ClipSide, 3> sides{
      ClipTool::ClipSide::Front, ClipTool::ClipSide::Both, ClipTool::ClipSide::Back};
    for (size_t i = 0u; i < 3u; ++i)
    {
      const QSignalBlocker sb{m_clipSideButtons[i]};
      m_clipSideButtons[i]->setChecked(clip.clipSide() == sides[i]);
    }

    m_clipSnapCheck->setChecked(clip.snapToGrid());

    if (clip.hasVolume() && clip.volumeBounds())
    {
      const auto sz = clip.volumeBounds()->size();
      if (clip.volumeBrushes().size() > 1u)
      {
        m_clipStatusLabel->setText(
          tr("3D Volume (%1 parts): %2 x %3 x %4 u")
            .arg(static_cast<int>(clip.volumeBrushes().size()))
            .arg(QString::number(sz.x(), 'f', 0))
            .arg(QString::number(sz.y(), 'f', 0))
            .arg(QString::number(sz.z(), 'f', 0)));
      }
      else
      {
        m_clipStatusLabel->setText(
          tr("3D Volume: %1 x %2 x %3 u")
            .arg(QString::number(sz.x(), 'f', 0))
            .arg(QString::number(sz.y(), 'f', 0))
            .arg(QString::number(sz.z(), 'f', 0)));
      }
    }
    else if (clip.hasPolygon())
    {
      if (!clip.polygonError().empty())
      {
        m_clipStatusLabel->setText(
          tr("Polygon (%1 pts) \u2014 %2")
            .arg(static_cast<int>(clip.pointCount()))
            .arg(QString::fromStdString(clip.polygonError())));
      }
      else if (clip.polygonDecomposition())
      {
        const auto parts = clip.polygonDecomposition()->convexParts2D.size();
        m_clipStatusLabel->setText(
          parts > 1u
            ? tr("Polygon (%1 pts, %2 convex parts) \u2014 Enter to cut or Shift+Drag")
                .arg(static_cast<int>(clip.pointCount()))
                .arg(static_cast<int>(parts))
            : tr("Polygon (%1 pts, convex) \u2014 Enter to cut or Shift+Drag")
                .arg(static_cast<int>(clip.pointCount())));
      }
      else
      {
        m_clipStatusLabel->setText(
          tr("Polygon (%1 pts)").arg(static_cast<int>(clip.pointCount())));
      }
    }
    else if (clip.hasTrimFace())
    {
      m_clipStatusLabel->setText(tr("Auto-Trim face selected"));
    }
    else if (clip.canClip())
    {
      m_clipStatusLabel->setText(
        clip.hasPoints()
          ? tr("Clip plane (%1 pts) \u2014 Enter to clip or add 4th pt / click #1 for polygon")
              .arg(static_cast<int>(clip.pointCount()))
          : tr("Face clip plane \u2014 Enter to clip"));
    }
    else if (clip.hasPoints())
    {
      m_clipStatusLabel->setText(
        tr("Clip points (%1/3)").arg(static_cast<int>(clip.pointCount())));
    }
    else
    {
      m_clipStatusLabel->setText(
        tr("Idle \u2014 Click brush for clip/polygon points, Shift+Click face for Auto-Trim"));
    }

    const bool canApply =
      clip.canClip() || clip.canPerformPolygonSubtract() || clip.canPerformSubtract()
      || clip.canPerformAutoTrim();
    const bool hasActiveState =
      clip.hasPoints() || clip.hasPolygon() || clip.hasVolume() || clip.hasTrimFace()
      || clip.canClip();
    m_clipApplyBtn->setEnabled(canApply);
    m_clipClearBtn->setEnabled(hasActiveState);

    const double trimW = clip.trimWidth();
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

    m_trimFullDepthCheck->setChecked(clip.trimFullDepth());
    m_trimDepthSpin->setValue(clip.trimDepth());
    m_trimDepthSpin->setEnabled(!clip.trimFullDepth());
    m_autoTrimBtn->setEnabled(clip.canPerformAutoTrim());
  }

  const auto formatBooleanStatus = [](const BooleanTool& tool, const size_t minForEnter) {
    if (!tool.statusMessage().empty())
    {
      return QString::fromStdString(tool.statusMessage());
    }
    const size_t count = tool.selectedBrushCount();
    if (count == 0u)
    {
      return tr("0 brushes selected");
    }
    if (count < minForEnter)
    {
      return tr("%1 brush selected \u2014 click an overlapping brush or select %2+ for Enter")
        .arg(static_cast<int>(count))
        .arg(static_cast<int>(minForEnter));
    }
    return tr("%1 brush%2 selected \u2014 click overlapping brush or press Enter")
      .arg(static_cast<int>(count))
      .arg(count == 1u ? "" : "es");
  };

  {
    const QSignalBlocker b{m_booleanSubtractKeepSourceCheck};
    const auto& sub = m_toolBox.booleanSubtractTool();
    m_booleanSubtractKeepSourceCheck->setChecked(sub.keepSource());
    m_booleanSubtractApplyBtn->setEnabled(sub.canApplyToSelection());
    m_booleanSubtractStatusLabel->setText(formatBooleanStatus(sub, 1u));
  }

  {
    const QSignalBlocker b{m_booleanUnionConvexHullCheck};
    const auto& uni = m_toolBox.booleanUnionTool();
    m_booleanUnionConvexHullCheck->setChecked(uni.convexHullUnion());
    m_booleanUnionApplyBtn->setEnabled(uni.canApplyToSelection());
    m_booleanUnionStatusLabel->setText(formatBooleanStatus(uni, 2u));
  }

  {
    const QSignalBlocker b{m_booleanIntersectKeepSourceCheck};
    const auto& inter = m_toolBox.booleanIntersectTool();
    m_booleanIntersectKeepSourceCheck->setChecked(inter.keepSource());
    m_booleanIntersectApplyBtn->setEnabled(inter.canApplyToSelection());
    m_booleanIntersectStatusLabel->setText(formatBooleanStatus(inter, 2u));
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
  case ToolSlot::Clip:
    m_toolBox.toggleClipTool();
    break;
  case ToolSlot::Subtract:
    m_toolBox.toggleBooleanSubtractTool();
    break;
  case ToolSlot::Union:
    m_toolBox.toggleBooleanUnionTool();
    break;
  case ToolSlot::Intersect:
    m_toolBox.toggleBooleanIntersectTool();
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

void GeometryToolsDockWidget::showManually()
{
  m_openedManuallyByUser = true;
  show();
  raise();
}

void GeometryToolsDockWidget::showFromTool()
{
  if (!isVisible())
  {
    m_openedManuallyByUser = false;
  }
  show();
  raise();
}

void GeometryToolsDockWidget::hideFromTool()
{
  m_suppressCloseSignal = true;
  m_openedManuallyByUser = false;
  hide();
  m_suppressCloseSignal = false;
}

bool GeometryToolsDockWidget::openedManuallyByUser() const
{
  return m_openedManuallyByUser;
}

void GeometryToolsDockWidget::closeEvent(QCloseEvent* event)
{
  QDockWidget::closeEvent(event);
  if (!m_suppressCloseSignal)
  {
    m_openedManuallyByUser = false;
    emit closedByUser();
  }
}

} // namespace tb::ui
