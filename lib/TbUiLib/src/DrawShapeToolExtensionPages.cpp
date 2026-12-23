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
#include <QFormLayout>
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
#include "ui/PopupButton.h"
#include "ui/ViewConstants.h"

#include "kd/ranges/to.h"

#include <algorithm>
#include <array>
#include <iterator>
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
  StairStyle::Square,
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

using StairStepLayout = DrawShapeToolParameters::StairStepLayout;

int stairStepLayoutToIndex(const StairStepLayout layout)
{
  return layout == StairStepLayout::VerticalColumns ? 1 : 0;
}

StairStepLayout indexToStairStepLayout(const int index)
{
  return index == 1 ? StairStepLayout::VerticalColumns
                    : StairStepLayout::HorizontalLayers;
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

int addPopupRow(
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

int archPresetToIndex(const mdl::ArchPreset preset)
{
  const auto presets = mdl::allArchPresets();
  const auto it = std::ranges::find(presets, preset);
  return it != presets.end() ? int(std::distance(presets.begin(), it)) : 0;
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

  m_notifierConnection += m_parameters.parametersDidChangeNotifier.connect([=, this]() {
    const auto b = QSignalBlocker{axisComboBox};
    axisComboBox->setCurrentIndex(int(m_parameters.axis()));
  });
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

  auto* radiusModeButtonGroup = new QButtonGroup{this};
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
    const auto b1 = QSignalBlocker{numSidesBox};
    const auto b2 = QSignalBlocker{precisionBox};
    const auto b3 = QSignalBlocker{edgeAlignedCircleButton};
    const auto b4 = QSignalBlocker{vertexAlignedCircleButton};
    const auto b5 = QSignalBlocker{scalableCircleButton};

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

  m_notifierConnection += m_parameters.parametersDidChangeNotifier.connect([=, this]() {
    const auto b = QSignalBlocker{accuracyBox};
    accuracyBox->setValue(int(m_parameters.accuracy()));
  });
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
    const auto b = QSignalBlocker{numRingsBox};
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
    const auto b = QSignalBlocker{subdivisionsBox};
    subdivisionsBox->setValue(int(m_parameters.quadSphereSubdivisions()));
  });
}

