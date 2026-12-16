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

#include "ui/BrushToolPalette.h"

#include <QAbstractSpinBox>
#include <QCheckBox>
#include <QCloseEvent>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QEvent>
#include <QFormLayout>
#include <QGridLayout>
#include <QGroupBox>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSize>
#include <QSpinBox>
#include <QStackedWidget>
#include <QString>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>

#include "base/PreferenceManager.h"
#include "mdl/ArchShapes.h"
#include "mdl/BrushBuilder.h"
#include "mdl/Map.h"
#include "mdl/Selection.h"
#include "prefs/Preferences.h"
#include "ui/AssembleBrushTool.h"
#include "ui/DrawShapeToolExtensionManager.h"
#include "ui/DrawShapeToolParameters.h"
#include "ui/ImageUtils.h"
#include "ui/MapDocument.h"
#include "ui/ViewConstants.h"

#include "kd/overload.h"

#include <algorithm>
#include <array>
#include <iterator>
#include <ranges>

namespace tb::ui
{
namespace
{

struct BrushShapeSpec
{
  std::optional<DrawShapeToolExtensionKind> kind;
  const char* label;
  const char* iconFile;
  const char* tooltip;
};

constexpr std::array<BrushShapeSpec, 9> BrushShapeSpecs{{
  {std::nullopt, "Freeform", "BrushTool.svg", "Click/drag to assemble convex brush vertices and extrude"},
  {DrawShapeToolExtensionKind::Cuboid, "Cuboid", "ShapeTool_Cuboid.svg", "Drag in 2D/3D to draw a rectangular brush"},
  {DrawShapeToolExtensionKind::Stairs, "Stairs", "ShapeTool_Stairs.svg", "Drag base footprint, move mouse for height, click or Enter to create 3D stairs"},
  {DrawShapeToolExtensionKind::Cylinder, "Cylinder", "ShapeTool_Cylinder.svg", "Drag in 2D/3D to draw a cylinder brush"},
  {DrawShapeToolExtensionKind::Cone, "Cone", "ShapeTool_Cone.svg", "Drag base footprint, move mouse for height, click or Enter to create a 3D cone"},
  {DrawShapeToolExtensionKind::Arch, "Arch", "ShapeTool_Arch.svg", "Drag base footprint, move mouse for height, click or Enter to create a 3D arch"},
  {DrawShapeToolExtensionKind::UvSphere, "UV Sphere", "ShapeTool_UVSphere.svg", "Drag base footprint, move mouse for height, click or Enter to create a 3D UV sphere"},
  {DrawShapeToolExtensionKind::IcoSphere, "Ico Sphere", "ShapeTool_IcoSphere.svg", "Drag base footprint, move mouse for height, click or Enter to create a 3D Ico sphere"},
  {DrawShapeToolExtensionKind::QuadSphere, "Quad Sphere", "ShapeTool_QuadSphere.svg", "Drag base footprint, move mouse for height, click or Enter to create a 3D flat-quad sphere"},
}};

size_t slotForKind(const std::optional<DrawShapeToolExtensionKind> kind)
{
  for (size_t i = 0u; i < BrushShapeSpecs.size(); ++i)
  {
    if (BrushShapeSpecs[i].kind == kind)
    {
      return i;
    }
  }
  return 0u;
}

int circleModeIndex(const mdl::CircleShape& shape)
{
  return std::visit(
    kdl::overload(
      [](const mdl::EdgeAlignedCircle&) { return 0; },
      [](const mdl::VertexAlignedCircle&) { return 1; },
      [](const mdl::ScalableCircle&) { return 2; }),
    shape);
}

int circleSidesValue(const mdl::CircleShape& shape)
{
  return std::visit(
    kdl::overload(
      [](const mdl::EdgeAlignedCircle& c) { return static_cast<int>(c.numSides); },
      [](const mdl::VertexAlignedCircle& c) { return static_cast<int>(c.numSides); },
      [](const mdl::ScalableCircle& c) {
        return static_cast<int>(12u << std::min<size_t>(c.precision, 3u));
      }),
    shape);
}

void applyCircleSides(DrawShapeToolParameters& params, const int sides)
{
  params.setCircleShape(std::visit(
    kdl::overload(
      [&](const mdl::EdgeAlignedCircle&) -> mdl::CircleShape {
        return mdl::EdgeAlignedCircle{static_cast<size_t>(std::max(3, sides))};
      },
      [&](const mdl::VertexAlignedCircle&) -> mdl::CircleShape {
        return mdl::VertexAlignedCircle{static_cast<size_t>(std::max(3, sides))};
      },
      [&](const mdl::ScalableCircle& s) -> mdl::CircleShape { return s; }),
    params.circleShape()));
}

void applyCircleMode(DrawShapeToolParameters& params, const int modeIndex)
{
  switch (modeIndex)
  {
  case 0:
    params.setCircleShape(
      mdl::convertCircleShape<mdl::EdgeAlignedCircle>(params.circleShape()));
    break;
  case 1:
    params.setCircleShape(
      mdl::convertCircleShape<mdl::VertexAlignedCircle>(params.circleShape()));
    break;
  default:
    params.setCircleShape(
      mdl::convertCircleShape<mdl::ScalableCircle>(params.circleShape()));
    break;
  }
}

QComboBox* createAxisCombo(QWidget* parent)
{
  auto* combo = new QComboBox{parent};
  combo->setFocusPolicy(Qt::NoFocus);
  combo->addItems({"X", "Y", "Z"});
  return combo;
}

QComboBox* createCircleModeCombo(QWidget* parent)
{
  auto* combo = new QComboBox{parent};
  combo->setFocusPolicy(Qt::NoFocus);
  combo->addItems({"Edge Aligned", "Vertex Aligned", "Scalable"});
  return combo;
}

using StairStyle = DrawShapeToolParameters::StairStyle;

constexpr auto StairStyles = std::array{
  StairStyle::HorizontalLayers,
  StairStyle::VerticalColumns,
  StairStyle::Floating,
  StairStyle::Spiral,
  StairStyle::Alien,
};

int stairStyleToIndex(const StairStyle style)
{
  const auto it = std::ranges::find(StairStyles, style);
  return it != StairStyles.end() ? static_cast<int>(it - StairStyles.begin()) : 0;
}

StairStyle indexToStairStyle(const int index)
{
  const auto clamped = static_cast<size_t>(std::max(index, 0));
  return StairStyles[std::min(clamped, StairStyles.size() - 1u)];
}

using SpiralStepShape = DrawShapeToolParameters::SpiralStepShape;

constexpr auto SpiralStepShapes = std::array{
  SpiralStepShape::BoxWedges,
  SpiralStepShape::CircleWedges,
  SpiralStepShape::RotatedBlocks,
};

int spiralStepShapeToIndex(const SpiralStepShape shape)
{
  const auto it = std::ranges::find(SpiralStepShapes, shape);
  return it != SpiralStepShapes.end()
           ? static_cast<int>(it - SpiralStepShapes.begin())
           : 0;
}

SpiralStepShape indexToSpiralStepShape(const int index)
{
  const auto clamped = static_cast<size_t>(std::max(index, 0));
  return SpiralStepShapes[std::min(clamped, SpiralStepShapes.size() - 1u)];
}

QString archShapeName(const mdl::ArchShape shape)
{
  switch (shape)
  {
  case mdl::ArchShape::Round:
    return QObject::tr("Round");
  case mdl::ArchShape::Horseshoe:
    return QObject::tr("Horseshoe");
  case mdl::ArchShape::PointedHorseshoe:
    return QObject::tr("Pointed horseshoe");
  case mdl::ArchShape::Multifoil:
    return QObject::tr("Multifoil");
  case mdl::ArchShape::Pointed:
    return QObject::tr("Pointed");
  case mdl::ArchShape::Ogee:
    return QObject::tr("Ogee");
  case mdl::ArchShape::Tudor:
    return QObject::tr("Tudor (four-centred)");
  case mdl::ArchShape::Trefoil:
    return QObject::tr("Trefoil");
  case mdl::ArchShape::Onion:
    return QObject::tr("Onion (ogee)");
  case mdl::ArchShape::Cusped:
    return QObject::tr("Cusped (scalloped)");
  case mdl::ArchShape::MoonGate:
    return QObject::tr("Moon gate");
  case mdl::ArchShape::FlaredLintel:
    return QObject::tr("Flared lintel");
  }
  return {};
}

int addLabeledRow(
  QFormLayout& form,
  QWidget* parent,
  const QString& labelText,
  QWidget* field,
  const QString& toolTip)
{
  auto* label = new QLabel{labelText, parent};
  label->setToolTip(toolTip);
  field->setToolTip(toolTip);
  form.addRow(label, field);
  return form.rowCount() - 1;
}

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
        m_spinBox.clearFocus();
        m_returnFocus();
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

} // namespace

BrushToolPalette::BrushToolPalette(
  MapDocument& document, AssembleBrushTool& tool, QWidget* parent)
  : QWidget{parent}
  , m_document{document}
  , m_tool{tool}
{
  setMinimumWidth(250);
  createGui();
  connectObservers();
  syncFromTool();
}

QToolButton* BrushToolPalette::shapeButton(
  const std::optional<DrawShapeToolExtensionKind> kind) const
{
  return m_shapeButtons[slotForKind(kind)];
}

QPushButton* BrushToolPalette::applyButton() const
{
  return m_applyButton;
}

int BrushToolPalette::currentPageIndex() const
{
  return m_paramStack ? m_paramStack->currentIndex() : 0;
}

void BrushToolPalette::createGui()
{
  auto* rootLayout = new QVBoxLayout{};
  rootLayout->setContentsMargins(
    LayoutConstants::NarrowHMargin,
    LayoutConstants::NarrowVMargin,
    LayoutConstants::NarrowHMargin,
    LayoutConstants::NarrowVMargin);
  rootLayout->setSpacing(LayoutConstants::NarrowVMargin);

  auto* shapesGroup = new QGroupBox{tr("Brush Shape"), this};
  auto* shapeGrid = new QGridLayout{shapesGroup};
  shapeGrid->setContentsMargins(4, 4, 4, 4);
  shapeGrid->setSpacing(4);

  for (size_t i = 0u; i < BrushShapeSpecs.size(); ++i)
  {
    const auto& spec = BrushShapeSpecs[i];
    auto* btn = new QToolButton{shapesGroup};
    btn->setText(tr(spec.label));
    btn->setToolTip(tr(spec.tooltip));
    btn->setIcon(loadSVGIcon(spec.iconFile));
    btn->setIconSize(QSize{20, 20});
    btn->setToolButtonStyle(Qt::ToolButtonTextUnderIcon);
    btn->setCheckable(true);
    btn->setAutoRaise(true);
    btn->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    btn->setFocusPolicy(Qt::NoFocus);

    connect(btn, &QToolButton::clicked, this, [this, kind = spec.kind]() {
      m_tool.setShapeKind(kind);
      emit requestMapViewFocus();
    });

    shapeGrid->addWidget(btn, static_cast<int>(i / 3u), static_cast<int>(i % 3u));
    m_shapeButtons[i] = btn;
  }

  m_paramStack = new QStackedWidget{this};

  // Page 0: Freeform
  {
    auto* page = new QGroupBox{tr("Freeform Brush"), m_paramStack};
    auto* form = new QFormLayout{page};
    auto* hint = new QLabel{
      tr("Click/drag to draw 2D shape; Shift+Drag to extrude brush immediately; Ctrl+Z "
         "undoes vertices."),
      page};
    hint->setWordWrap(true);
    form->addRow(hint);
    m_paramStack->addWidget(page);
  }

  // Page 1: Cuboid
  {
    auto* page = new QGroupBox{tr("Cuboid Parameters"), m_paramStack};
    auto* form = new QFormLayout{page};
    auto* hint = new QLabel{
      tr("Drag in 2D/3D to draw cuboid (Shift: square/cube, Alt: height in 3D)."), page};
    hint->setWordWrap(true);
    form->addRow(hint);
    m_paramStack->addWidget(page);
  }

  // Page 2: Stairs
  {
    auto* page = new QGroupBox{tr("Stairs Parameters"), m_paramStack};
    auto* form = new QFormLayout{page};
    m_stairForm = form;
    m_stairStepHeightSpin = new QDoubleSpinBox{page};
    m_stairStepHeightSpin->setRange(1.0, 1024.0);
    m_stairStepHeightSpin->setDecimals(0);
    m_stairDirCombo = new QComboBox{page};
    m_stairDirCombo->setFocusPolicy(Qt::NoFocus);
    m_stairDirCombo->addItems({"+X", "-X", "+Y", "-Y"});
    m_stairStyleCombo = new QComboBox{page};
    m_stairStyleCombo->setObjectName("stairStyleComboBox");
    m_stairStyleCombo->setFocusPolicy(Qt::NoFocus);
    m_stairStyleCombo->addItems(
      {tr("Horizontal Layers"),
       tr("Vertical Columns"),
       tr("Floating"),
       tr("Spiral"),
       tr("Alien")});
    form->addRow(tr("Step Height"), m_stairStepHeightSpin);
    form->addRow(tr("Direction"), m_stairDirCombo);
    form->addRow(tr("Style"), m_stairStyleCombo);

    m_stairThicknessSpin = new QDoubleSpinBox{page};
    m_stairThicknessSpin->setObjectName("stairThickness");
    m_stairThicknessSpin->setRange(1.0, 1024.0);
    m_stairThicknessSpin->setDecimals(0);
    m_stairThicknessRow = addLabeledRow(
      *form,
      page,
      tr("Thickness"),
      m_stairThicknessSpin,
      tr("Height of each floating step; nothing is built under or behind it"));

    m_spiralTurnSpin = new QDoubleSpinBox{page};
    m_spiralTurnSpin->setObjectName("spiralTurn");
    m_spiralTurnSpin->setRange(1.0, 3600.0);
    m_spiralTurnSpin->setDecimals(0);
    m_spiralTurnRow = addLabeledRow(
      *form,
      page,
      tr("Turn (degrees)"),
      m_spiralTurnSpin,
      tr("How far the whole flight turns round the middle of the box; more than 360 "
         "makes more than one turn"));

    m_spiralTurnDirCombo = new QComboBox{page};
    m_spiralTurnDirCombo->setObjectName("spiralTurnDirection");
    m_spiralTurnDirCombo->setFocusPolicy(Qt::NoFocus);
    m_spiralTurnDirCombo->addItems({tr("Counter-clockwise"), tr("Clockwise")});
    m_spiralTurnDirRow = addLabeledRow(
      *form,
      page,
      tr("Turning"),
      m_spiralTurnDirCombo,
      tr("Which way the flight turns going up, seen from above"));

    m_spiralStepShapeCombo = new QComboBox{page};
    m_spiralStepShapeCombo->setObjectName("spiralStepShape");
    m_spiralStepShapeCombo->setFocusPolicy(Qt::NoFocus);
    m_spiralStepShapeCombo->addItems(
      {tr("Wedges to the box"), tr("Wedges on a circle"), tr("Rotated blocks")});
    m_spiralStepShapeRow = addLabeledRow(
      *form,
      page,
      tr("Step shape"),
      m_spiralStepShapeCombo,
      tr("Wedges to the box: pie slices out to the sides of the box. Wedges on a circle: "
         "pie slices that end on the circle inside the box. Rotated blocks: rectangular "
         "blocks fanned round the middle; they overlap near the middle"));

    m_spiralInnerRadiusSpin = new QDoubleSpinBox{page};
    m_spiralInnerRadiusSpin->setObjectName("spiralInnerRadius");
    m_spiralInnerRadiusSpin->setRange(0.0, 4096.0);
    m_spiralInnerRadiusSpin->setDecimals(0);
    m_spiralInnerRadiusRow = addLabeledRow(
      *form,
      page,
      tr("Inner radius"),
      m_spiralInnerRadiusSpin,
      tr("Distance from the middle at which the steps begin; 0 makes them meet in the "
         "middle"));

    m_alienDepthSpin = new QDoubleSpinBox{page};
    m_alienDepthSpin->setObjectName("alienDepth");
    m_alienDepthSpin->setRange(0.0, 100.0);
    m_alienDepthSpin->setDecimals(0);
    m_alienDepthSpin->setSuffix("%");
    m_alienDepthRow = addLabeledRow(
      *form,
      page,
      tr("Curve depth"),
      m_alienDepthSpin,
      tr("How deep the C of each step is, as a share of the length of the box; the tips "
         "point the way the box was dragged"));

    m_alienSegmentsSpin = new QSpinBox{page};
    m_alienSegmentsSpin->setObjectName("alienSegments");
    m_alienSegmentsSpin->setRange(2, 16);
    m_alienSegmentsRow = addLabeledRow(
      *form,
      page,
      tr("Curve pieces"),
      m_alienSegmentsSpin,
      tr("How many straight pieces the C of each step is made of"));

    m_paramStack->addWidget(page);

    connect(
      m_stairStepHeightSpin,
      QOverload<double>::of(&QDoubleSpinBox::valueChanged),
      this,
      [this](const double val) {
        m_tool.extensionManager().parameters().setStepHeight(val);
      });
    new SpinBoxFocusReturnFilter{
      *m_stairStepHeightSpin, [this]() { emit requestMapViewFocus(); }};
    connect(
      m_stairDirCombo,
      QOverload<int>::of(&QComboBox::currentIndexChanged),
      this,
      [this](const int idx) {
        static constexpr auto dirs = std::array{
          DrawShapeToolParameters::StairDirection::PosX,
          DrawShapeToolParameters::StairDirection::NegX,
          DrawShapeToolParameters::StairDirection::PosY,
          DrawShapeToolParameters::StairDirection::NegY};
        m_tool.extensionManager().parameters().setStairDirection(
          dirs[std::clamp(static_cast<size_t>(std::max(idx, 0)), size_t{0}, dirs.size() - 1u)]);
        emit requestMapViewFocus();
      });
    connect(
      m_stairStyleCombo,
      QOverload<int>::of(&QComboBox::currentIndexChanged),
      this,
      [this](const int idx) {
        m_tool.extensionManager().parameters().setStairStyle(indexToStairStyle(idx));
        emit requestMapViewFocus();
      });
    connect(
      m_stairThicknessSpin,
      QOverload<double>::of(&QDoubleSpinBox::valueChanged),
      this,
      [this](const double val) {
        m_tool.extensionManager().parameters().setStairThickness(val);
      });
    new SpinBoxFocusReturnFilter{
      *m_stairThicknessSpin, [this]() { emit requestMapViewFocus(); }};
    connect(
      m_spiralTurnSpin,
      QOverload<double>::of(&QDoubleSpinBox::valueChanged),
      this,
      [this](const double val) {
        m_tool.extensionManager().parameters().setSpiralTurn(val);
      });
    new SpinBoxFocusReturnFilter{
      *m_spiralTurnSpin, [this]() { emit requestMapViewFocus(); }};
    connect(
      m_spiralTurnDirCombo,
      QOverload<int>::of(&QComboBox::currentIndexChanged),
      this,
      [this](const int idx) {
        m_tool.extensionManager().parameters().setSpiralClockwise(idx == 1);
        emit requestMapViewFocus();
      });
    connect(
      m_spiralStepShapeCombo,
      QOverload<int>::of(&QComboBox::currentIndexChanged),
      this,
      [this](const int idx) {
        m_tool.extensionManager().parameters().setSpiralStepShape(
          indexToSpiralStepShape(idx));
        emit requestMapViewFocus();
      });
    connect(
      m_spiralInnerRadiusSpin,
      QOverload<double>::of(&QDoubleSpinBox::valueChanged),
      this,
      [this](const double val) {
        m_tool.extensionManager().parameters().setSpiralInnerRadius(val);
      });
    new SpinBoxFocusReturnFilter{
      *m_spiralInnerRadiusSpin, [this]() { emit requestMapViewFocus(); }};
    connect(
      m_alienDepthSpin,
      QOverload<double>::of(&QDoubleSpinBox::valueChanged),
      this,
      [this](const double val) {
        m_tool.extensionManager().parameters().setAlienDepth(val);
      });
    new SpinBoxFocusReturnFilter{
      *m_alienDepthSpin, [this]() { emit requestMapViewFocus(); }};
    connect(
      m_alienSegmentsSpin,
      QOverload<int>::of(&QSpinBox::valueChanged),
      this,
      [this](const int val) {
        m_tool.extensionManager().parameters().setAlienSegments(
          static_cast<size_t>(std::max(val, 0)));
      });
    new SpinBoxFocusReturnFilter{
      *m_alienSegmentsSpin, [this]() { emit requestMapViewFocus(); }};
  }

  // Page 3: Cylinder
  {
    auto* page = new QGroupBox{tr("Cylinder Parameters"), m_paramStack};
    auto* form = new QFormLayout{page};
    m_cylAxisCombo = createAxisCombo(page);
    m_cylSidesSpin = new QSpinBox{page};
    m_cylSidesSpin->setRange(3, 96);
    m_cylCircleModeCombo = createCircleModeCombo(page);
    m_cylHollowCheck = new QCheckBox{tr("Hollow"), page};
    m_cylHollowCheck->setFocusPolicy(Qt::NoFocus);
    m_cylThicknessSpin = new QDoubleSpinBox{page};
    m_cylThicknessSpin->setRange(1.0, 128.0);
    m_cylThicknessSpin->setDecimals(1);
    form->addRow(tr("Axis"), m_cylAxisCombo);
    form->addRow(tr("Sides"), m_cylSidesSpin);
    form->addRow(tr("Alignment"), m_cylCircleModeCombo);
    form->addRow(m_cylHollowCheck);
    form->addRow(tr("Thickness"), m_cylThicknessSpin);
    m_paramStack->addWidget(page);

    connect(
      m_cylAxisCombo,
      QOverload<int>::of(&QComboBox::currentIndexChanged),
      this,
      [this](const int idx) {
        m_tool.extensionManager().parameters().setAxis(static_cast<vm::axis::type>(idx));
        emit requestMapViewFocus();
      });
    connect(
      m_cylSidesSpin,
      QOverload<int>::of(&QSpinBox::valueChanged),
      this,
      [this](const int val) {
        applyCircleSides(m_tool.extensionManager().parameters(), val);
      });
    new SpinBoxFocusReturnFilter{*m_cylSidesSpin, [this]() { emit requestMapViewFocus(); }};
    connect(
      m_cylCircleModeCombo,
      QOverload<int>::of(&QComboBox::currentIndexChanged),
      this,
      [this](const int idx) {
        applyCircleMode(m_tool.extensionManager().parameters(), idx);
        emit requestMapViewFocus();
      });
    connect(m_cylHollowCheck, &QCheckBox::toggled, this, [this](const bool checked) {
      m_tool.extensionManager().parameters().setHollow(checked);
      emit requestMapViewFocus();
    });
    connect(
      m_cylThicknessSpin,
      QOverload<double>::of(&QDoubleSpinBox::valueChanged),
      this,
      [this](const double val) {
        m_tool.extensionManager().parameters().setThickness(val);
      });
    new SpinBoxFocusReturnFilter{
      *m_cylThicknessSpin, [this]() { emit requestMapViewFocus(); }};
  }

  // Page 4: Cone
  {
    auto* page = new QGroupBox{tr("Cone Parameters"), m_paramStack};
    auto* form = new QFormLayout{page};
    m_coneAxisCombo = createAxisCombo(page);
    m_coneSidesSpin = new QSpinBox{page};
    m_coneSidesSpin->setRange(3, 96);
    m_coneCircleModeCombo = createCircleModeCombo(page);
    form->addRow(tr("Axis"), m_coneAxisCombo);
    form->addRow(tr("Sides"), m_coneSidesSpin);
    form->addRow(tr("Alignment"), m_coneCircleModeCombo);
    m_paramStack->addWidget(page);

    connect(
      m_coneAxisCombo,
      QOverload<int>::of(&QComboBox::currentIndexChanged),
      this,
      [this](const int idx) {
        m_tool.extensionManager().parameters().setAxis(static_cast<vm::axis::type>(idx));
        emit requestMapViewFocus();
      });
    connect(
      m_coneSidesSpin,
      QOverload<int>::of(&QSpinBox::valueChanged),
      this,
      [this](const int val) {
        applyCircleSides(m_tool.extensionManager().parameters(), val);
      });
    new SpinBoxFocusReturnFilter{*m_coneSidesSpin, [this]() { emit requestMapViewFocus(); }};
    connect(
      m_coneCircleModeCombo,
      QOverload<int>::of(&QComboBox::currentIndexChanged),
      this,
      [this](const int idx) {
        applyCircleMode(m_tool.extensionManager().parameters(), idx);
        emit requestMapViewFocus();
      });
  }

  // Page 5: Arch
  {
    using mdl::ArchShape;

    auto* page = new QGroupBox{tr("Arch Parameters"), m_paramStack};
    auto* form = new QFormLayout{page};
    m_archForm = form;
    m_archAxisCombo = createAxisCombo(page);
    m_archSidesSpin = new QSpinBox{page};
    m_archSidesSpin->setRange(3, 96);
    m_archCircleModeCombo = createCircleModeCombo(page);
    m_archStyleCombo = new QComboBox{page};
    m_archStyleCombo->setObjectName("archStyleComboBox");
    m_archStyleCombo->setFocusPolicy(Qt::NoFocus);
    m_archStyleCombo->addItems({tr("Round"), tr("Arabic"), tr("Gothic"), tr("Oriental")});
    m_archShapeCombo = new QComboBox{page};
    m_archShapeCombo->setObjectName("archShapeComboBox");
    m_archShapeCombo->setFocusPolicy(Qt::NoFocus);
    m_archThicknessSpin = new QDoubleSpinBox{page};
    m_archThicknessSpin->setRange(1.0, 1024.0);
    m_archThicknessSpin->setDecimals(1);
    m_archSpandrelCheck = new QCheckBox{tr("Spandrel"), page};
    m_archSpandrelCheck->setFocusPolicy(Qt::NoFocus);
    form->addRow(tr("Axis"), m_archAxisCombo);
    form->addRow(tr("Sides"), m_archSidesSpin);
    form->addRow(tr("Alignment"), m_archCircleModeCombo);
    addLabeledRow(
      *form,
      page,
      tr("Style"),
      m_archStyleCombo,
      tr("The style of the arch; Round is the plain arch"));
    m_archShapeRow = addLabeledRow(
      *form,
      page,
      tr("Shape"),
      m_archShapeCombo,
      tr("The shape of the arch in its style"));

    const auto degree = QString{QChar{0x00B0}};
    const auto addDouble = [&](
                             const QString& label,
                             const QString& toolTip,
                             const QString& name,
                             const double min,
                             const double max,
                             const double step,
                             const int decimals,
                             const QString& suffix,
                             double mdl::ArchProfile::* member,
                             std::vector<ArchShape> shapes) {
      auto* spin = new QDoubleSpinBox{page};
      spin->setObjectName(name);
      spin->setRange(min, max);
      spin->setSingleStep(step);
      spin->setDecimals(decimals);
      spin->setSuffix(suffix);
      const int row = addLabeledRow(*form, page, label, spin, toolTip);
      connect(
        spin,
        QOverload<double>::of(&QDoubleSpinBox::valueChanged),
        this,
        [this, member](const double val) {
          auto& params = m_tool.extensionManager().parameters();
          auto profile = params.archProfile();
          profile.*member = val;
          params.setArchProfile(profile);
        });
      new SpinBoxFocusReturnFilter{*spin, [this]() { emit requestMapViewFocus(); }};
      m_archDoubleOptions.push_back({member, std::move(shapes), spin, row});
    };

    const auto addCount = [&](
                            const QString& label,
                            const QString& toolTip,
                            const QString& name,
                            const int min,
                            const int max,
                            size_t mdl::ArchProfile::* member,
                            std::vector<ArchShape> shapes) {
      auto* spin = new QSpinBox{page};
      spin->setObjectName(name);
      spin->setRange(min, max);
      const int row = addLabeledRow(*form, page, label, spin, toolTip);
      connect(
        spin,
        QOverload<int>::of(&QSpinBox::valueChanged),
        this,
        [this, member](const int val) {
          auto& params = m_tool.extensionManager().parameters();
          auto profile = params.archProfile();
          profile.*member = static_cast<size_t>(std::max(val, 0));
          params.setArchProfile(profile);
        });
      new SpinBoxFocusReturnFilter{*spin, [this]() { emit requestMapViewFocus(); }};
      m_archCountOptions.push_back({member, std::move(shapes), spin, row});
    };

    addDouble(
      tr("Closing"),
      tr("How far the curve continues below its widest point, closing in towards the "
         "feet; 0%1 is a half circle")
        .arg(degree),
      "archClosing",
      0.0,
      60.0,
      1.0,
      0,
      degree,
      &mdl::ArchProfile::closing,
      {ArchShape::Horseshoe, ArchShape::PointedHorseshoe});
    addDouble(
      tr("Sharpness"),
      tr("The radius of each side's arc as a share of the span: 0.5 is round, below 1 a "
         "low drop arch, 1 equilateral, above 1 a tall lancet"),
      "archSharpness",
      0.50,
      4.0,
      0.05,
      2,
      QString{},
      &mdl::ArchProfile::sharpness,
      {ArchShape::Pointed, ArchShape::PointedHorseshoe});
    addCount(
      tr("Lobes"),
      tr("The number of lobes cut into the inside of the arch"),
      "archLobes",
      3,
      15,
      &mdl::ArchProfile::lobes,
      {ArchShape::Multifoil});
    addDouble(
      tr("Bulge"),
      tr("How far the lower curve turns before the reverse curve begins: 90%1 gives "
         "a full rounded shoulder, less a slimmer, straighter arch")
        .arg(degree),
      "archOgeeBulge",
      20.0,
      90.0,
      1.0,
      0,
      degree,
      &mdl::ArchProfile::ogeeBulge,
      {ArchShape::Ogee});
    addDouble(
      tr("Bulge"),
      tr("How far the sides swell out beyond the feet, as the angle the curve continues "
         "below its widest point"),
      "archOnionBulge",
      0.0,
      60.0,
      1.0,
      0,
      degree,
      &mdl::ArchProfile::onionBulge,
      {ArchShape::Onion});
    addDouble(
      tr("Tip height"),
      tr("The share of the arch's height taken by the reverse curves that form the tip"),
      "archTipHeight",
      10.0,
      90.0,
      1.0,
      0,
      tr("%"),
      &mdl::ArchProfile::tipHeight,
      {ArchShape::Ogee, ArchShape::Onion});
    addDouble(
      tr("Flatness"),
      tr("How flat the middle of the arch is: at 0% the halves meet almost smoothly, at "
         "100% the middle is nearly straight"),
      "archFlatness",
      0.0,
      100.0,
      1.0,
      0,
      tr("%"),
      &mdl::ArchProfile::tudorFlatness,
      {ArchShape::Tudor});
    addDouble(
      tr("Lobe size"),
      tr("How round the three lobes are: at 100% each is a half circle with sharp cusps "
         "between them, less gives shallower lobes"),
      "archLobeSize",
      10.0,
      100.0,
      1.0,
      0,
      tr("%"),
      &mdl::ArchProfile::lobeSize,
      {ArchShape::Trefoil});
    addCount(
      tr("Cusps"),
      tr("The number of cusps (points) along the inside of the arch; there is one more "
         "lobe than cusps"),
      "archCusps",
      2,
      24,
      &mdl::ArchProfile::cusps,
      {ArchShape::Cusped});
    addDouble(
      tr("Cusp depth"),
      tr("How far the cusps reach into the opening: at 100% each lobe is a half circle"),
      "archCuspDepth",
      10.0,
      100.0,
      1.0,
      0,
      tr("%"),
      &mdl::ArchProfile::cuspDepth,
      {ArchShape::Cusped});
    addDouble(
      tr("Sill height"),
      tr("How far up the bottom of the round opening is cut off flat, in units (at most "
         "80% of the opening's half height)"),
      "archSillHeight",
      0.0,
      1024.0,
      1.0,
      2,
      QString{},
      &mdl::ArchProfile::sillHeight,
      {ArchShape::MoonGate});
    addDouble(
      tr("Beam depth"),
      tr("The height of the beam, in units"),
      "archBeamDepth",
      1.0,
      1024.0,
      1.0,
      2,
      QString{},
      &mdl::ArchProfile::beamDepth,
      {ArchShape::FlaredLintel});
    addDouble(
      tr("Flare height"),
      tr("How far the ends of the beam sweep up above its middle, in units"),
      "archFlareHeight",
      0.0,
      1024.0,
      1.0,
      2,
      QString{},
      &mdl::ArchProfile::flareHeight,
      {ArchShape::FlaredLintel});
    addDouble(
      tr("Flare length"),
      tr("How far in from each end of the beam the upward sweep begins, in units"),
      "archFlareLength",
      1.0,
      1024.0,
      1.0,
      2,
      QString{},
      &mdl::ArchProfile::flareLength,
      {ArchShape::FlaredLintel});

    form->addRow(tr("Thickness"), m_archThicknessSpin);
    m_archThicknessRow = form->rowCount() - 1;
    form->addRow(m_archSpandrelCheck);
    m_archSpandrelRow = form->rowCount() - 1;
    m_paramStack->addWidget(page);

    connect(
      m_archAxisCombo,
      QOverload<int>::of(&QComboBox::currentIndexChanged),
      this,
      [this](const int idx) {
        m_tool.extensionManager().parameters().setAxis(static_cast<vm::axis::type>(idx));
        emit requestMapViewFocus();
      });
    connect(
      m_archSidesSpin,
      QOverload<int>::of(&QSpinBox::valueChanged),
      this,
      [this](const int val) {
        applyCircleSides(m_tool.extensionManager().parameters(), val);
      });
    new SpinBoxFocusReturnFilter{*m_archSidesSpin, [this]() { emit requestMapViewFocus(); }};
    connect(
      m_archCircleModeCombo,
      QOverload<int>::of(&QComboBox::currentIndexChanged),
      this,
      [this](const int idx) {
        applyCircleMode(m_tool.extensionManager().parameters(), idx);
        emit requestMapViewFocus();
      });
    connect(
      m_archStyleCombo,
      QOverload<int>::of(&QComboBox::currentIndexChanged),
      this,
      [this](const int idx) {
        const auto selectedStyle = static_cast<mdl::ArchStyle>(std::clamp(idx, 0, 3));
        auto& params = m_tool.extensionManager().parameters();
        auto profile = params.archProfile();
        if (mdl::archStyle(profile.shape) != selectedStyle)
        {
          profile.shape = mdl::archShapes(selectedStyle).front();
          params.setArchProfile(profile);
        }
        emit requestMapViewFocus();
      });
    connect(
      m_archShapeCombo,
      QOverload<int>::of(&QComboBox::currentIndexChanged),
      this,
      [this](const int idx) {
        auto& params = m_tool.extensionManager().parameters();
        auto profile = params.archProfile();
        const auto& shapes = mdl::archShapes(mdl::archStyle(profile.shape));
        if (idx >= 0 && static_cast<size_t>(idx) < shapes.size())
        {
          profile.shape = shapes[static_cast<size_t>(idx)];
          params.setArchProfile(profile);
        }
        emit requestMapViewFocus();
      });
    connect(
      m_archThicknessSpin,
      QOverload<double>::of(&QDoubleSpinBox::valueChanged),
      this,
      [this](const double val) {
        m_tool.extensionManager().parameters().setThickness(val);
      });
    new SpinBoxFocusReturnFilter{
      *m_archThicknessSpin, [this]() { emit requestMapViewFocus(); }};
    connect(m_archSpandrelCheck, &QCheckBox::toggled, this, [this](const bool checked) {
      m_tool.extensionManager().parameters().setCreateSpandrel(checked);
      emit requestMapViewFocus();
    });
  }

  // Page 6: UV Sphere
  {
    auto* page = new QGroupBox{tr("UV Sphere Parameters"), m_paramStack};
    auto* form = new QFormLayout{page};
    m_uvSphereAxisCombo = createAxisCombo(page);
    m_uvSphereSidesSpin = new QSpinBox{page};
    m_uvSphereSidesSpin->setRange(3, 96);
    m_uvSphereCircleModeCombo = createCircleModeCombo(page);
    m_uvSphereRingsSpin = new QSpinBox{page};
    m_uvSphereRingsSpin->setRange(1, 256);
    form->addRow(tr("Axis"), m_uvSphereAxisCombo);
    form->addRow(tr("Sides"), m_uvSphereSidesSpin);
    form->addRow(tr("Alignment"), m_uvSphereCircleModeCombo);
    form->addRow(tr("Rings"), m_uvSphereRingsSpin);
    m_paramStack->addWidget(page);

    connect(
      m_uvSphereAxisCombo,
      QOverload<int>::of(&QComboBox::currentIndexChanged),
      this,
      [this](const int idx) {
        m_tool.extensionManager().parameters().setAxis(static_cast<vm::axis::type>(idx));
        emit requestMapViewFocus();
      });
    connect(
      m_uvSphereSidesSpin,
      QOverload<int>::of(&QSpinBox::valueChanged),
      this,
      [this](const int val) {
        applyCircleSides(m_tool.extensionManager().parameters(), val);
      });
    new SpinBoxFocusReturnFilter{
      *m_uvSphereSidesSpin, [this]() { emit requestMapViewFocus(); }};
    connect(
      m_uvSphereCircleModeCombo,
      QOverload<int>::of(&QComboBox::currentIndexChanged),
      this,
      [this](const int idx) {
        applyCircleMode(m_tool.extensionManager().parameters(), idx);
        emit requestMapViewFocus();
      });
    connect(
      m_uvSphereRingsSpin,
      QOverload<int>::of(&QSpinBox::valueChanged),
      this,
      [this](const int val) {
        m_tool.extensionManager().parameters().setNumRings(static_cast<size_t>(val));
      });
    new SpinBoxFocusReturnFilter{
      *m_uvSphereRingsSpin, [this]() { emit requestMapViewFocus(); }};
  }

  // Page 7: Ico Sphere
  {
    auto* page = new QGroupBox{tr("Ico Sphere Parameters"), m_paramStack};
    auto* form = new QFormLayout{page};
    m_icoAccuracySpin = new QSpinBox{page};
    m_icoAccuracySpin->setRange(1, 4);
    form->addRow(tr("Accuracy"), m_icoAccuracySpin);
    m_paramStack->addWidget(page);

    connect(
      m_icoAccuracySpin,
      QOverload<int>::of(&QSpinBox::valueChanged),
      this,
      [this](const int val) {
        m_tool.extensionManager().parameters().setAccuracy(static_cast<size_t>(val));
      });
    new SpinBoxFocusReturnFilter{
      *m_icoAccuracySpin, [this]() { emit requestMapViewFocus(); }};
  }

  // Page 8: Quad Sphere
  {
    auto* page = new QGroupBox{tr("Quad Sphere Parameters"), m_paramStack};
    auto* form = new QFormLayout{page};
    m_quadSphereSubdivisionsSpin = new QSpinBox{page};
    m_quadSphereSubdivisionsSpin->setRange(1, 6);
    auto* hint = new QLabel{
      tr("Draws flat quad faces (2 = 24 quads, 3 = 54 quads) with no pole pinching."),
      page};
    hint->setWordWrap(true);
    form->addRow(tr("Subdivisions"), m_quadSphereSubdivisionsSpin);
    form->addRow(hint);
    m_paramStack->addWidget(page);

    connect(
      m_quadSphereSubdivisionsSpin,
      QOverload<int>::of(&QSpinBox::valueChanged),
      this,
      [this](const int val) {
        m_tool.extensionManager().parameters().setQuadSphereSubdivisions(
          static_cast<size_t>(val));
      });
    new SpinBoxFocusReturnFilter{
      *m_quadSphereSubdivisionsSpin, [this]() { emit requestMapViewFocus(); }};
  }

  m_groupCheck = new QCheckBox{tr("Group Multi-Brush Shapes"), this};
  m_groupCheck->setFocusPolicy(Qt::NoFocus);
  m_groupCheck->setToolTip(
    tr("Group created brushes when a primitive consists of multiple brushes"));
  connect(m_groupCheck, &QCheckBox::toggled, this, [this](const bool checked) {
    setPref(Preferences::GroupBrushesCreatedByShapeTool, checked);
    emit requestMapViewFocus();
  });

  m_applyButton = new QPushButton{tr("Apply to Selection"), this};
  m_applyButton->setFocusPolicy(Qt::NoFocus);
  connect(m_applyButton, &QPushButton::clicked, this, [this]() {
    m_tool.applyShapeToSelection();
    emit requestMapViewFocus();
  });

  rootLayout->addWidget(shapesGroup);
  rootLayout->addWidget(m_paramStack);
  rootLayout->addWidget(m_groupCheck);
  rootLayout->addWidget(m_applyButton);
  rootLayout->addStretch(1);
  setLayout(rootLayout);
}

void BrushToolPalette::connectObservers()
{
  m_notifierConnection += m_tool.modeDidChangeNotifier.connect([this]() {
    syncFromTool();
  });
  m_notifierConnection +=
    m_tool.extensionManager().parameters().parametersDidChangeNotifier.connect([this]() {
      syncFromTool();
    });
  m_notifierConnection += m_document.selectionDidChangeNotifier.connect(
    [this](const mdl::SelectionChange&) { syncFromTool(); });
  m_notifierConnection +=
    PreferenceManager::instance().preferenceDidChangeNotifier.connect(
      this, &BrushToolPalette::preferenceDidChange);
}

void BrushToolPalette::preferenceDidChange(const std::filesystem::path& path)
{
  if (path == Preferences::GroupBrushesCreatedByShapeTool.path)
  {
    syncFromTool();
  }
}

void BrushToolPalette::syncFromTool()
{
  const size_t slot = slotForKind(m_tool.shapeKind());
  for (size_t i = 0u; i < m_shapeButtons.size(); ++i)
  {
    if (m_shapeButtons[i])
    {
      const QSignalBlocker blocker{m_shapeButtons[i]};
      m_shapeButtons[i]->setChecked(i == slot);
    }
  }

  if (m_paramStack)
  {
    m_paramStack->setCurrentIndex(static_cast<int>(slot));
  }

  const auto& params = m_tool.extensionManager().parameters();
  const int axisIdx = static_cast<int>(params.axis());
  const int cMode = circleModeIndex(params.circleShape());
  const int cSides = circleSidesValue(params.circleShape());
  const bool isScalable =
    std::holds_alternative<mdl::ScalableCircle>(params.circleShape());

  if (m_cylAxisCombo)
  {
    const QSignalBlocker b1{m_cylAxisCombo};
    const QSignalBlocker b2{m_cylSidesSpin};
    const QSignalBlocker b3{m_cylCircleModeCombo};
    const QSignalBlocker b4{m_cylHollowCheck};
    const QSignalBlocker b5{m_cylThicknessSpin};
    m_cylAxisCombo->setCurrentIndex(axisIdx);
    m_cylSidesSpin->setValue(cSides);
    m_cylSidesSpin->setEnabled(!isScalable);
    m_cylCircleModeCombo->setCurrentIndex(cMode);
    m_cylHollowCheck->setChecked(params.hollow());
    m_cylThicknessSpin->setValue(params.thickness());
    m_cylThicknessSpin->setEnabled(params.hollow());
  }

  if (m_coneAxisCombo)
  {
    const QSignalBlocker b1{m_coneAxisCombo};
    const QSignalBlocker b2{m_coneSidesSpin};
    const QSignalBlocker b3{m_coneCircleModeCombo};
    m_coneAxisCombo->setCurrentIndex(axisIdx);
    m_coneSidesSpin->setValue(cSides);
    m_coneSidesSpin->setEnabled(!isScalable);
    m_coneCircleModeCombo->setCurrentIndex(cMode);
  }

  if (m_archAxisCombo)
  {
    const QSignalBlocker b1{m_archAxisCombo};
    const QSignalBlocker b2{m_archSidesSpin};
    const QSignalBlocker b3{m_archCircleModeCombo};
    const QSignalBlocker b4{m_archThicknessSpin};
    const QSignalBlocker b5{m_archSpandrelCheck};
    m_archAxisCombo->setCurrentIndex(axisIdx);
    m_archSidesSpin->setValue(cSides);
    m_archSidesSpin->setEnabled(!isScalable);
    m_archCircleModeCombo->setCurrentIndex(cMode);
    m_archThicknessSpin->setValue(params.thickness());
    m_archSpandrelCheck->setChecked(params.createSpandrel());

    if (m_archStyleCombo && m_archShapeCombo && m_archForm)
    {
      const auto& profile = params.archProfile();
      const auto selectedArchStyle = mdl::archStyle(profile.shape);
      const auto& shapes = mdl::archShapes(selectedArchStyle);

      {
        const QSignalBlocker bStyle{m_archStyleCombo};
        m_archStyleCombo->setCurrentIndex(static_cast<int>(selectedArchStyle));
      }
      {
        const QSignalBlocker bShape{m_archShapeCombo};
        if (
          m_archShapeCombo->property("archStyle").toInt()
            != static_cast<int>(selectedArchStyle)
          || m_archShapeCombo->count() != static_cast<int>(shapes.size()))
        {
          m_archShapeCombo->clear();
          for (const auto archShape : shapes)
          {
            m_archShapeCombo->addItem(archShapeName(archShape));
          }
          m_archShapeCombo->setProperty("archStyle", static_cast<int>(selectedArchStyle));
        }
        const auto it = std::ranges::find(shapes, profile.shape);
        const auto shapeIndex =
          it != shapes.end() ? static_cast<int>(std::distance(shapes.begin(), it)) : 0;
        m_archShapeCombo->setCurrentIndex(shapeIndex);
      }
      m_archForm->setRowVisible(
        m_archShapeRow, selectedArchStyle != mdl::ArchStyle::Round);

      for (const auto& option : m_archDoubleOptions)
      {
        const QSignalBlocker bOpt{option.spin};
        option.spin->setValue(profile.*(option.member));
        m_archForm->setRowVisible(
          option.row,
          std::ranges::find(option.shapes, profile.shape) != option.shapes.end());
      }
      for (const auto& option : m_archCountOptions)
      {
        const QSignalBlocker bOpt{option.spin};
        option.spin->setValue(static_cast<int>(profile.*(option.member)));
        m_archForm->setRowVisible(
          option.row,
          std::ranges::find(option.shapes, profile.shape) != option.shapes.end());
      }

      m_archForm->setRowVisible(
        m_archThicknessRow, mdl::archShapeUsesThickness(profile.shape));
      m_archForm->setRowVisible(
        m_archSpandrelRow, mdl::archShapeUsesSpandrel(profile.shape));
    }
  }

  if (m_stairStepHeightSpin && m_stairDirCombo && m_stairStyleCombo)
  {
    const QSignalBlocker b1{m_stairStepHeightSpin};
    const QSignalBlocker b2{m_stairDirCombo};
    const QSignalBlocker b3{m_stairStyleCombo};
    m_stairStepHeightSpin->setValue(std::max(1.0, std::abs(params.stepHeight())));
    m_stairDirCombo->setCurrentIndex(static_cast<int>(params.stairDirection()));
    const auto selectedStairStyle = params.stairStyle();
    m_stairStyleCombo->setCurrentIndex(stairStyleToIndex(selectedStairStyle));

    if (m_stairForm)
    {
      const QSignalBlocker b4{m_stairThicknessSpin};
      const QSignalBlocker b5{m_spiralTurnSpin};
      const QSignalBlocker b6{m_spiralTurnDirCombo};
      const QSignalBlocker b7{m_spiralStepShapeCombo};
      const QSignalBlocker b8{m_spiralInnerRadiusSpin};
      const QSignalBlocker b9{m_alienDepthSpin};
      const QSignalBlocker b10{m_alienSegmentsSpin};

      m_stairThicknessSpin->setValue(params.stairThickness());
      m_spiralTurnSpin->setValue(params.spiralTurn());
      m_spiralTurnDirCombo->setCurrentIndex(params.spiralClockwise() ? 1 : 0);
      m_spiralStepShapeCombo->setCurrentIndex(
        spiralStepShapeToIndex(params.spiralStepShape()));
      m_spiralInnerRadiusSpin->setValue(params.spiralInnerRadius());
      m_alienDepthSpin->setValue(params.alienDepth());
      m_alienSegmentsSpin->setValue(static_cast<int>(params.alienSegments()));

      m_stairForm->setRowVisible(
        m_stairThicknessRow, selectedStairStyle == StairStyle::Floating);
      m_stairForm->setRowVisible(
        m_spiralTurnRow, selectedStairStyle == StairStyle::Spiral);
      m_stairForm->setRowVisible(
        m_spiralTurnDirRow, selectedStairStyle == StairStyle::Spiral);
      m_stairForm->setRowVisible(
        m_spiralStepShapeRow, selectedStairStyle == StairStyle::Spiral);
      m_stairForm->setRowVisible(
        m_spiralInnerRadiusRow, selectedStairStyle == StairStyle::Spiral);
      m_stairForm->setRowVisible(
        m_alienDepthRow, selectedStairStyle == StairStyle::Alien);
      m_stairForm->setRowVisible(
        m_alienSegmentsRow, selectedStairStyle == StairStyle::Alien);
    }
  }

  if (m_uvSphereAxisCombo)
  {
    const QSignalBlocker b1{m_uvSphereAxisCombo};
    const QSignalBlocker b2{m_uvSphereSidesSpin};
    const QSignalBlocker b3{m_uvSphereCircleModeCombo};
    const QSignalBlocker b4{m_uvSphereRingsSpin};
    m_uvSphereAxisCombo->setCurrentIndex(axisIdx);
    m_uvSphereSidesSpin->setValue(cSides);
    m_uvSphereSidesSpin->setEnabled(!isScalable);
    m_uvSphereCircleModeCombo->setCurrentIndex(cMode);
    m_uvSphereRingsSpin->setValue(static_cast<int>(params.numRings()));
    m_uvSphereRingsSpin->setEnabled(!isScalable);
  }

  if (m_icoAccuracySpin)
  {
    const QSignalBlocker b{m_icoAccuracySpin};
    m_icoAccuracySpin->setValue(static_cast<int>(params.accuracy()));
  }

  if (m_quadSphereSubdivisionsSpin)
  {
    const QSignalBlocker b{m_quadSphereSubdivisionsSpin};
    m_quadSphereSubdivisionsSpin->setValue(
      static_cast<int>(params.quadSphereSubdivisions()));
  }

  if (m_groupCheck)
  {
    const QSignalBlocker b{m_groupCheck};
    m_groupCheck->setChecked(pref(Preferences::GroupBrushesCreatedByShapeTool));
  }

  if (m_applyButton)
  {
    const bool hasNodes = m_document.map().selection().hasNodes();
    m_applyButton->setEnabled(hasNodes);
    const char* shapeLabel =
      m_tool.shapeKind() ? BrushShapeSpecs[slot].label : "Cuboid";
    m_applyButton->setText(tr("Apply %1 to Selection").arg(tr(shapeLabel)));
  }
}

BrushToolDockWidget::BrushToolDockWidget(QWidget* parent)
  : QDockWidget{tr("Brush Tool"), parent}
{
  setObjectName("BrushToolDockWidget");
  setAllowedAreas(Qt::AllDockWidgetAreas);
  setFeatures(
    QDockWidget::DockWidgetClosable | QDockWidget::DockWidgetMovable
    | QDockWidget::DockWidgetFloatable);
}

void BrushToolDockWidget::hideFromTool()
{
  m_suppressCloseSignal = true;
  hide();
  m_suppressCloseSignal = false;
}

void BrushToolDockWidget::closeEvent(QCloseEvent* event)
{
  QDockWidget::closeEvent(event);
  if (!m_suppressCloseSignal)
  {
    emit closedByUser();
  }
}

} // namespace tb::ui
