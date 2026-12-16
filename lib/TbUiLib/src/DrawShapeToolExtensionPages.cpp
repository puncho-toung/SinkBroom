/*
 Copyright (C) 2023 Kristian Duske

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

#include "ui/DrawShapeToolExtensionPages.h"

#include <QBoxLayout>
#include <QButtonGroup>
#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QLabel>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStackedWidget>
#include <QToolButton>

#include "mdl/ArchShapes.h"
#include "ui/BitmapButton.h"
#include "ui/DrawShapeToolExtension.h"
#include "ui/DrawShapeToolExtensionKind.h"
#include "ui/DrawShapeToolParameters.h"
#include "ui/ViewConstants.h"

#include "kd/ranges/to.h"

#include <algorithm>
#include <array>
#include <ranges>

namespace tb::ui
{

namespace
{

using StairDirection = DrawShapeToolParameters::StairDirection;

size_t stairDirectionToIndex(const StairDirection direction)
{
  switch (direction)
  {
  case StairDirection::PosX:
    return 0u;
  case StairDirection::NegX:
    return 1u;
  case StairDirection::PosY:
    return 2u;
  case StairDirection::NegY:
    return 3u;
  }

  return 0u;
}

StairDirection indexToStairDirection(const size_t index)
{
  static constexpr auto directions = std::array{
    StairDirection::PosX,
    StairDirection::NegX,
    StairDirection::PosY,
    StairDirection::NegY};
  return directions[std::min(index, directions.size() - 1u)];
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
  return it != StairStyles.end() ? int(it - StairStyles.begin()) : 0;
}

StairStyle indexToStairStyle(const int index)
{
  return StairStyles[std::min(size_t(std::max(index, 0)), StairStyles.size() - 1u)];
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
  return it != SpiralStepShapes.end() ? int(it - SpiralStepShapes.begin()) : 0;
}

SpiralStepShape indexToSpiralStepShape(const int index)
{
  return SpiralStepShapes[std::min(
    size_t(std::max(index, 0)), SpiralStepShapes.size() - 1u)];
}

/** A label and a control in one widget, so that both can be shown or hidden. */
QWidget* makeLabeledControl(
  const QString& objectName, const QString& label, QWidget* control, const QString& tip)
{
  auto* labelWidget = new QLabel{label};
  labelWidget->setToolTip(tip);
  control->setToolTip(tip);

  auto* layout = new QHBoxLayout{};
  layout->setContentsMargins(QMargins{});
  layout->setSpacing(LayoutConstants::MediumHMargin);
  layout->addWidget(labelWidget);
  layout->addWidget(control);

  auto* widget = new QWidget{};
  widget->setObjectName(objectName);
  widget->setLayout(layout);
  return widget;
}

DrawShapeToolExtensionPage* createExtensionPage(
  const DrawShapeToolExtensionKind kind,
  MapDocument& document,
  DrawShapeToolParameters& parameters,
  QWidget* parent)
{
  switch (kind)
  {
  case DrawShapeToolExtensionKind::Cuboid:
    return new DrawShapeToolExtensionPage{parent};
  case DrawShapeToolExtensionKind::Stairs:
    return new DrawShapeToolStairsExtensionPage{document, parameters, parent};
  case DrawShapeToolExtensionKind::Arch:
    return new DrawShapeToolArchShapeExtensionPage{document, parameters, parent};
  case DrawShapeToolExtensionKind::Cylinder:
    return new DrawShapeToolCylinderShapeExtensionPage{document, parameters, parent};
  case DrawShapeToolExtensionKind::Cone:
    return new DrawShapeToolConeShapeExtensionPage{document, parameters, parent};
  case DrawShapeToolExtensionKind::UvSphere:
    return new DrawShapeToolUvSphereShapeExtensionPage{document, parameters, parent};
  case DrawShapeToolExtensionKind::IcoSphere:
    return new DrawShapeToolIcoSphereShapeExtensionPage{document, parameters, parent};
  case DrawShapeToolExtensionKind::QuadSphere:
    return new DrawShapeToolQuadSphereShapeExtensionPage{document, parameters, parent};
  }

  return nullptr;
}

} // namespace

