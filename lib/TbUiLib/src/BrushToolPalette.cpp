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
#include "ui/SpinBoxFocusReturnFilter.h"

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
#include "ui/ClipTool.h"
#include "ui/CurveShapeTool.h"
#include "ui/DrawShapeToolExtensionManager.h"
#include "ui/DrawShapeToolParameters.h"
#include "ui/ImageUtils.h"
#include "ui/MapDocument.h"
#include "ui/MapViewToolBox.h"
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

constexpr size_t CurveSlotIndex = BrushShapeSpecs.size();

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
  StairStyle::Square,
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
  return it != SpiralStepShapes.end()
           ? static_cast<int>(it - SpiralStepShapes.begin())
           : 0;
}

SpiralStepShape indexToSpiralStepShape(const int index)
{
  const auto clamped = static_cast<size_t>(std::max(index, 0));
  return SpiralStepShapes[std::min(clamped, SpiralStepShapes.size() - 1u)];
}

int archPresetToIndex(const mdl::ArchPreset preset)
{
  const auto presets = mdl::allArchPresets();
  const auto it = std::ranges::find(presets, preset);
  return it != presets.end() ? static_cast<int>(std::distance(presets.begin(), it)) : 0;
}

QWidget* makeInlinePair(QWidget* parent, QWidget* first, QWidget* second)
{
  auto* container = new QWidget{parent};
  auto* layout = new QHBoxLayout{container};
  layout->setContentsMargins(0, 0, 0, 0);
  layout->setSpacing(LayoutConstants::NarrowHMargin);
  layout->addWidget(first);
  layout->addWidget(second);
  return container;
}