DrawShapeToolStairsExtensionPage::DrawShapeToolStairsExtensionPage(
  MapDocument& document, DrawShapeToolParameters& parameters, QWidget* parent)
  : DrawShapeToolExtensionPage{parent}
  , m_parameters{parameters}
{
  auto* styleLabel = new QLabel{tr("Style: ")};
  auto* styleComboBox = new QComboBox{};
  styleComboBox->addItems({tr("Square"), tr("Spiral"), tr("Alien")});
  styleComboBox->setObjectName("stairStyleComboBox");
  styleComboBox->setToolTip(tr("Plan-view stair shape"));
  styleLabel->setToolTip(styleComboBox->toolTip());

  auto* stepHeightLabel = new QLabel{tr("Step Height: ")};
  auto* stepHeightBox = new QDoubleSpinBox{};
  stepHeightBox->setRange(1.0, 1024.0);
  stepHeightBox->setDecimals(0);

  auto* directionLabel = new QLabel{tr("Direction: ")};
  auto* directionComboBox = new QComboBox{};
  directionComboBox->addItems({tr("+X"), tr("-X"), tr("+Y"), tr("-Y")});

  auto* stepLayoutLabel = new QLabel{tr("Layers: ")};
  auto* stepLayoutComboBox = new QComboBox{};
  stepLayoutComboBox->addItems({tr("Horizontal Layers"), tr("Vertical Columns")});
  stepLayoutComboBox->setObjectName("stairStepLayoutComboBox");
  stepLayoutComboBox->setToolTip(
    tr("How solid stairs are decomposed into brushes (disabled when Free-Floating is "
       "checked)"));
  stepLayoutLabel->setToolTip(stepLayoutComboBox->toolTip());

  auto* floatingCheckBox = new QCheckBox{tr("Free-Floating")};
  floatingCheckBox->setObjectName("stairFloatingCheckBox");
  floatingCheckBox->setToolTip(
    tr("Build each step as an independent floating slab of the specified thickness"));

  auto* enclosedCheckBox = new QCheckBox{tr("Enclosed")};
  enclosedCheckBox->setObjectName("stairEnclosedCheckBox");
  enclosedCheckBox->setToolTip(
    tr("Add full-height solid side walls along the stair edges, leaving only the bottom "
       "entry and top exit open"));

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
    styleComboBox,
    QOverload<int>::of(&QComboBox::currentIndexChanged),
    this,
    [&](const auto index) { m_parameters.setStairStyle(indexToStairStyle(index)); });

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
    stepLayoutComboBox,
    QOverload<int>::of(&QComboBox::currentIndexChanged),
    this,
    [&](const auto index) {
      m_parameters.setStairStepLayout(indexToStairStepLayout(index));
    });

  connect(floatingCheckBox, &QCheckBox::toggled, this, [&](const auto floating) {
    m_parameters.setStairFloating(floating);
  });

  connect(enclosedCheckBox, &QCheckBox::toggled, this, [&](const auto enclosed) {
    m_parameters.setStairEnclosed(enclosed);
  });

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

  addWidget(styleLabel);
  addWidget(styleComboBox);
  addWidget(stepHeightLabel);
  addWidget(stepHeightBox);
  addWidget(directionLabel);
  addWidget(directionComboBox);
  addWidget(stepLayoutLabel);
  addWidget(stepLayoutComboBox);
  addWidget(floatingCheckBox);
  addWidget(enclosedCheckBox);
  addWidget(thicknessWidget);
  addWidget(turnWidget);
  addWidget(turnDirectionWidget);
  addWidget(stepShapeWidget);
  addWidget(innerRadiusWidget);
  addWidget(alienDepthWidget);
  addWidget(alienSegmentsWidget);
  addApplyButton(document);

  m_notifierConnection += m_parameters.parametersDidChangeNotifier.connect([=, this]() {
    const auto b1 = QSignalBlocker{styleComboBox};
    const auto b2 = QSignalBlocker{stepHeightBox};
    const auto b3 = QSignalBlocker{directionComboBox};
    const auto b4 = QSignalBlocker{stepLayoutComboBox};
    const auto b5 = QSignalBlocker{floatingCheckBox};
    const auto bEnclosed = QSignalBlocker{enclosedCheckBox};
    const auto b6 = QSignalBlocker{thicknessBox};
    const auto b7 = QSignalBlocker{turnBox};
    const auto b8 = QSignalBlocker{turnDirectionComboBox};
    const auto b9 = QSignalBlocker{stepShapeComboBox};
    const auto b10 = QSignalBlocker{innerRadiusBox};
    const auto b11 = QSignalBlocker{alienDepthBox};
    const auto b12 = QSignalBlocker{alienSegmentsBox};

    const auto style = m_parameters.stairStyle();
    const auto floating = m_parameters.stairFloating();

    styleComboBox->setCurrentIndex(stairStyleToIndex(style));
    stepHeightBox->setValue(std::max(1.0, std::abs(m_parameters.stepHeight())));
    directionComboBox->setCurrentIndex(
      int(stairDirectionToIndex(m_parameters.stairDirection())));
    stepLayoutComboBox->setCurrentIndex(
      stairStepLayoutToIndex(m_parameters.stairStepLayout()));
    const bool rotatedBlocksSolid =
      style == StairStyle::Spiral
      && m_parameters.spiralStepShape() == SpiralStepShape::RotatedBlocks;
    stepLayoutComboBox->setEnabled(!floating && !rotatedBlocksSolid);
    stepLayoutComboBox->setToolTip(
      rotatedBlocksSolid
        ? tr("Rotated spiral blocks always build solid columns unless Free-Floating is enabled")
        : tr("Choose whether solid stairs are built as Horizontal Layers or Vertical Columns"));
    floatingCheckBox->setChecked(floating);
    enclosedCheckBox->setChecked(m_parameters.stairEnclosed());

    thicknessWidget->setVisible(floating);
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

DrawShapeToolArchShapeExtensionPage::DrawShapeToolArchShapeExtensionPage(
  MapDocument& document, DrawShapeToolParameters& parameters, QWidget* parent)
  : DrawShapeToolCircularShapeExtensionPage{parameters, parent}
  , m_parameters{parameters}
{
  const auto presets = mdl::allArchPresets();

  auto* presetLabel = new QLabel{tr("Preset: ")};
  auto* presetComboBox = new QComboBox{};
  presetComboBox->setObjectName("archPresetComboBox");
  presetComboBox->setToolTip(tr("Select an architectural arch preset"));
  presetLabel->setToolTip(presetComboBox->toolTip());
  for (const auto preset : presets)
  {
    const auto name = mdl::archPresetDisplayName(preset);
    presetComboBox->addItem(
      QString::fromUtf8(name.data(), static_cast<qsizetype>(name.size())));
  }

  auto* thicknessLabel = new QLabel{tr("Thickness: ")};
  auto* thicknessBox = new QDoubleSpinBox{};
  thicknessBox->setRange(1.0, 1024.0);

  auto* spandrelCheckBox = new QCheckBox{tr("Spandrel")};
  auto* keystoneCheckBox = new QCheckBox{tr("Keystone")};
  keystoneCheckBox->setObjectName("archKeystone");
  keystoneCheckBox->setToolTip(
    tr("Add an independent proud central keystone brush at the crown"));

  // Compact Options... popup button holding all composable modifiers and fine-tuning
  auto* optionsButton = new PopupButton{tr("Options...")};
  optionsButton->setObjectName("archOptionsButton");
  auto* popupWindow = optionsButton->GetPopupWindow();
  auto* popupForm = new QFormLayout{popupWindow};
  popupForm->setContentsMargins(
    LayoutConstants::WideHMargin,
    LayoutConstants::WideVMargin,
    LayoutConstants::WideHMargin,
    LayoutConstants::WideVMargin);
  popupForm->setHorizontalSpacing(LayoutConstants::WideHMargin);
  popupForm->setVerticalSpacing(LayoutConstants::NarrowVMargin);

  const auto degree = QString{QChar{0x00B0}};

  auto* lobesBox = new QSpinBox{popupWindow};
  lobesBox->setObjectName("archLobes");
  lobesBox->setRange(0, 24);
  lobesBox->setSpecialValueText(tr("Off"));
  const int lobesRow = addPopupRow(
    *popupForm,
    popupWindow,
    tr("Lobes:"),
    lobesBox,
    tr("Number of cusped lobes along the intrados (0 = off, 3 = trefoil, 5 = "
       "cinquefoil, 7+ = multifoil)"));

  auto* lobeDepthBox = new QDoubleSpinBox{popupWindow};
  lobeDepthBox->setObjectName("archLobeDepth");
  lobeDepthBox->setRange(10.0, 100.0);
  lobeDepthBox->setDecimals(0);
  lobeDepthBox->setSuffix(tr("%"));
  const int lobeDepthRow = addPopupRow(
    *popupForm,
    popupWindow,
    tr("Lobe Depth:"),
    lobeDepthBox,
    tr("How deep each scalloped lobe cuts into the opening"));

  auto* shouldersBox = new QDoubleSpinBox{popupWindow};
  shouldersBox->setObjectName("archShoulders");
  shouldersBox->setRange(0.0, 100.0);
  shouldersBox->setDecimals(0);
  shouldersBox->setSuffix(tr("%"));
  const int shouldersRow = addPopupRow(
    *popupForm,
    popupWindow,
    tr("Shoulders:"),
    shouldersBox,
    tr("Inward corbel/rounded shoulder brackets at the springing"));

  auto* drapingBox = new QDoubleSpinBox{popupWindow};
  drapingBox->setObjectName("archDraping");
  drapingBox->setRange(0.0, 100.0);
  drapingBox->setDecimals(0);
  drapingBox->setSuffix(tr("%"));
  const int drapingRow = addPopupRow(
    *popupForm,
    popupWindow,
    tr("Draping:"),
    drapingBox,
    tr("Concave curtain drape sweeping along the flanks"));

  auto* drapeStepsBox = new QSpinBox{popupWindow};
  drapeStepsBox->setObjectName("archDrapeSteps");
  drapeStepsBox->setRange(1, 3);
  const int drapeStepsRow = addPopupRow(
    *popupForm,
    popupWindow,
    tr("Drape Steps:"),
    drapeStepsBox,
    tr("Number of stepped curtain drapes per side (1 = Draped, 2 = Stepped Draped)"));

  auto* keelBox = new QDoubleSpinBox{popupWindow};
  keelBox->setObjectName("archKeel");
  keelBox->setRange(0.0, 100.0);
  keelBox->setDecimals(0);
  keelBox->setSuffix(tr("%"));
  const int keelRow = addPopupRow(
    *popupForm,
    popupWindow,
    tr("Keel:"),
    keelBox,
    tr("Lower convex haunch transitioning into straight converging keel slopes"));

  auto* ogeeBox = new QDoubleSpinBox{popupWindow};
  ogeeBox->setObjectName("archOgee");
  ogeeBox->setRange(-100.0, 100.0);
  ogeeBox->setDecimals(0);
  ogeeBox->setSuffix(tr("%"));
  const int ogeeRow = addPopupRow(
    *popupForm,
    popupWindow,
    tr("Ogee:"),
    ogeeBox,
    tr("Positive = Ogee, Negative = Reverse Ogee"));

  auto* keystoneSizeBox = new QDoubleSpinBox{popupWindow};
  keystoneSizeBox->setObjectName("archKeystoneSize");
  keystoneSizeBox->setRange(5.0, 40.0);
  keystoneSizeBox->setDecimals(0);
  keystoneSizeBox->setSuffix(tr("%"));
  const int keystoneSizeRow = addPopupRow(
    *popupForm,
    popupWindow,
    tr("Keystone Size:"),
    keystoneSizeBox,
    tr("Angular width and proud crown rise of the central keystone"));

  auto* closingBox = new QDoubleSpinBox{popupWindow};
  closingBox->setObjectName("archClosing");
  closingBox->setRange(0.0, 60.0);
  closingBox->setDecimals(0);
  closingBox->setSuffix(degree);
  const int closingRow = addPopupRow(
    *popupForm,
    popupWindow,
    tr("Closing:"),
    closingBox,
    tr("Horseshoe undercut angle below the widest point"));

  auto* batteredJambsCheck = new QCheckBox{tr("Battered Jambs"), popupWindow};
  batteredJambsCheck->setObjectName("archBatteredJambs");
  const int batteredJambsRow = addPopupRow(
    *popupForm,
    popupWindow,
    QString{},
    batteredJambsCheck,
    tr("Slope horseshoe lower jambs inward (Regular Horseshoe) instead of rounding back"));

  auto* sharpnessBox = new QDoubleSpinBox{popupWindow};
  sharpnessBox->setObjectName("archSharpness");
  sharpnessBox->setRange(0.50, 3.00);
  sharpnessBox->setSingleStep(0.05);
  sharpnessBox->setDecimals(2);
  const int sharpnessRow = addPopupRow(
    *popupForm,
    popupWindow,
    tr("Sharpness:"),
    sharpnessBox,
    tr("Pointed arch radius share: < 0.8 Depressed, 1.0 Equilateral, 2.0+ Acute/Lancet"));

  auto* flatnessBox = new QDoubleSpinBox{popupWindow};
  flatnessBox->setObjectName("archFlatness");
  flatnessBox->setRange(0.0, 100.0);
  flatnessBox->setDecimals(0);
  flatnessBox->setSuffix(tr("%"));
  const int flatnessRow = addPopupRow(
    *popupForm,
    popupWindow,
    tr("Flatness:"),
    flatnessBox,
    tr("Basket/Tudor crown flatness or Segmental sagitta flattening"));

  auto* rampantBox = new QDoubleSpinBox{popupWindow};
  rampantBox->setObjectName("archRampant");
  rampantBox->setRange(-50.0, 50.0);
  rampantBox->setDecimals(0);
  rampantBox->setSuffix(tr("%"));
  const int rampantRow = addPopupRow(
    *popupForm,
    popupWindow,
    tr("Rampant:"),
    rampantBox,
    tr("Asymmetric left/right springing elevation"));

  auto* florentineBox = new QDoubleSpinBox{popupWindow};
  florentineBox->setObjectName("archFlorentine");
  florentineBox->setRange(0.0, 100.0);
  florentineBox->setDecimals(0);
  florentineBox->setSuffix(tr("%"));
  const int florentineRow = addPopupRow(
    *popupForm,
    popupWindow,
    tr("Florentine:"),
    florentineBox,
    tr("Pointed outer extrados rising above a rounded intrados"));

  auto* sillHeightBox = new QDoubleSpinBox{popupWindow};
  sillHeightBox->setObjectName("archSillHeight");
  sillHeightBox->setRange(0.0, 1024.0);
  sillHeightBox->setDecimals(2);
  const int sillHeightRow = addPopupRow(
    *popupForm,
    popupWindow,
    tr("Sill Height:"),
    sillHeightBox,
    tr("Height of the flat curb step at the bottom of the Moon Gate (0 = flush walk-through)"));

  auto* flareHeightBox = new QDoubleSpinBox{popupWindow};
  flareHeightBox->setObjectName("archFlareHeight");
  flareHeightBox->setRange(0.0, 1024.0);
  flareHeightBox->setDecimals(2);
  const int flareHeightRow = addPopupRow(
    *popupForm,
    popupWindow,
    tr("Flare Height:"),
    flareHeightBox,
    tr("Upward eave rise at the cantilevered tips of the flared lintel"));

  auto* flareLengthBox = new QDoubleSpinBox{popupWindow};
  flareLengthBox->setObjectName("archFlareLength");
  flareLengthBox->setRange(0.0, 1024.0);
  flareLengthBox->setDecimals(2);
  const int flareLengthRow = addPopupRow(
    *popupForm,
    popupWindow,
    tr("Flare Length:"),
    flareLengthBox,
    tr("Cantilevered eave length on each side of the flared lintel"));

  const auto applyPresetIndex = [this](const int index) {
    const auto all = mdl::allArchPresets();
    if (index >= 0 && size_t(index) < all.size())
    {
      m_parameters.setArchPreset(all[size_t(index)]);
    }
  };
  connect(
    presetComboBox, QOverload<int>::of(&QComboBox::activated), this, applyPresetIndex);
  connect(
    presetComboBox,
    QOverload<int>::of(&QComboBox::currentIndexChanged),
    this,
    applyPresetIndex);

  connect(
    thicknessBox,
    QOverload<double>::of(&QDoubleSpinBox::valueChanged),
    this,
    [this](const double thickness) { m_parameters.setThickness(thickness); });

  connect(spandrelCheckBox, &QCheckBox::toggled, this, [this](const bool createSpandrel) {
    m_parameters.setCreateSpandrel(createSpandrel);
  });

  connect(keystoneCheckBox, &QCheckBox::toggled, this, [this](const bool checked) {
    auto profile = m_parameters.archProfile();
    profile.keystone = checked;
    m_parameters.setArchProfile(std::move(profile));
  });

  const auto bindDouble = [&](QDoubleSpinBox* box, double mdl::ArchProfile::* member) {
    connect(
      box,
      QOverload<double>::of(&QDoubleSpinBox::valueChanged),
      this,
      [this, member](const double value) {
        auto profile = m_parameters.archProfile();
        profile.*member = value;
        m_parameters.setArchProfile(std::move(profile));
      });
  };
  const auto bindCount = [&](QSpinBox* box, size_t mdl::ArchProfile::* member) {
    connect(
      box,
      QOverload<int>::of(&QSpinBox::valueChanged),
      this,
      [this, member](const int value) {
        auto profile = m_parameters.archProfile();
        profile.*member = size_t(std::max(0, value));
        m_parameters.setArchProfile(std::move(profile));
      });
  };

  connect(
    lobesBox,
    QOverload<int>::of(&QSpinBox::valueChanged),
    this,
    [this, lobesBox](const int value) {
      auto profile = m_parameters.archProfile();
      const int prev = int(profile.lobes);
      int snapped = std::max(0, value);
      if (snapped > 0 && snapped < 3)
      {
        snapped = prev < 3 ? 3 : 0;
        const auto blocker = QSignalBlocker{lobesBox};
        lobesBox->setValue(snapped);
      }
      profile.lobes = size_t(snapped);
      m_parameters.setArchProfile(std::move(profile));
    });
  bindDouble(lobeDepthBox, &mdl::ArchProfile::lobeDepth);
  bindDouble(shouldersBox, &mdl::ArchProfile::shoulders);
  bindDouble(drapingBox, &mdl::ArchProfile::draping);
  bindCount(drapeStepsBox, &mdl::ArchProfile::drapeSteps);
  bindDouble(keelBox, &mdl::ArchProfile::keel);
  bindDouble(ogeeBox, &mdl::ArchProfile::ogee);
  bindDouble(keystoneSizeBox, &mdl::ArchProfile::keystoneSize);
  bindDouble(closingBox, &mdl::ArchProfile::closing);
  connect(batteredJambsCheck, &QCheckBox::toggled, this, [this](const bool checked) {
    auto profile = m_parameters.archProfile();
    profile.batteredJambs = checked;
    m_parameters.setArchProfile(std::move(profile));
  });
  bindDouble(sharpnessBox, &mdl::ArchProfile::sharpness);
  bindDouble(flatnessBox, &mdl::ArchProfile::flatness);
  bindDouble(rampantBox, &mdl::ArchProfile::rampant);
  bindDouble(florentineBox, &mdl::ArchProfile::florentine);
  bindDouble(sillHeightBox, &mdl::ArchProfile::sillHeight);
  bindDouble(flareHeightBox, &mdl::ArchProfile::flareHeight);
  bindDouble(flareLengthBox, &mdl::ArchProfile::flareLength);

  addWidget(presetLabel);
  addWidget(presetComboBox);
  addWidget(thicknessLabel);
  addWidget(thicknessBox);
  addWidget(spandrelCheckBox);
  addWidget(keystoneCheckBox);
  addWidget(optionsButton);
  addApplyButton(document);

  m_notifierConnection += m_parameters.parametersDidChangeNotifier.connect([=, this]() {
    const auto bPreset = QSignalBlocker{presetComboBox};
    const auto bThick = QSignalBlocker{thicknessBox};
    const auto bSpandrel = QSignalBlocker{spandrelCheckBox};
    const auto bKeystone = QSignalBlocker{keystoneCheckBox};
    const auto bLobes = QSignalBlocker{lobesBox};
    const auto bLobeDepth = QSignalBlocker{lobeDepthBox};
    const auto bShoulders = QSignalBlocker{shouldersBox};
    const auto bDraping = QSignalBlocker{drapingBox};
    const auto bDrapeSteps = QSignalBlocker{drapeStepsBox};
    const auto bKeel = QSignalBlocker{keelBox};
    const auto bOgee = QSignalBlocker{ogeeBox};
    const auto bKeySize = QSignalBlocker{keystoneSizeBox};
    const auto bClosing = QSignalBlocker{closingBox};
    const auto bBattered = QSignalBlocker{batteredJambsCheck};
    const auto bSharp = QSignalBlocker{sharpnessBox};
    const auto bFlat = QSignalBlocker{flatnessBox};
    const auto bRamp = QSignalBlocker{rampantBox};
    const auto bFlor = QSignalBlocker{florentineBox};
    const auto bSill = QSignalBlocker{sillHeightBox};
    const auto bFlareH = QSignalBlocker{flareHeightBox};
    const auto bFlareL = QSignalBlocker{flareLengthBox};

    const auto& profile = m_parameters.archProfile();
    presetComboBox->setCurrentIndex(archPresetToIndex(profile.preset));
    thicknessBox->setValue(m_parameters.thickness());
    spandrelCheckBox->setChecked(m_parameters.createSpandrel());
    keystoneCheckBox->setChecked(profile.keystone);

    lobesBox->setValue(int(profile.lobes));
    lobeDepthBox->setValue(profile.lobeDepth);
    lobeDepthBox->setEnabled(profile.lobes >= 3);
    shouldersBox->setValue(profile.shoulders);
    drapingBox->setValue(profile.draping);
    drapeStepsBox->setValue(int(profile.drapeSteps));
    drapeStepsBox->setEnabled(profile.draping > 0.0);
    keelBox->setValue(profile.keel);
    ogeeBox->setValue(profile.ogee);
    keystoneSizeBox->setValue(profile.keystoneSize);
    keystoneSizeBox->setEnabled(profile.keystone);

    closingBox->setValue(profile.closing);
    batteredJambsCheck->setChecked(profile.batteredJambs);
    batteredJambsCheck->setEnabled(mdl::archProfileUsesBatteredJambs(profile));
    sharpnessBox->setValue(profile.sharpness);
    flatnessBox->setValue(profile.flatness);
    rampantBox->setValue(profile.rampant);
    florentineBox->setValue(profile.florentine);
    sillHeightBox->setValue(profile.sillHeight);
    flareHeightBox->setValue(profile.flareHeight);
    flareLengthBox->setValue(profile.flareLength);

    const bool isMoonGate = profile.baseCurve == mdl::ArchBaseCurve::MoonGate;
    const bool isFlaredLintel = profile.baseCurve == mdl::ArchBaseCurve::FlaredLintel;
    const bool isStandard = !isMoonGate && !isFlaredLintel;

    spandrelCheckBox->setVisible(mdl::archProfileUsesSpandrel(profile));
    thicknessLabel->setVisible(mdl::archProfileUsesThickness(profile));
    thicknessBox->setVisible(mdl::archProfileUsesThickness(profile));

    popupForm->setRowVisible(lobesRow, !isFlaredLintel);
    popupForm->setRowVisible(lobeDepthRow, !isFlaredLintel);
    popupForm->setRowVisible(shouldersRow, isStandard);
    popupForm->setRowVisible(drapingRow, isStandard);
    popupForm->setRowVisible(drapeStepsRow, isStandard);
    popupForm->setRowVisible(keelRow, isStandard);
    popupForm->setRowVisible(ogeeRow, isStandard);
    popupForm->setRowVisible(keystoneSizeRow, true);

    popupForm->setRowVisible(closingRow, mdl::archProfileUsesClosing(profile));
    popupForm->setRowVisible(
      batteredJambsRow, mdl::archProfileUsesBatteredJambs(profile));
    popupForm->setRowVisible(sharpnessRow, mdl::archProfileUsesSharpness(profile));
    popupForm->setRowVisible(flatnessRow, mdl::archProfileUsesFlatness(profile));
    popupForm->setRowVisible(rampantRow, isStandard);
    popupForm->setRowVisible(florentineRow, isStandard);
    popupForm->setRowVisible(sillHeightRow, isMoonGate);
    popupForm->setRowVisible(flareHeightRow, isFlaredLintel);
    popupForm->setRowVisible(flareLengthRow, isFlaredLintel);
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