DrawShapeToolAxisAlignedShapeExtensionPage::DrawShapeToolAxisAlignedShapeExtensionPage(
  DrawShapeToolParameters& parameters, QWidget* parent)
  : DrawShapeToolExtensionPage{parent}
  , m_parameters{parameters}
{
  auto* axisLabel = new QLabel{tr("Axis: ")};
  auto* axisComboBox = new QComboBox{};
  axisComboBox->addItems({tr("X"), tr("Y"), tr("Z")});

  connect(
    axisComboBox,
    QOverload<int>::of(&QComboBox::currentIndexChanged),
    this,
    [&](const auto index) { m_parameters.setAxis(vm::axis::type(index)); });

  addWidget(axisLabel);
  addWidget(axisComboBox);

  m_notifierConnection += m_parameters.parametersDidChangeNotifier.connect(
    [=, this]() { axisComboBox->setCurrentIndex(int(m_parameters.axis())); });
}

DrawShapeToolCircularShapeExtensionPage::DrawShapeToolCircularShapeExtensionPage(
  DrawShapeToolParameters& parameters, QWidget* parent)
  : DrawShapeToolAxisAlignedShapeExtensionPage{parameters, parent}
  , m_parameters{parameters}
{
  auto* numSidesLabel = new QLabel{tr("Number of Sides: ")};
  auto* numSidesBox = new QSpinBox{};
  numSidesBox->setRange(3, 96);

  auto* precisionBox = new QComboBox{};
  precisionBox->addItems({"12", "24", "48", "96"});

  auto* numSidesWidget = new QStackedWidget{};
  numSidesWidget->addWidget(numSidesBox);
  numSidesWidget->addWidget(precisionBox);

  auto* edgeAlignedCircleButton =
    createBitmapToggleButton("CircleEdgeAligned.svg", tr("Align edge to bounding box"));
  edgeAlignedCircleButton->setIconSize({24, 24});
  edgeAlignedCircleButton->setObjectName("toolButton_withBorder");

  auto* vertexAlignedCircleButton = createBitmapToggleButton(
    "CircleVertexAligned.svg", tr("Align vertices to bounding box"));
  vertexAlignedCircleButton->setIconSize({24, 24});
  vertexAlignedCircleButton->setObjectName("toolButton_withBorder");

  auto* scalableCircleButton =
    createBitmapToggleButton("CircleScalable.svg", tr("Scalable circle shape"));
  scalableCircleButton->setIconSize({24, 24});
  scalableCircleButton->setObjectName("toolButton_withBorder");

  auto* radiusModeButtonGroup = new QButtonGroup{};
  radiusModeButtonGroup->addButton(edgeAlignedCircleButton);
  radiusModeButtonGroup->addButton(vertexAlignedCircleButton);
  radiusModeButtonGroup->addButton(scalableCircleButton);

  connect(
    numSidesBox,
    QOverload<int>::of(&QSpinBox::valueChanged),
    this,
    [&](const auto numSides) {
      m_parameters.setCircleShape(std::visit(
        kdl::overload(
          [&](const mdl::EdgeAlignedCircle&) -> mdl::CircleShape {
            return mdl::EdgeAlignedCircle{size_t(numSides)};
          },
          [&](const mdl::VertexAlignedCircle&) -> mdl::CircleShape {
            return mdl::VertexAlignedCircle{size_t(numSides)};
          },
          [&](const mdl::ScalableCircle& circleShape) -> mdl::CircleShape {
            return circleShape;
          }),
        m_parameters.circleShape()));
    });
  connect(
    precisionBox,
    QOverload<int>::of(&QComboBox::currentIndexChanged),
    this,
    [&](const auto precision) {
      m_parameters.setCircleShape(std::visit(
        kdl::overload(
          [&](const mdl::ScalableCircle&) -> mdl::CircleShape {
            return mdl::ScalableCircle{size_t(precision)};
          },
          [](const auto& circleShape) -> mdl::CircleShape { return circleShape; }),
        m_parameters.circleShape()));
    });
  connect(edgeAlignedCircleButton, &QToolButton::clicked, this, [=, this]() {
    m_parameters.setCircleShape(
      mdl::convertCircleShape<mdl::EdgeAlignedCircle>(m_parameters.circleShape()));
  });
  connect(vertexAlignedCircleButton, &QToolButton::clicked, this, [=, this]() {
    m_parameters.setCircleShape(
      mdl::convertCircleShape<mdl::VertexAlignedCircle>(m_parameters.circleShape()));
  });
  connect(scalableCircleButton, &QToolButton::clicked, this, [=, this]() {
    m_parameters.setCircleShape(
      mdl::convertCircleShape<mdl::ScalableCircle>(m_parameters.circleShape()));
  });

  addWidget(numSidesLabel);
  addWidget(numSidesWidget);
  addWidget(edgeAlignedCircleButton);
  addWidget(vertexAlignedCircleButton);
  addWidget(scalableCircleButton);

  m_notifierConnection += m_parameters.parametersDidChangeNotifier.connect([=, this]() {
    std::visit(
      kdl::overload(
        [&](const mdl::EdgeAlignedCircle& circleShape) {
          numSidesBox->setValue(int(circleShape.numSides));
          numSidesWidget->setCurrentWidget(numSidesBox);
        },
        [&](const mdl::VertexAlignedCircle& circleShape) {
          numSidesBox->setValue(int(circleShape.numSides));
          numSidesWidget->setCurrentWidget(numSidesBox);
        },
        [&](const mdl::ScalableCircle& circleShape) {
          precisionBox->setCurrentIndex(int(circleShape.precision));
          numSidesWidget->setCurrentWidget(precisionBox);
        }),
      m_parameters.circleShape());

    edgeAlignedCircleButton->setChecked(
      std::holds_alternative<mdl::EdgeAlignedCircle>(m_parameters.circleShape()));
    vertexAlignedCircleButton->setChecked(
      std::holds_alternative<mdl::VertexAlignedCircle>(m_parameters.circleShape()));
    scalableCircleButton->setChecked(
      std::holds_alternative<mdl::ScalableCircle>(m_parameters.circleShape()));
  });
}