void updateParamStackPagePolicies(QStackedWidget* paramStack)
{
  if (!paramStack)
  {
    return;
  }

  const int currentIdx = paramStack->currentIndex();
  for (int i = 0; i < paramStack->count(); ++i)
  {
    if (auto* page = paramStack->widget(i))
    {
      const auto vPolicy =
        (i == currentIdx) ? QSizePolicy::Preferred : QSizePolicy::Ignored;
      page->setSizePolicy(QSizePolicy::Preferred, vPolicy);
    }
  }
  paramStack->updateGeometry();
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

BrushToolPalette::BrushToolPalette(
  MapDocument& document, MapViewToolBox& toolBox, QWidget* parent)
  : QWidget{parent}
  , m_document{document}
  , m_tool{toolBox.assembleBrushTool()}
  , m_toolBox{&toolBox}
  , m_curveTool{&toolBox.curveShapeTool()}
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

QToolButton* BrushToolPalette::curveButton() const
{
  return m_shapeButtons[CurveSlotIndex];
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
      m_showingCurveSlot = false;
      m_tool.setShapeKind(kind);
      if (m_toolBox && !m_toolBox->assembleBrushToolActive() && !m_toolBox->dragging())
      {
        m_toolBox->toggleTool(m_toolBox->assembleBrushTool());
      }
      syncFromTool();
      emit requestMapViewFocus();
    });

    shapeGrid->addWidget(btn, static_cast<int>(i / 3u), static_cast<int>(i % 3u));
    m_shapeButtons[i] = btn;
  }

  {
    auto* curveBtn = new QToolButton{shapesGroup};
    curveBtn->setObjectName("curveShapeButton");
    curveBtn->setText(tr("Curve"));
    curveBtn->setToolTip(tr(
      "Click to place curve points (tracks along brushes when a brush is selected); "
      "Shift+Drag to extrude"));
    curveBtn->setIcon(loadSVGIcon("CurveShapeTool.svg"));
    curveBtn->setIconSize(QSize{20, 20});
    curveBtn->setToolButtonStyle(Qt::ToolButtonTextUnderIcon);
    curveBtn->setCheckable(true);
    curveBtn->setAutoRaise(true);
    curveBtn->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    curveBtn->setFocusPolicy(Qt::NoFocus);
    curveBtn->setEnabled(m_curveTool != nullptr);

    connect(curveBtn, &QToolButton::clicked, this, [this]() {
      m_showingCurveSlot = true;
      if (m_toolBox && !m_toolBox->curveShapeToolActive())
      {
        m_toolBox->toggleCurveShapeTool();
      }
      syncFromTool();
      emit requestMapViewFocus();
    });

    shapeGrid->addWidget(
      curveBtn,
      static_cast<int>(CurveSlotIndex / 3u),
      static_cast<int>(CurveSlotIndex % 3u));
    m_shapeButtons[CurveSlotIndex] = curveBtn;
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

    m_stairStyleCombo = new QComboBox{page};
    m_stairStyleCombo->setObjectName("stairStyleComboBox");
    m_stairStyleCombo->setFocusPolicy(Qt::NoFocus);
    m_stairStyleCombo->addItems({tr("Square"), tr("Spiral"), tr("Alien")});

    m_stairStepHeightSpin = new QDoubleSpinBox{page};
    m_stairStepHeightSpin->setRange(1.0, 1024.0);
    m_stairStepHeightSpin->setDecimals(0);

    m_stairDirCombo = new QComboBox{page};
    m_stairDirCombo->setFocusPolicy(Qt::NoFocus);
    m_stairDirCombo->addItems({"+X", "-X", "+Y", "-Y"});

    m_stairStepLayoutCombo = new QComboBox{page};
    m_stairStepLayoutCombo->setObjectName("stairStepLayoutComboBox");
    m_stairStepLayoutCombo->setFocusPolicy(Qt::NoFocus);
    m_stairStepLayoutCombo->addItems({tr("Horizontal Layers"), tr("Vertical Columns")});

    m_stairFloatingCheck = new QCheckBox{tr("Free-Floating"), page};
    m_stairFloatingCheck->setObjectName("stairFloatingCheckBox");
    m_stairFloatingCheck->setFocusPolicy(Qt::NoFocus);
    m_stairFloatingCheck->setToolTip(
      tr("Build each step as an independent floating slab of the specified thickness"));

    m_stairEnclosedCheck = new QCheckBox{tr("Enclosed"), page};
    m_stairEnclosedCheck->setObjectName("stairEnclosedCheckBox");
    m_stairEnclosedCheck->setFocusPolicy(Qt::NoFocus);
    m_stairEnclosedCheck->setToolTip(
      tr("Add full-height solid side walls along the stair edges, leaving only the "
         "bottom entry and top exit open"));

    addLabeledRow(*form, page, tr("Style"), m_stairStyleCombo, tr("Plan-view stair shape"));
    form->addRow(tr("Step Height"), m_stairStepHeightSpin);
    form->addRow(tr("Direction"), m_stairDirCombo);
    addLabeledRow(
      *form,
      page,
      tr("Layers"),
      m_stairStepLayoutCombo,
      tr("How solid stairs are decomposed into brushes (disabled when Free-Floating is "
         "checked)"));
    form->addRow(makeInlinePair(page, m_stairFloatingCheck, m_stairEnclosedCheck));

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
      m_stairStyleCombo,
      QOverload<int>::of(&QComboBox::currentIndexChanged),
      this,
      [this](const int idx) {
        m_tool.extensionManager().parameters().setStairStyle(indexToStairStyle(idx));
        emit requestMapViewFocus();
      });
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
      m_stairStepLayoutCombo,
      QOverload<int>::of(&QComboBox::currentIndexChanged),
      this,
      [this](const int idx) {
        m_tool.extensionManager().parameters().setStairStepLayout(
          indexToStairStepLayout(idx));
        emit requestMapViewFocus();
      });
    connect(
      m_stairFloatingCheck, &QCheckBox::toggled, this, [this](const bool floating) {
        m_tool.extensionManager().parameters().setStairFloating(floating);
        emit requestMapViewFocus();
      });
    connect(
      m_stairEnclosedCheck, &QCheckBox::toggled, this, [this](const bool enclosed) {
        m_tool.extensionManager().parameters().setStairEnclosed(enclosed);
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
    auto* page = new QGroupBox{tr("Arch Parameters"), m_paramStack};
    auto* form = new QFormLayout{page};
    m_archForm = form;

    m_archAxisCombo = createAxisCombo(page);
    m_archSidesSpin = new QSpinBox{page};
    m_archSidesSpin->setRange(3, 96);
    m_archCircleModeCombo = createCircleModeCombo(page);

    m_archPresetCombo = new QComboBox{page};
    m_archPresetCombo->setObjectName("archPresetComboBox");
    m_archPresetCombo->setFocusPolicy(Qt::NoFocus);
    for (const auto preset : mdl::allArchPresets())
    {
      const auto name = mdl::archPresetDisplayName(preset);
      m_archPresetCombo->addItem(
        QString::fromUtf8(name.data(), static_cast<qsizetype>(name.size())));
    }

    m_archThicknessSpin = new QDoubleSpinBox{page};
    m_archThicknessSpin->setRange(1.0, 1024.0);
    m_archThicknessSpin->setDecimals(2);

    m_archSpandrelCheck = new QCheckBox{tr("Spandrel"), page};
    m_archSpandrelCheck->setFocusPolicy(Qt::NoFocus);

    addLabeledRow(
      *form,
      page,
      tr("Preset"),
      m_archPresetCombo,
      tr("Select an architectural arch preset"));
    form->addRow(tr("Axis"), m_archAxisCombo);
    form->addRow(tr("Sides"), m_archSidesSpin);
    form->addRow(tr("Alignment"), m_archCircleModeCombo);
    form->addRow(tr("Thickness"), m_archThicknessSpin);
    m_archThicknessRow = form->rowCount() - 1;
    form->addRow(m_archSpandrelCheck);
    m_archSpandrelRow = form->rowCount() - 1;

    const auto degree = QString{QChar{0x00B0}};

    m_archKeystoneCheck = new QCheckBox{tr("Enable"), page};
    m_archKeystoneCheck->setObjectName("archKeystone");
    m_archKeystoneCheck->setFocusPolicy(Qt::NoFocus);
    m_archKeystoneSizeSpin = new QDoubleSpinBox{page};
    m_archKeystoneSizeSpin->setObjectName("archKeystoneSize");
    m_archKeystoneSizeSpin->setRange(5.0, 40.0);
    m_archKeystoneSizeSpin->setDecimals(0);
    m_archKeystoneSizeSpin->setSuffix(tr("%"));
    m_archKeystoneRow = addLabeledRow(
      *form,
      page,
      tr("Keystone"),
      makeInlinePair(page, m_archKeystoneCheck, m_archKeystoneSizeSpin),
      tr("Add an independent proud central keystone brush at the crown"));

    m_archLobesSpin = new QSpinBox{page};
    m_archLobesSpin->setObjectName("archLobes");
    m_archLobesSpin->setRange(0, 24);
    m_archLobesSpin->setSpecialValueText(tr("Off"));
    m_archLobeDepthSpin = new QDoubleSpinBox{page};
    m_archLobeDepthSpin->setObjectName("archLobeDepth");
    m_archLobeDepthSpin->setRange(10.0, 100.0);
    m_archLobeDepthSpin->setDecimals(0);
    m_archLobeDepthSpin->setSuffix(tr("%"));
    m_archLobesRow = addLabeledRow(
      *form,
      page,
      tr("Lobes"),
      makeInlinePair(page, m_archLobesSpin, m_archLobeDepthSpin),
      tr("Number of cusped lobes along the intrados (0 = off) and lobe depth"));

    m_archShouldersSpin = new QDoubleSpinBox{page};
    m_archShouldersSpin->setObjectName("archShoulders");
    m_archShouldersSpin->setRange(0.0, 100.0);
    m_archShouldersSpin->setDecimals(0);
    m_archShouldersSpin->setSuffix(tr("%"));
    m_archShouldersRow = addLabeledRow(
      *form,
      page,
      tr("Shoulders"),
      m_archShouldersSpin,
      tr("Inward corbel/rounded shoulder brackets at the springing"));

    m_archDrapingSpin = new QDoubleSpinBox{page};
    m_archDrapingSpin->setObjectName("archDraping");
    m_archDrapingSpin->setRange(0.0, 100.0);
    m_archDrapingSpin->setDecimals(0);
    m_archDrapingSpin->setSuffix(tr("%"));
    m_archDrapeStepsSpin = new QSpinBox{page};
    m_archDrapeStepsSpin->setObjectName("archDrapeSteps");
    m_archDrapeStepsSpin->setRange(1, 3);
    m_archDrapingRow = addLabeledRow(
      *form,
      page,
      tr("Draping"),
      makeInlinePair(page, m_archDrapingSpin, m_archDrapeStepsSpin),
      tr("Concave curtain drape sweeping along the flanks and number of steps"));

    m_archKeelSpin = new QDoubleSpinBox{page};
    m_archKeelSpin->setObjectName("archKeel");
    m_archKeelSpin->setRange(0.0, 100.0);
    m_archKeelSpin->setDecimals(0);
    m_archKeelSpin->setSuffix(tr("%"));
    m_archKeelRow = addLabeledRow(
      *form,
      page,
      tr("Keel"),
      m_archKeelSpin,
      tr("Lower convex haunch transitioning into straight converging keel slopes"));

    m_archOgeeSpin = new QDoubleSpinBox{page};
    m_archOgeeSpin->setObjectName("archOgee");
    m_archOgeeSpin->setRange(-100.0, 100.0);
    m_archOgeeSpin->setDecimals(0);
    m_archOgeeSpin->setSuffix(tr("%"));
    m_archOgeeRow = addLabeledRow(
      *form,
      page,
      tr("Ogee"),
      m_archOgeeSpin,
      tr("Positive = Ogee, Negative = Reverse Ogee"));

    m_archClosingSpin = new QDoubleSpinBox{page};
    m_archClosingSpin->setObjectName("archClosing");
    m_archClosingSpin->setRange(0.0, 60.0);
    m_archClosingSpin->setDecimals(0);
    m_archClosingSpin->setSuffix(degree);
    m_archBatteredJambsCheck = new QCheckBox{tr("Battered"), page};
    m_archBatteredJambsCheck->setObjectName("archBatteredJambs");
    m_archBatteredJambsCheck->setFocusPolicy(Qt::NoFocus);
    m_archClosingRow = addLabeledRow(
      *form,
      page,
      tr("Closing"),
      makeInlinePair(page, m_archClosingSpin, m_archBatteredJambsCheck),
      tr("Horseshoe undercut angle below the widest point and inward-battered jambs"));

    m_archSharpnessSpin = new QDoubleSpinBox{page};
    m_archSharpnessSpin->setObjectName("archSharpness");
    m_archSharpnessSpin->setRange(0.50, 3.00);
    m_archSharpnessSpin->setSingleStep(0.05);
    m_archSharpnessSpin->setDecimals(2);
    m_archSharpnessRow = addLabeledRow(
      *form,
      page,
      tr("Sharpness"),
      m_archSharpnessSpin,
      tr("Pointed arch radius share: < 0.8 Depressed, 1.0 Equilateral, 2.0+ Acute/Lancet"));

    m_archFlatnessSpin = new QDoubleSpinBox{page};
    m_archFlatnessSpin->setObjectName("archFlatness");
    m_archFlatnessSpin->setRange(0.0, 100.0);
    m_archFlatnessSpin->setDecimals(0);
    m_archFlatnessSpin->setSuffix(tr("%"));
    m_archFlatnessRow = addLabeledRow(
      *form,
      page,
      tr("Flatness"),
      m_archFlatnessSpin,
      tr("Basket/Tudor crown flatness or Segmental sagitta flattening"));

    m_archRampantSpin = new QDoubleSpinBox{page};
    m_archRampantSpin->setObjectName("archRampant");
    m_archRampantSpin->setRange(-50.0, 50.0);
    m_archRampantSpin->setDecimals(0);
    m_archRampantSpin->setSuffix(tr("%"));
    m_archRampantRow = addLabeledRow(
      *form,
      page,
      tr("Rampant"),
      m_archRampantSpin,
      tr("Asymmetric left/right springing elevation"));

    m_archFlorentineSpin = new QDoubleSpinBox{page};
    m_archFlorentineSpin->setObjectName("archFlorentine");
    m_archFlorentineSpin->setRange(0.0, 100.0);
    m_archFlorentineSpin->setDecimals(0);
    m_archFlorentineSpin->setSuffix(tr("%"));
    m_archFlorentineRow = addLabeledRow(
      *form,
      page,
      tr("Florentine"),
      m_archFlorentineSpin,
      tr("Pointed outer extrados rising above a rounded intrados"));

    m_archSillHeightSpin = new QDoubleSpinBox{page};
    m_archSillHeightSpin->setObjectName("archSillHeight");
    m_archSillHeightSpin->setRange(0.0, 1024.0);
    m_archSillHeightSpin->setDecimals(2);
    m_archSillHeightRow = addLabeledRow(
      *form,
      page,
      tr("Sill Height"),
      m_archSillHeightSpin,
      tr("Height of the flat curb step at the bottom of the Moon Gate (0 = flush walk-through)"));

    m_archFlareHeightSpin = new QDoubleSpinBox{page};
    m_archFlareHeightSpin->setObjectName("archFlareHeight");
    m_archFlareHeightSpin->setRange(0.0, 1024.0);
    m_archFlareHeightSpin->setDecimals(2);
    m_archFlareHeightRow = addLabeledRow(
      *form,
      page,
      tr("Flare Height"),
      m_archFlareHeightSpin,
      tr("Upward eave rise at the cantilevered tips of the flared lintel"));

    m_archFlareLengthSpin = new QDoubleSpinBox{page};
    m_archFlareLengthSpin->setObjectName("archFlareLength");
    m_archFlareLengthSpin->setRange(0.0, 1024.0);
    m_archFlareLengthSpin->setDecimals(2);
    m_archFlareLengthRow = addLabeledRow(
      *form,
      page,
      tr("Flare Length"),
      m_archFlareLengthSpin,
      tr("Cantilevered eave length on each side of the flared lintel"));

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
    const auto applyPresetIndex = [this](const int idx) {
      const auto presets = mdl::allArchPresets();
      if (idx >= 0 && static_cast<size_t>(idx) < presets.size())
      {
        m_tool.extensionManager().parameters().setArchPreset(
          presets[static_cast<size_t>(idx)]);
      }
      emit requestMapViewFocus();
    };
    connect(
      m_archPresetCombo,
      QOverload<int>::of(&QComboBox::activated),
      this,
      applyPresetIndex);
    connect(
      m_archPresetCombo,
      QOverload<int>::of(&QComboBox::currentIndexChanged),
      this,
      applyPresetIndex);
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

    const auto bindArchDouble =
      [&](QDoubleSpinBox* spin, double mdl::ArchProfile::* member) {
        connect(
          spin,
          QOverload<double>::of(&QDoubleSpinBox::valueChanged),
          this,
          [this, member](const double val) {
            auto& params = m_tool.extensionManager().parameters();
            auto profile = params.archProfile();
            profile.*member = val;
            params.setArchProfile(std::move(profile));
          });
        new SpinBoxFocusReturnFilter{*spin, [this]() { emit requestMapViewFocus(); }};
      };
    const auto bindArchCount = [&](QSpinBox* spin, size_t mdl::ArchProfile::* member) {
      connect(
        spin,
        QOverload<int>::of(&QSpinBox::valueChanged),
        this,
        [this, member](const int val) {
          auto& params = m_tool.extensionManager().parameters();
          auto profile = params.archProfile();
          profile.*member = static_cast<size_t>(std::max(0, val));
          params.setArchProfile(std::move(profile));
        });
      new SpinBoxFocusReturnFilter{*spin, [this]() { emit requestMapViewFocus(); }};
    };

    connect(m_archKeystoneCheck, &QCheckBox::toggled, this, [this](const bool checked) {
      auto& params = m_tool.extensionManager().parameters();
      auto profile = params.archProfile();
      profile.keystone = checked;
      params.setArchProfile(std::move(profile));
      emit requestMapViewFocus();
    });
    bindArchDouble(m_archKeystoneSizeSpin, &mdl::ArchProfile::keystoneSize);
    connect(
      m_archLobesSpin,
      QOverload<int>::of(&QSpinBox::valueChanged),
      this,
      [this](const int val) {
        auto& params = m_tool.extensionManager().parameters();
        auto profile = params.archProfile();
        const int prev = static_cast<int>(profile.lobes);
        int snapped = std::max(0, val);
        if (snapped > 0 && snapped < 3)
        {
          snapped = prev < 3 ? 3 : 0;
          const QSignalBlocker blocker{m_archLobesSpin};
          m_archLobesSpin->setValue(snapped);
        }
        profile.lobes = static_cast<size_t>(snapped);
        params.setArchProfile(std::move(profile));
      });
    new SpinBoxFocusReturnFilter{
      *m_archLobesSpin, [this]() { emit requestMapViewFocus(); }};
    bindArchDouble(m_archLobeDepthSpin, &mdl::ArchProfile::lobeDepth);
    bindArchDouble(m_archShouldersSpin, &mdl::ArchProfile::shoulders);
    bindArchDouble(m_archDrapingSpin, &mdl::ArchProfile::draping);
    bindArchCount(m_archDrapeStepsSpin, &mdl::ArchProfile::drapeSteps);
    bindArchDouble(m_archKeelSpin, &mdl::ArchProfile::keel);
    bindArchDouble(m_archOgeeSpin, &mdl::ArchProfile::ogee);
    bindArchDouble(m_archClosingSpin, &mdl::ArchProfile::closing);
    connect(
      m_archBatteredJambsCheck, &QCheckBox::toggled, this, [this](const bool checked) {
        auto& params = m_tool.extensionManager().parameters();
        auto profile = params.archProfile();
        profile.batteredJambs = checked;
        params.setArchProfile(std::move(profile));
        emit requestMapViewFocus();
      });
    bindArchDouble(m_archSharpnessSpin, &mdl::ArchProfile::sharpness);
    bindArchDouble(m_archFlatnessSpin, &mdl::ArchProfile::flatness);
    bindArchDouble(m_archRampantSpin, &mdl::ArchProfile::rampant);
    bindArchDouble(m_archFlorentineSpin, &mdl::ArchProfile::florentine);
    bindArchDouble(m_archSillHeightSpin, &mdl::ArchProfile::sillHeight);
    bindArchDouble(m_archFlareHeightSpin, &mdl::ArchProfile::flareHeight);
    bindArchDouble(m_archFlareLengthSpin, &mdl::ArchProfile::flareLength);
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

  // Page 9: Curve Parameters
  {
    auto* page = new QGroupBox{tr("Curve Parameters"), m_paramStack};
    auto* form = new QFormLayout{page};

    m_curveWidthSpin = new QDoubleSpinBox{page};
    m_curveWidthSpin->setObjectName("curveWidthSpin");
    m_curveWidthSpin->setRange(1.0, 4096.0);
    m_curveWidthSpin->setDecimals(1);
    m_curveWidthSpin->setSingleStep(8.0);
    m_curveWidthSpin->setValue(32.0);
    m_curveWidthSpin->setToolTip(
      tr("Full width of the generated curve band in world units (Wheel adjusts width)"));

    m_curveCornerStyleCombo = new QComboBox{page};
    m_curveCornerStyleCombo->setObjectName("curveCornerStyleCombo");
    m_curveCornerStyleCombo->setFocusPolicy(Qt::NoFocus);
    m_curveCornerStyleCombo->addItem(
      tr("Square"), static_cast<int>(CurveCornerStyle::Square));
    m_curveCornerStyleCombo->addItem(
      tr("Rounded"), static_cast<int>(CurveCornerStyle::Rounded));
    m_curveCornerStyleCombo->setToolTip(
      tr("Corner geometry: Square mitres or Rounded arcs fanned from the inner corner"));

    m_curveFacesPer90Spin = new QSpinBox{page};
    m_curveFacesPer90Spin->setObjectName("curveFacesPer90Spin");
    m_curveFacesPer90Spin->setRange(1, 16);
    m_curveFacesPer90Spin->setValue(4);
    m_curveFacesPer90Spin->setToolTip(
      tr("Number of wedge brushes per 90-degree rounded bend"));

    m_curveExtrudeOrientationCombo = new QComboBox{page};
    m_curveExtrudeOrientationCombo->setObjectName("curveExtrudeOrientationCombo");
    m_curveExtrudeOrientationCombo->setFocusPolicy(Qt::NoFocus);
    m_curveExtrudeOrientationCombo->addItem(
      tr("Orthogonal"), static_cast<int>(CurveExtrudeOrientation::Orthogonal));
    m_curveExtrudeOrientationCombo->addItem(
      tr("X"), static_cast<int>(CurveExtrudeOrientation::X));
    m_curveExtrudeOrientationCombo->addItem(
      tr("Y"), static_cast<int>(CurveExtrudeOrientation::Y));
    m_curveExtrudeOrientationCombo->addItem(
      tr("Z"), static_cast<int>(CurveExtrudeOrientation::Z));
    m_curveExtrudeOrientationCombo->setToolTip(
      tr("Extrusion orientation relative to the curve (Shift+Wheel cycles)"));

    m_curveClearButton = new QPushButton{tr("Clear"), page};
    m_curveClearButton->setObjectName("curveClearButton");
    m_curveClearButton->setFocusPolicy(Qt::NoFocus);
    m_curveClearButton->setToolTip(tr("Clear the current curve points and preview"));

    auto* hint = new QLabel{
      tr("Click to place points (tracks along any brush while at least one brush is "
         "selected). Shift+Drag extrudes, Wheel adjusts width, Shift+Wheel cycles "
         "extrusion axis, Enter commits."),
      page};
    hint->setWordWrap(true);

    form->addRow(tr("Width"), m_curveWidthSpin);
    form->addRow(tr("Corners"), m_curveCornerStyleCombo);
    form->addRow(tr("Faces / 90\u00B0"), m_curveFacesPer90Spin);
    form->addRow(tr("Extrusion"), m_curveExtrudeOrientationCombo);
    form->addRow(m_curveClearButton);
    form->addRow(hint);
    m_paramStack->addWidget(page);

    connect(
      m_curveWidthSpin,
      QOverload<double>::of(&QDoubleSpinBox::valueChanged),
      this,
      [this](const double val) {
        if (m_curveTool)
        {
          m_curveTool->setWidth(val);
        }
      });
    new SpinBoxFocusReturnFilter{
      *m_curveWidthSpin, [this]() { emit requestMapViewFocus(); }};

    connect(
      m_curveCornerStyleCombo,
      QOverload<int>::of(&QComboBox::currentIndexChanged),
      this,
      [this](const int idx) {
        if (m_curveTool && idx >= 0)
        {
          const auto style = static_cast<CurveCornerStyle>(
            m_curveCornerStyleCombo->itemData(idx).toInt());
          m_curveTool->setCornerStyle(style);
        }
        emit requestMapViewFocus();
      });

    connect(
      m_curveFacesPer90Spin,
      QOverload<int>::of(&QSpinBox::valueChanged),
      this,
      [this](const int val) {
        if (m_curveTool && val >= 1)
        {
          m_curveTool->setFacesPer90(static_cast<size_t>(val));
        }
      });
    new SpinBoxFocusReturnFilter{
      *m_curveFacesPer90Spin, [this]() { emit requestMapViewFocus(); }};

    connect(
      m_curveExtrudeOrientationCombo,
      QOverload<int>::of(&QComboBox::currentIndexChanged),
      this,
      [this](const int idx) {
        if (m_curveTool && idx >= 0)
        {
          const auto orientation = static_cast<CurveExtrudeOrientation>(
            m_curveExtrudeOrientationCombo->itemData(idx).toInt());
          m_curveTool->setExtrudeOrientation(orientation);
        }
        emit requestMapViewFocus();
      });

    connect(m_curveClearButton, &QPushButton::clicked, this, [this]() {
      if (m_curveTool)
      {
        m_curveTool->clearCurve();
      }
      emit requestMapViewFocus();
    });
  }

  updateParamStackPagePolicies(m_paramStack);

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
    if (canApplyShapeToSelection())
    {
      m_tool.applyShapeToSelection();
    }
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
  if (m_curveTool)
  {
    m_notifierConnection += m_curveTool->parametersDidChangeNotifier.connect([this]() {
      syncFromTool();
    });
    m_notifierConnection += m_curveTool->toolWillBeDestroyedNotifier.connect([this]() {
      m_curveTool = nullptr;
    });
  }
  if (m_toolBox)
  {
    m_notifierConnection +=
      m_toolBox->toolActivatedNotifier.connect([this](Tool&) { syncFromTool(); });
    m_notifierConnection +=
      m_toolBox->toolDeactivatedNotifier.connect([this](Tool&) { syncFromTool(); });
    m_notifierConnection +=
      m_toolBox->dragDidEndNotifier.connect([this]() { syncFromTool(); });
    m_notifierConnection +=
      m_toolBox->clipTool().parametersDidChangeNotifier.connect([this]() {
        syncFromTool();
      });
    m_notifierConnection +=
      m_toolBox->clipTool().volumeDidChangeNotifier.connect([this]() {
        syncFromTool();
      });
  }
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

bool BrushToolPalette::canApplyShapeToSelection() const
{
  if (!m_tool.shapeKind().has_value())
  {
    return false;
  }
  if (!m_document.map().selection().hasNodes())
  {
    return false;
  }
  if (m_toolBox)
  {
    if (
      m_toolBox->curveShapeToolActive() || m_toolBox->dragging()
      || m_toolBox->anyNodeHandleToolActive()
      || (m_toolBox->clipToolActive() && m_toolBox->clipTool().hasActiveSubOperation()))
    {
      return false;
    }
  }
  return true;
}

void BrushToolPalette::syncFromTool()
{
  const bool curveActive = m_toolBox && m_toolBox->curveShapeToolActive();
  const bool brushActive = m_toolBox ? m_toolBox->assembleBrushToolActive() : true;
  if (curveActive)
  {
    m_showingCurveSlot = true;
  }
  else if (brushActive && m_toolBox)
  {
    m_showingCurveSlot = false;
  }
  const size_t brushSlot = slotForKind(m_tool.shapeKind());
  const size_t slot =
    (curveActive || (!brushActive && m_showingCurveSlot)) ? CurveSlotIndex : brushSlot;
  for (size_t i = 0u; i < m_shapeButtons.size(); ++i)
  {
    if (m_shapeButtons[i])
    {
      const QSignalBlocker blocker{m_shapeButtons[i]};
      const bool checked =
        (curveActive && i == CurveSlotIndex)
        || (brushActive && !curveActive && i == brushSlot);
      m_shapeButtons[i]->setChecked(checked);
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

    if (m_archPresetCombo && m_archForm)
    {
      const auto& profile = params.archProfile();

      const QSignalBlocker bPreset{m_archPresetCombo};
      const QSignalBlocker bKeystone{m_archKeystoneCheck};
      const QSignalBlocker bKeySize{m_archKeystoneSizeSpin};
      const QSignalBlocker bLobes{m_archLobesSpin};
      const QSignalBlocker bLobeDepth{m_archLobeDepthSpin};
      const QSignalBlocker bShoulders{m_archShouldersSpin};
      const QSignalBlocker bDraping{m_archDrapingSpin};
      const QSignalBlocker bDrapeSteps{m_archDrapeStepsSpin};
      const QSignalBlocker bKeel{m_archKeelSpin};
      const QSignalBlocker bOgee{m_archOgeeSpin};
      const QSignalBlocker bClosing{m_archClosingSpin};
      const QSignalBlocker bBattered{m_archBatteredJambsCheck};
      const QSignalBlocker bSharp{m_archSharpnessSpin};
      const QSignalBlocker bFlat{m_archFlatnessSpin};
      const QSignalBlocker bRamp{m_archRampantSpin};
      const QSignalBlocker bFlor{m_archFlorentineSpin};
      const QSignalBlocker bSill{m_archSillHeightSpin};
      const QSignalBlocker bFlareH{m_archFlareHeightSpin};
      const QSignalBlocker bFlareL{m_archFlareLengthSpin};

      m_archPresetCombo->setCurrentIndex(archPresetToIndex(profile.preset));
      m_archKeystoneCheck->setChecked(profile.keystone);
      m_archKeystoneSizeSpin->setValue(profile.keystoneSize);
      m_archKeystoneSizeSpin->setEnabled(profile.keystone);
      m_archLobesSpin->setValue(static_cast<int>(profile.lobes));
      m_archLobeDepthSpin->setValue(profile.lobeDepth);
      m_archLobeDepthSpin->setEnabled(profile.lobes >= 3u);
      m_archShouldersSpin->setValue(profile.shoulders);
      m_archDrapingSpin->setValue(profile.draping);
      m_archDrapeStepsSpin->setValue(static_cast<int>(profile.drapeSteps));
      m_archDrapeStepsSpin->setEnabled(profile.draping > 0.0);
      m_archKeelSpin->setValue(profile.keel);
      m_archOgeeSpin->setValue(profile.ogee);
      m_archClosingSpin->setValue(profile.closing);
      m_archBatteredJambsCheck->setChecked(profile.batteredJambs);
      m_archBatteredJambsCheck->setEnabled(mdl::archProfileUsesBatteredJambs(profile));
      m_archSharpnessSpin->setValue(profile.sharpness);
      m_archFlatnessSpin->setValue(profile.flatness);
      m_archRampantSpin->setValue(profile.rampant);
      m_archFlorentineSpin->setValue(profile.florentine);
      m_archSillHeightSpin->setValue(profile.sillHeight);
      m_archFlareHeightSpin->setValue(profile.flareHeight);
      m_archFlareLengthSpin->setValue(profile.flareLength);

      const bool isMoonGate = profile.baseCurve == mdl::ArchBaseCurve::MoonGate;
      const bool isFlaredLintel = profile.baseCurve == mdl::ArchBaseCurve::FlaredLintel;
      const bool isStandard = !isMoonGate && !isFlaredLintel;

      m_archForm->setRowVisible(
        m_archThicknessRow, mdl::archProfileUsesThickness(profile));
      m_archForm->setRowVisible(m_archSpandrelRow, mdl::archProfileUsesSpandrel(profile));
      m_archForm->setRowVisible(m_archKeystoneRow, true);
      m_archForm->setRowVisible(m_archLobesRow, !isFlaredLintel);
      m_archForm->setRowVisible(m_archShouldersRow, isStandard);
      m_archForm->setRowVisible(m_archDrapingRow, isStandard);
      m_archForm->setRowVisible(m_archKeelRow, isStandard);
      m_archForm->setRowVisible(m_archOgeeRow, isStandard);
      m_archForm->setRowVisible(m_archClosingRow, mdl::archProfileUsesClosing(profile));
      m_archForm->setRowVisible(
        m_archSharpnessRow, mdl::archProfileUsesSharpness(profile));
      m_archForm->setRowVisible(m_archFlatnessRow, mdl::archProfileUsesFlatness(profile));
      m_archForm->setRowVisible(m_archRampantRow, isStandard);
      m_archForm->setRowVisible(m_archFlorentineRow, isStandard);
      m_archForm->setRowVisible(m_archSillHeightRow, isMoonGate);
      m_archForm->setRowVisible(m_archFlareHeightRow, isFlaredLintel);
      m_archForm->setRowVisible(m_archFlareLengthRow, isFlaredLintel);
    }
  }

  if (
    m_stairStepHeightSpin && m_stairDirCombo && m_stairStyleCombo
    && m_stairStepLayoutCombo && m_stairFloatingCheck && m_stairEnclosedCheck)
  {
    const QSignalBlocker b1{m_stairStyleCombo};
    const QSignalBlocker b2{m_stairStepHeightSpin};
    const QSignalBlocker b3{m_stairDirCombo};
    const QSignalBlocker b4{m_stairStepLayoutCombo};
    const QSignalBlocker b5{m_stairFloatingCheck};
    const QSignalBlocker bEnclosed{m_stairEnclosedCheck};

    const auto selectedStairStyle = params.stairStyle();
    const auto floating = params.stairFloating();

    m_stairStyleCombo->setCurrentIndex(stairStyleToIndex(selectedStairStyle));
    m_stairStepHeightSpin->setValue(std::max(1.0, std::abs(params.stepHeight())));
    m_stairDirCombo->setCurrentIndex(static_cast<int>(params.stairDirection()));
    m_stairStepLayoutCombo->setCurrentIndex(
      stairStepLayoutToIndex(params.stairStepLayout()));
    const bool rotatedBlocksSolid =
      selectedStairStyle == StairStyle::Spiral
      && params.spiralStepShape() == SpiralStepShape::RotatedBlocks;
    m_stairStepLayoutCombo->setEnabled(!floating && !rotatedBlocksSolid);
    m_stairStepLayoutCombo->setToolTip(
      rotatedBlocksSolid
        ? tr("Rotated spiral blocks always build solid columns unless Free-Floating is enabled")
        : tr("Choose whether solid stairs are built as Horizontal Layers or Vertical Columns"));
    m_stairFloatingCheck->setChecked(floating);
    m_stairEnclosedCheck->setChecked(params.stairEnclosed());

    if (m_stairForm)
    {
      const QSignalBlocker b6{m_stairThicknessSpin};
      const QSignalBlocker b7{m_spiralTurnSpin};
      const QSignalBlocker b8{m_spiralTurnDirCombo};
      const QSignalBlocker b9{m_spiralStepShapeCombo};
      const QSignalBlocker b10{m_spiralInnerRadiusSpin};
      const QSignalBlocker b11{m_alienDepthSpin};
      const QSignalBlocker b12{m_alienSegmentsSpin};

      m_stairThicknessSpin->setValue(params.stairThickness());
      m_spiralTurnSpin->setValue(params.spiralTurn());
      m_spiralTurnDirCombo->setCurrentIndex(params.spiralClockwise() ? 1 : 0);
      m_spiralStepShapeCombo->setCurrentIndex(
        spiralStepShapeToIndex(params.spiralStepShape()));
      m_spiralInnerRadiusSpin->setValue(params.spiralInnerRadius());
      m_alienDepthSpin->setValue(params.alienDepth());
      m_alienSegmentsSpin->setValue(static_cast<int>(params.alienSegments()));

      m_stairForm->setRowVisible(m_stairThicknessRow, floating);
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

  if (m_curveTool && m_curveWidthSpin && m_curveCornerStyleCombo && m_curveFacesPer90Spin
      && m_curveExtrudeOrientationCombo)
  {
    const auto& curveParams = m_curveTool->parameters();
    const QSignalBlocker b1{m_curveWidthSpin};
    const QSignalBlocker b2{m_curveCornerStyleCombo};
    const QSignalBlocker b3{m_curveFacesPer90Spin};
    const QSignalBlocker b4{m_curveExtrudeOrientationCombo};
    m_curveWidthSpin->setValue(curveParams.width);
    m_curveCornerStyleCombo->setCurrentIndex(
      m_curveCornerStyleCombo->findData(static_cast<int>(curveParams.cornerStyle)));
    m_curveFacesPer90Spin->setValue(static_cast<int>(curveParams.facesPer90));
    m_curveFacesPer90Spin->setEnabled(
      curveParams.cornerStyle == CurveCornerStyle::Rounded);
    m_curveExtrudeOrientationCombo->setCurrentIndex(
      m_curveExtrudeOrientationCombo->findData(
        static_cast<int>(curveParams.extrudeOrientation)));
  }

  if (m_groupCheck)
  {
    const QSignalBlocker b{m_groupCheck};
    m_groupCheck->setChecked(pref(Preferences::GroupBrushesCreatedByShapeTool));
  }

  if (m_applyButton)
  {
    if (slot == CurveSlotIndex || !m_tool.shapeKind().has_value())
    {
      m_applyButton->setVisible(false);
      m_applyButton->setEnabled(false);
    }
    else
    {
      m_applyButton->setVisible(true);
      m_applyButton->setEnabled(canApplyShapeToSelection());
      const char* shapeLabel = BrushShapeSpecs[brushSlot].label;
      m_applyButton->setText(tr("Apply %1 to Selection").arg(tr(shapeLabel)));
    }
  }

  if (m_paramStack)
  {
    updateParamStackPagePolicies(m_paramStack);
    if (auto* dock = qobject_cast<QDockWidget*>(window());
        dock && dock->isFloating() && dock->isVisible())
    {
      const auto hint = dock->sizeHint();
      if (hint.isValid() && dock->height() > hint.height())
      {
        dock->resize(dock->width(), hint.height());
      }
    }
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

void BrushToolDockWidget::showManually()
{
  m_openedManuallyByUser = true;
  show();
  raise();
}

void BrushToolDockWidget::showFromTool()
{
  if (!isVisible())
  {
    m_openedManuallyByUser = false;
  }
  show();
  raise();
}

void BrushToolDockWidget::hideFromTool()
{
  m_suppressCloseSignal = true;
  m_openedManuallyByUser = false;
  hide();
  m_suppressCloseSignal = false;
}

bool BrushToolDockWidget::openedManuallyByUser() const
{
  return m_openedManuallyByUser;
}

void BrushToolDockWidget::closeEvent(QCloseEvent* event)
{
  QDockWidget::closeEvent(event);
  if (!m_suppressCloseSignal)
  {
    m_openedManuallyByUser = false;
    emit closedByUser();
  }
}

} // namespace tb::ui