DrawShapeToolCylinderShapeExtensionPage::DrawShapeToolCylinderShapeExtensionPage(
  MapDocument& document, DrawShapeToolParameters& parameters, QWidget* parent)
  : DrawShapeToolCircularShapeExtensionPage{parameters, parent}
  , m_parameters{parameters}
{
  auto* hollowCheckBox = new QCheckBox{tr("Hollow")};

  auto* thicknessLabel = new QLabel{tr("Thickness: ")};
  auto* thicknessBox = new QDoubleSpinBox{};
  thicknessBox->setEnabled(parameters.hollow());
  thicknessBox->setRange(1, 128);

  connect(hollowCheckBox, &QCheckBox::toggled, this, [&](const auto hollow) {
    m_parameters.setHollow(hollow);
  });
  connect(
    thicknessBox,
    QOverload<double>::of(&QDoubleSpinBox::valueChanged),
    this,
    [&](const auto thickness) { m_parameters.setThickness(thickness); });

  addWidget(hollowCheckBox);
  addWidget(thicknessLabel);
  addWidget(thicknessBox);
  addApplyButton(document);

  m_notifierConnection += m_parameters.parametersDidChangeNotifier.connect([=, this]() {
    const auto b1 = QSignalBlocker{hollowCheckBox};
    const auto b2 = QSignalBlocker{thicknessBox};
    hollowCheckBox->setChecked(m_parameters.hollow());
    thicknessBox->setEnabled(m_parameters.hollow());
    thicknessBox->setValue(m_parameters.thickness());
  });
}

DrawShapeToolConeShapeExtensionPage::DrawShapeToolConeShapeExtensionPage(
  MapDocument& document, DrawShapeToolParameters& parameters, QWidget* parent)
  : DrawShapeToolCircularShapeExtensionPage{parameters, parent}
  , m_parameters{parameters}
{
  addApplyButton(document);
}

DrawShapeToolIcoSphereShapeExtensionPage::DrawShapeToolIcoSphereShapeExtensionPage(
  MapDocument& document, DrawShapeToolParameters& parameters, QWidget* parent)
  : DrawShapeToolExtensionPage{parent}
  , m_parameters{parameters}
{
  auto* accuracyLabel = new QLabel{tr("Accuracy: ")};
  auto* accuracyBox = new QSpinBox{};
  accuracyBox->setRange(1, 4);

  connect(
    accuracyBox,
    QOverload<int>::of(&QSpinBox::valueChanged),
    this,
    [&](const auto accuracy) { m_parameters.setAccuracy(size_t(accuracy)); });

  addWidget(accuracyLabel);
  addWidget(accuracyBox);
  addApplyButton(document);

  m_notifierConnection += m_parameters.parametersDidChangeNotifier.connect(
    [=, this]() { accuracyBox->setValue(int(m_parameters.accuracy())); });
}

DrawShapeToolUvSphereShapeExtensionPage::DrawShapeToolUvSphereShapeExtensionPage(
  MapDocument& document, DrawShapeToolParameters& parameters, QWidget* parent)
  : DrawShapeToolCircularShapeExtensionPage{parameters, parent}
  , m_parameters{parameters}
{
  auto* numRingsLabel = new QLabel{tr("Number of Rings: ")};
  auto* numRingsBox = new QSpinBox{};
  numRingsBox->setRange(1, 256);

  auto* numRingsLayout = new QHBoxLayout{};
  numRingsLayout->setContentsMargins(QMargins{});
  numRingsLayout->setSpacing(LayoutConstants::MediumHMargin);
  numRingsLayout->addWidget(numRingsLabel);
  numRingsLayout->addWidget(numRingsBox);

  auto* numRingsWidget = new QWidget{};
  numRingsWidget->setLayout(numRingsLayout);

  connect(
    numRingsBox,
    QOverload<int>::of(&QSpinBox::valueChanged),
    this,
    [&](const auto numRings) { m_parameters.setNumRings(size_t(numRings)); });

  addWidget(numRingsWidget);
  addApplyButton(document);

  m_notifierConnection += m_parameters.parametersDidChangeNotifier.connect([=, this]() {
    numRingsWidget->setVisible(
      !std::holds_alternative<mdl::ScalableCircle>(m_parameters.circleShape()));
    numRingsBox->setValue(int(m_parameters.numRings()));
  });
}

DrawShapeToolQuadSphereShapeExtensionPage::DrawShapeToolQuadSphereShapeExtensionPage(
  MapDocument& document, DrawShapeToolParameters& parameters, QWidget* parent)
  : DrawShapeToolExtensionPage{parent}
  , m_parameters{parameters}
{
  auto* subdivisionsLabel = new QLabel{tr("Subdivisions: ")};
  auto* subdivisionsBox = new QSpinBox{};
  subdivisionsBox->setRange(1, 6);

  connect(
    subdivisionsBox,
    QOverload<int>::of(&QSpinBox::valueChanged),
    this,
    [&](const auto subdivisions) {
      m_parameters.setQuadSphereSubdivisions(size_t(subdivisions));
    });

  addWidget(subdivisionsLabel);
  addWidget(subdivisionsBox);
  addApplyButton(document);

  m_notifierConnection += m_parameters.parametersDidChangeNotifier.connect([=, this]() {
    subdivisionsBox->setValue(int(m_parameters.quadSphereSubdivisions()));
  });
}

DrawShapeToolStairsExtensionPage::DrawShapeToolStairsExtensionPage(
  MapDocument& document, DrawShapeToolParameters& parameters, QWidget* parent)
  : DrawShapeToolExtensionPage{parent}
  , m_parameters{parameters}
{
  auto* stepHeightLabel = new QLabel{tr("Step Height: ")};
  auto* stepHeightBox = new QDoubleSpinBox{};
  stepHeightBox->setRange(1.0, 1024.0);
  stepHeightBox->setDecimals(0);

  auto* directionLabel = new QLabel{tr("Direction: ")};
  auto* directionComboBox = new QComboBox{};
  directionComboBox->addItems({tr("+X"), tr("-X"), tr("+Y"), tr("-Y")});

  auto* styleLabel = new QLabel{tr("Style: ")};
  auto* styleComboBox = new QComboBox{};
  styleComboBox->addItems(
    {tr("Horizontal Layers"),
     tr("Vertical Columns"),
     tr("Floating"),
     tr("Spiral"),
     tr("Alien")});
  styleComboBox->setObjectName("stairStyleComboBox");

  auto* thicknessBox = new QDoubleSpinBox{};
  thicknessBox->setRange(1.0, 1024.0);
  thicknessBox->setDecimals(0);
  auto* thicknessWidget = makeLabeledControl(
    "stairThickness",
    tr("Thickness: "),
    thicknessBox,
    tr("Height of each floating step; nothing is built under or behind it"));

  auto* turnBox = new QDoubleSpinBox{};
  turnBox->setRange(1.0, 3600.0);
  turnBox->setDecimals(0);
  auto* turnWidget = makeLabeledControl(
    "spiralTurn",
    tr("Turn (degrees): "),
    turnBox,
    tr("How far the whole flight turns round the middle of the box; more than 360 "
       "makes more than one turn"));

  auto* turnDirectionComboBox = new QComboBox{};
  turnDirectionComboBox->addItems({tr("Counter-clockwise"), tr("Clockwise")});
  auto* turnDirectionWidget = makeLabeledControl(
    "spiralTurnDirection",
    tr("Turning: "),
    turnDirectionComboBox,
    tr("Which way the flight turns going up, seen from above"));

  auto* stepShapeComboBox = new QComboBox{};
  stepShapeComboBox->addItems(
    {tr("Wedges to the box"), tr("Wedges on a circle"), tr("Rotated blocks")});
  auto* stepShapeWidget = makeLabeledControl(
    "spiralStepShape",
    tr("Step shape: "),
    stepShapeComboBox,
    tr("Wedges to the box: pie slices out to the sides of the box. Wedges on a circle: "
       "pie slices that end on the circle inside the box. Rotated blocks: rectangular "
       "blocks fanned round the middle; they overlap near the middle"));

  auto* innerRadiusBox = new QDoubleSpinBox{};
  innerRadiusBox->setRange(0.0, 4096.0);
  innerRadiusBox->setDecimals(0);
  auto* innerRadiusWidget = makeLabeledControl(
    "spiralInnerRadius",
    tr("Inner radius: "),
    innerRadiusBox,
    tr("Distance from the middle at which the steps begin; 0 makes them meet in the "
       "middle"));

  auto* alienDepthBox = new QDoubleSpinBox{};
  alienDepthBox->setRange(0.0, 100.0);
  alienDepthBox->setDecimals(0);
  alienDepthBox->setSuffix("%");
  auto* alienDepthWidget = makeLabeledControl(
    "alienDepth",
    tr("Curve depth: "),
    alienDepthBox,
    tr("How deep the C of each step is, as a share of the length of the box; the tips "
       "point the way the box was dragged"));

  auto* alienSegmentsBox = new QSpinBox{};
  alienSegmentsBox->setRange(2, 16);
  auto* alienSegmentsWidget = makeLabeledControl(
    "alienSegments",
    tr("Curve pieces: "),
    alienSegmentsBox,
    tr("How many straight pieces the C of each step is made of"));

  connect(
    stepHeightBox,
    QOverload<double>::of(&QDoubleSpinBox::valueChanged),
    this,
    [&](const auto stepHeight) { m_parameters.setStepHeight(stepHeight); });

  connect(
    directionComboBox,
    QOverload<int>::of(&QComboBox::currentIndexChanged),
    this,
    [&](const auto index) {
      m_parameters.setStairDirection(indexToStairDirection(size_t(index)));
    });

  connect(
    styleComboBox,
    QOverload<int>::of(&QComboBox::currentIndexChanged),
    this,
    [&](const auto index) { m_parameters.setStairStyle(indexToStairStyle(index)); });

  connect(
    thicknessBox,
    QOverload<double>::of(&QDoubleSpinBox::valueChanged),
    this,
    [&](const auto thickness) { m_parameters.setStairThickness(thickness); });
  connect(
    turnBox,
    QOverload<double>::of(&QDoubleSpinBox::valueChanged),
    this,
    [&](const auto turn) { m_parameters.setSpiralTurn(turn); });
  connect(
    turnDirectionComboBox,
    QOverload<int>::of(&QComboBox::currentIndexChanged),
    this,
    [&](const auto index) { m_parameters.setSpiralClockwise(index == 1); });
  connect(
    stepShapeComboBox,
    QOverload<int>::of(&QComboBox::currentIndexChanged),
    this,
    [&](const auto index) {
      m_parameters.setSpiralStepShape(indexToSpiralStepShape(index));
    });
  connect(
    innerRadiusBox,
    QOverload<double>::of(&QDoubleSpinBox::valueChanged),
    this,
    [&](const auto radius) { m_parameters.setSpiralInnerRadius(radius); });
  connect(
    alienDepthBox,
    QOverload<double>::of(&QDoubleSpinBox::valueChanged),
    this,
    [&](const auto depth) { m_parameters.setAlienDepth(depth); });
  connect(
    alienSegmentsBox,
    QOverload<int>::of(&QSpinBox::valueChanged),
    this,
    [&](const auto segments) { m_parameters.setAlienSegments(size_t(segments)); });

  addWidget(stepHeightLabel);
  addWidget(stepHeightBox);
  addWidget(directionLabel);
  addWidget(directionComboBox);
  addWidget(styleLabel);
  addWidget(styleComboBox);
  addWidget(thicknessWidget);
  addWidget(turnWidget);
  addWidget(turnDirectionWidget);
  addWidget(stepShapeWidget);
  addWidget(innerRadiusWidget);
  addWidget(alienDepthWidget);
  addWidget(alienSegmentsWidget);
  addApplyButton(document);

  m_notifierConnection += m_parameters.parametersDidChangeNotifier.connect([=, this]() {
    const auto b1 = QSignalBlocker{stepHeightBox};
    const auto b2 = QSignalBlocker{directionComboBox};
    const auto b3 = QSignalBlocker{styleComboBox};
    const auto b4 = QSignalBlocker{thicknessBox};
    const auto b5 = QSignalBlocker{turnBox};
    const auto b6 = QSignalBlocker{turnDirectionComboBox};
    const auto b7 = QSignalBlocker{stepShapeComboBox};
    const auto b8 = QSignalBlocker{innerRadiusBox};
    const auto b9 = QSignalBlocker{alienDepthBox};
    const auto b10 = QSignalBlocker{alienSegmentsBox};

    const auto direction = m_parameters.stairDirection();
    stepHeightBox->setValue(std::max(1.0, std::abs(m_parameters.stepHeight())));
    directionComboBox->setCurrentIndex(int(stairDirectionToIndex(direction)));
    styleComboBox->setCurrentIndex(stairStyleToIndex(m_parameters.stairStyle()));

    const auto style = m_parameters.stairStyle();
    thicknessWidget->setVisible(style == StairStyle::Floating);
    turnWidget->setVisible(style == StairStyle::Spiral);
    turnDirectionWidget->setVisible(style == StairStyle::Spiral);
    stepShapeWidget->setVisible(style == StairStyle::Spiral);
    innerRadiusWidget->setVisible(style == StairStyle::Spiral);
    alienDepthWidget->setVisible(style == StairStyle::Alien);
    alienSegmentsWidget->setVisible(style == StairStyle::Alien);

    thicknessBox->setValue(m_parameters.stairThickness());
    turnBox->setValue(m_parameters.spiralTurn());
    turnDirectionComboBox->setCurrentIndex(m_parameters.spiralClockwise() ? 1 : 0);
    stepShapeComboBox->setCurrentIndex(
      spiralStepShapeToIndex(m_parameters.spiralStepShape()));
    innerRadiusBox->setValue(m_parameters.spiralInnerRadius());
    alienDepthBox->setValue(m_parameters.alienDepth());
    alienSegmentsBox->setValue(int(m_parameters.alienSegments()));
  });
}

namespace
{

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

// A label and its field in one widget, so that both can be shown and hidden together.
QWidget* makeArchOption(
  const QString& label, QWidget* field, const QString& toolTip, const QString& name)
{
  auto* labelWidget = new QLabel{label};
  labelWidget->setToolTip(toolTip);
  field->setToolTip(toolTip);

  auto* layout = new QHBoxLayout{};
  layout->setContentsMargins(QMargins{});
  layout->setSpacing(LayoutConstants::MediumHMargin);
  layout->addWidget(labelWidget);
  layout->addWidget(field);

  auto* widget = new QWidget{};
  widget->setObjectName(name);
  widget->setLayout(layout);
  return widget;
}

} // namespace

DrawShapeToolArchShapeExtensionPage::DrawShapeToolArchShapeExtensionPage(
  MapDocument& document, DrawShapeToolParameters& parameters, QWidget* parent)
  : DrawShapeToolCircularShapeExtensionPage{parameters, parent}
  , m_parameters{parameters}
{
  using mdl::ArchShape;

  auto* styleLabel = new QLabel{tr("Style: ")};
  auto* styleComboBox = new QComboBox{};
  styleComboBox->setObjectName("archStyleComboBox");
  styleComboBox->addItems({tr("Round"), tr("Arabic"), tr("Gothic"), tr("Oriental")});
  styleComboBox->setToolTip(tr("The style of the arch; Round is the plain arch"));
  styleLabel->setToolTip(styleComboBox->toolTip());

  auto* shapeComboBox = new QComboBox{};
  shapeComboBox->setObjectName("archShapeComboBox");
  auto* shapeWidget = makeArchOption(
    tr("Shape: "), shapeComboBox, tr("The shape of the arch in its style"), "archShape");

  connect(
    styleComboBox,
    QOverload<int>::of(&QComboBox::currentIndexChanged),
    this,
    [this](const int index) {
      const auto style = mdl::ArchStyle(std::clamp(index, 0, 3));
      auto profile = m_parameters.archProfile();
      if (mdl::archStyle(profile.shape) != style)
      {
        profile.shape = mdl::archShapes(style).front();
        m_parameters.setArchProfile(profile);
      }
    });
  connect(
    shapeComboBox,
    QOverload<int>::of(&QComboBox::currentIndexChanged),
    this,
    [this](const int index) {
      auto profile = m_parameters.archProfile();
      const auto& shapes = mdl::archShapes(mdl::archStyle(profile.shape));
      if (index >= 0 && size_t(index) < shapes.size())
      {
        profile.shape = shapes[size_t(index)];
        m_parameters.setArchProfile(profile);
      }
    });

  addWidget(styleLabel);
  addWidget(styleComboBox);
  addWidget(shapeWidget);

  // The settings of the styled shapes; each is shown only for the shapes it applies to.
  struct DoubleOption
  {
    double mdl::ArchProfile::* member;
    std::vector<ArchShape> shapes;
    QWidget* widget;
    QDoubleSpinBox* box;
  };
  struct CountOption
  {
    size_t mdl::ArchProfile::* member;
    std::vector<ArchShape> shapes;
    QWidget* widget;
    QSpinBox* box;
  };

  const auto degree = QString{QChar{0x00B0}};
  auto doubleOptions = std::vector<DoubleOption>{};
  auto countOptions = std::vector<CountOption>{};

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
    auto* box = new QDoubleSpinBox{};
    box->setRange(min, max);
    box->setSingleStep(step);
    box->setDecimals(decimals);
    box->setSuffix(suffix);
    auto* widget = makeArchOption(label, box, toolTip, name);

    connect(
      box,
      QOverload<double>::of(&QDoubleSpinBox::valueChanged),
      this,
      [this, member](const double value) {
        auto profile = m_parameters.archProfile();
        profile.*member = value;
        m_parameters.setArchProfile(profile);
      });

    addWidget(widget);
    doubleOptions.push_back({member, std::move(shapes), widget, box});
  };

  const auto addCount = [&](
                          const QString& label,
                          const QString& toolTip,
                          const QString& name,
                          const int min,
                          const int max,
                          size_t mdl::ArchProfile::* member,
                          std::vector<ArchShape> shapes) {
    auto* box = new QSpinBox{};
    box->setRange(min, max);
    auto* widget = makeArchOption(label, box, toolTip, name);

    connect(
      box,
      QOverload<int>::of(&QSpinBox::valueChanged),
      this,
      [this, member](const int value) {
        auto profile = m_parameters.archProfile();
        profile.*member = size_t(value);
        m_parameters.setArchProfile(profile);
      });

    addWidget(widget);
    countOptions.push_back({member, std::move(shapes), widget, box});
  };

  addDouble(
    tr("Closing: "),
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
    tr("Sharpness: "),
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
    tr("Lobes: "),
    tr("The number of lobes cut into the inside of the arch"),
    "archLobes",
    3,
    15,
    &mdl::ArchProfile::lobes,
    {ArchShape::Multifoil});
  addDouble(
    tr("Bulge: "),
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
    tr("Bulge: "),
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
    tr("Tip height: "),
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
    tr("Flatness: "),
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
    tr("Lobe size: "),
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
    tr("Cusps: "),
    tr("The number of cusps (points) along the inside of the arch; there is one more "
       "lobe than cusps"),
    "archCusps",
    2,
    24,
    &mdl::ArchProfile::cusps,
    {ArchShape::Cusped});
  addDouble(
    tr("Cusp depth: "),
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
    tr("Sill height: "),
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
    tr("Beam depth: "),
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
    tr("Flare height: "),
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
    tr("Flare length: "),
    tr("How far in from each end of the beam the upward sweep begins, in units"),
    "archFlareLength",
    1.0,
    1024.0,
    1.0,
    2,
    QString{},
    &mdl::ArchProfile::flareLength,
    {ArchShape::FlaredLintel});

  auto* spandrelCheckBox = new QCheckBox{tr("Spandrel")};

  auto* thicknessLabel = new QLabel{tr("Thickness: ")};
  auto* thicknessBox = new QDoubleSpinBox{};
  thicknessBox->setRange(1, 1024);

  connect(spandrelCheckBox, &QCheckBox::toggled, this, [&](const auto createSpandrel) {
    m_parameters.setCreateSpandrel(createSpandrel);
  });
  connect(
    thicknessBox,
    QOverload<double>::of(&QDoubleSpinBox::valueChanged),
    this,
    [&](const auto thickness) { m_parameters.setThickness(thickness); });

  addWidget(spandrelCheckBox);
  addWidget(thicknessLabel);
  addWidget(thicknessBox);
  addApplyButton(document);

  m_notifierConnection += m_parameters.parametersDidChangeNotifier.connect([=, this]() {
    {
      const auto b1 = QSignalBlocker{spandrelCheckBox};
      const auto b2 = QSignalBlocker{thicknessBox};
      spandrelCheckBox->setChecked(m_parameters.createSpandrel());
      thicknessBox->setValue(m_parameters.thickness());
    }

    const auto profile = m_parameters.archProfile();
    const auto style = mdl::archStyle(profile.shape);
    const auto& shapes = mdl::archShapes(style);

    {
      const auto blocker = QSignalBlocker{styleComboBox};
      styleComboBox->setCurrentIndex(int(style));
    }
    {
      const auto blocker = QSignalBlocker{shapeComboBox};
      if (
        shapeComboBox->property("archStyle").toInt() != int(style)
        || shapeComboBox->count() != int(shapes.size()))
      {
        shapeComboBox->clear();
        for (const auto shape : shapes)
        {
          shapeComboBox->addItem(archShapeName(shape));
        }
        shapeComboBox->setProperty("archStyle", int(style));
      }
      const auto it = std::ranges::find(shapes, profile.shape);
      shapeComboBox->setCurrentIndex(int(std::distance(shapes.begin(), it)));
    }
    shapeWidget->setVisible(style != mdl::ArchStyle::Round);

    for (const auto& option : doubleOptions)
    {
      option.widget->setVisible(
        std::ranges::find(option.shapes, profile.shape) != option.shapes.end());
      const auto blocker = QSignalBlocker{option.box};
      option.box->setValue(profile.*(option.member));
    }
    for (const auto& option : countOptions)
    {
      option.widget->setVisible(
        std::ranges::find(option.shapes, profile.shape) != option.shapes.end());
      const auto blocker = QSignalBlocker{option.box};
      option.box->setValue(int(profile.*(option.member)));
    }

    spandrelCheckBox->setVisible(mdl::archShapeUsesSpandrel(profile.shape));
    thicknessLabel->setVisible(mdl::archShapeUsesThickness(profile.shape));
    thicknessBox->setVisible(mdl::archShapeUsesThickness(profile.shape));
  });
}

std::vector<DrawShapeToolExtensionPage*> createDrawShapeToolExtensionPages(
  MapDocument& document, DrawShapeToolParameters& parameters, QWidget* parent)
{
  auto result = DrawShapeToolExtensionKinds | std::views::transform([&](const auto kind) {
                  return createExtensionPage(kind, document, parameters, parent);
                })
                | kdl::ranges::to<std::vector>();

  // update all pages to reflect the current parameter values
  parameters.parametersDidChangeNotifier();

  return result;
}

} // namespace tb::ui
