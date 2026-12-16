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

#include "ui/PatchToolPalette.h"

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
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>

#include "mdl/Map.h"
#include "mdl/MapFormat.h"
#include "mdl/Map_Patches.h"
#include "mdl/PatchPrimitives.h"
#include "mdl/WorldNode.h"
#include "mdl/Polyhedron3.h"
#include "mdl/Selection.h"
#include "ui/DrawShapeToolExtensionManager.h"
#include "ui/DrawShapeToolParameters.h"
#include "ui/ImageUtils.h"
#include "ui/MapDocument.h"
#include "ui/ViewConstants.h"

#include <algorithm>
#include <array>

namespace tb::ui
{
namespace
{

struct PatchShapeSpec
{
  PatchShapeKind kind;
  const char* label;
  const char* iconFile;
  const char* tooltip;
};

constexpr std::array<PatchShapeSpec, 10> PatchShapeSpecs{{
  {PatchShapeKind::Freeform, "Freeform", "PatchTool.svg", "Click/drag 2D vertices, Shift+Drag extrudes patch shell, Enter makes flat patch"},
  {PatchShapeKind::Sheet, "Sheet", "PatchTool.svg", "Drag in 2D/3D to draw a curved Bezier patch sheet"},
  {PatchShapeKind::Cuboid, "Cuboid", "ShapeTool_Cuboid.svg", "Drag in 2D/3D to draw a 6-face separable Bezier patch cuboid"},
  {PatchShapeKind::Cylinder, "Cylinder", "ShapeTool_Cylinder.svg", "Drag in 2D/3D to draw a Bezier patch cylinder"},
  {PatchShapeKind::Cone, "Cone", "ShapeTool_Cone.svg", "Drag base footprint, move mouse for height, click or Enter to create a 3D patch cone"},
  {PatchShapeKind::Arch, "Arch", "ShapeTool_Arch.svg", "Drag base footprint, move mouse for height, click or Enter to create a 3D patch arch"},
  {PatchShapeKind::UvSphere, "UV Sphere", "ShapeTool_UVSphere.svg", "Drag base footprint, move mouse for height, click or Enter to create a 3D patch UV sphere"},
  {PatchShapeKind::IcoSphere, "Ico Sphere", "ShapeTool_IcoSphere.svg", "Drag base footprint, move mouse for height, click or Enter to create a 3D patch Ico sphere"},
  {PatchShapeKind::QuadSphere, "Quad Sphere", "ShapeTool_QuadSphere.svg", "Drag base footprint, move mouse for height, click or Enter to create a 3D smooth quad sphere"},
  {PatchShapeKind::Stairs, "Stairs", "ShapeTool_Stairs.svg", "Drag base footprint, move mouse for height, click or Enter to create 3D patch stairs"},
}};

size_t slotForKind(const PatchShapeKind kind)
{
  for (size_t i = 0u; i < PatchShapeSpecs.size(); ++i)
  {
    if (PatchShapeSpecs[i].kind == kind)
    {
      return i;
    }
  }
  return 0u;
}

QComboBox* createAxisCombo(QWidget* parent)
{
  auto* combo = new QComboBox{parent};
  combo->setFocusPolicy(Qt::NoFocus);
  combo->addItems({"X", "Y", "Z"});
  return combo;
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

PatchToolPalette::PatchToolPalette(
  MapDocument& document, AssemblePatchTool& tool, QWidget* parent)
  : QWidget{parent}
  , m_document{document}
  , m_tool{tool}
{
  setMinimumWidth(260);
  createGui();
  connectObservers();
  syncFromTool();
}

QToolButton* PatchToolPalette::shapeButton(const PatchShapeKind kind) const
{
  return m_shapeButtons[slotForKind(kind)];
}

QPushButton* PatchToolPalette::applyButton() const
{
  return m_applyButton;
}

QPushButton* PatchToolPalette::createFlatButton() const
{
  return m_createFlatBtn;
}

QCheckBox* PatchToolPalette::groupCheckBox() const
{
  return m_groupCheck;
}

int PatchToolPalette::currentPageIndex() const
{
  return m_paramStack ? m_paramStack->currentIndex() : 0;
}

void PatchToolPalette::createGui()
{
  auto* rootLayout = new QVBoxLayout{};
  rootLayout->setContentsMargins(
    LayoutConstants::NarrowHMargin,
    LayoutConstants::NarrowVMargin,
    LayoutConstants::NarrowHMargin,
    LayoutConstants::NarrowVMargin);
  rootLayout->setSpacing(LayoutConstants::NarrowVMargin);

  auto* shapesGroup = new QGroupBox{tr("Patch Shape"), this};
  auto* shapeGrid = new QGridLayout{shapesGroup};
  shapeGrid->setContentsMargins(4, 4, 4, 4);
  shapeGrid->setSpacing(4);

  for (size_t i = 0u; i < PatchShapeSpecs.size(); ++i)
  {
    const auto& spec = PatchShapeSpecs[i];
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

  auto* gridGroup = new QGroupBox{tr("Patch Grid Density"), this};
  auto* gridRow = new QHBoxLayout{gridGroup};
  gridRow->setContentsMargins(6, 6, 6, 6);
  gridRow->setSpacing(LayoutConstants::MediumHMargin);

  m_rowsSpin = new QSpinBox{gridGroup};
  m_rowsSpin->setRange(3, 31);
  m_rowsSpin->setSingleStep(2);
  m_colsSpin = new QSpinBox{gridGroup};
  m_colsSpin->setRange(3, 31);
  m_colsSpin->setSingleStep(2);

  gridRow->addWidget(new QLabel{tr("Rows"), gridGroup});
  gridRow->addWidget(m_rowsSpin);
  gridRow->addWidget(new QLabel{tr("Cols"), gridGroup});
  gridRow->addWidget(m_colsSpin);

  connect(
    m_rowsSpin, QOverload<int>::of(&QSpinBox::valueChanged), this, [this](const int val) {
      m_tool.setPointRowCount(static_cast<size_t>(val));
    });
  connect(
    m_colsSpin, QOverload<int>::of(&QSpinBox::valueChanged), this, [this](const int val) {
      m_tool.setPointColumnCount(static_cast<size_t>(val));
    });
  new SpinBoxFocusReturnFilter{*m_rowsSpin, [this]() { emit requestMapViewFocus(); }};
  new SpinBoxFocusReturnFilter{*m_colsSpin, [this]() { emit requestMapViewFocus(); }};

  m_paramStack = new QStackedWidget{this};

  // Page 0: Freeform
  {
    auto* page = new QGroupBox{tr("Freeform Patch"), m_paramStack};
    auto* form = new QFormLayout{page};
    auto* hint = new QLabel{
      tr("Click/drag to draw 2D shape; Shift+Drag extrudes patch shell; Enter creates flat "
         "patch."),
      page};
    hint->setWordWrap(true);
    m_createFlatBtn = new QPushButton{tr("Create Flat Patch (Enter)"), page};
    m_createFlatBtn->setFocusPolicy(Qt::NoFocus);
    form->addRow(hint);
    form->addRow(m_createFlatBtn);
    m_paramStack->addWidget(page);

    connect(m_createFlatBtn, &QPushButton::clicked, this, [this]() {
      m_tool.createFlatPatchesFromPolyhedron();
      emit requestMapViewFocus();
    });
  }

  // Page 1: Sheet
  {
    auto* page = new QGroupBox{tr("Sheet Parameters"), m_paramStack};
    auto* form = new QFormLayout{page};
    m_sheetAxisCombo = createAxisCombo(page);
    auto* hint =
      new QLabel{tr("Drag in 2D/3D to draw curved Bezier patch sheet."), page};
    hint->setWordWrap(true);
    form->addRow(tr("Axis"), m_sheetAxisCombo);
    form->addRow(hint);
    m_paramStack->addWidget(page);

    connect(
      m_sheetAxisCombo,
      QOverload<int>::of(&QComboBox::currentIndexChanged),
      this,
      [this](const int idx) {
        m_tool.extensionManager().parameters().setAxis(static_cast<vm::axis::type>(idx));
      });
  }

  // Page 2: Cuboid
  {
    auto* page = new QGroupBox{tr("Patch Cuboid"), m_paramStack};
    auto* form = new QFormLayout{page};
    auto* hint = new QLabel{
      tr("Drag in 2D/3D to draw 6-face separable Bezier patch cuboid."), page};
    hint->setWordWrap(true);
    form->addRow(hint);
    m_paramStack->addWidget(page);
  }

  // Page 3: Cylinder
  {
    auto* page = new QGroupBox{tr("Cylinder Parameters"), m_paramStack};
    auto* form = new QFormLayout{page};
    m_cylAxisCombo = createAxisCombo(page);
    m_cylHollowCheck = new QCheckBox{tr("Hollow"), page};
    m_cylHollowCheck->setFocusPolicy(Qt::NoFocus);
    m_cylThicknessSpin = new QDoubleSpinBox{page};
    m_cylThicknessSpin->setRange(1.0, 128.0);
    m_cylThicknessSpin->setDecimals(1);
    form->addRow(tr("Axis"), m_cylAxisCombo);
    form->addRow(m_cylHollowCheck);
    form->addRow(tr("Thickness"), m_cylThicknessSpin);
    m_paramStack->addWidget(page);

    connect(
      m_cylAxisCombo,
      QOverload<int>::of(&QComboBox::currentIndexChanged),
      this,
      [this](const int idx) {
        m_tool.extensionManager().parameters().setAxis(static_cast<vm::axis::type>(idx));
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
    form->addRow(tr("Axis"), m_coneAxisCombo);
    m_paramStack->addWidget(page);

    connect(
      m_coneAxisCombo,
      QOverload<int>::of(&QComboBox::currentIndexChanged),
      this,
      [this](const int idx) {
        m_tool.extensionManager().parameters().setAxis(static_cast<vm::axis::type>(idx));
      });
  }

  // Page 5: Arch
  {
    auto* page = new QGroupBox{tr("Arch Parameters"), m_paramStack};
    auto* form = new QFormLayout{page};
    m_archAxisCombo = createAxisCombo(page);
    m_archThicknessSpin = new QDoubleSpinBox{page};
    m_archThicknessSpin->setRange(1.0, 1024.0);
    m_archThicknessSpin->setDecimals(1);
    m_archSpandrelCheck = new QCheckBox{tr("Spandrel"), page};
    m_archSpandrelCheck->setFocusPolicy(Qt::NoFocus);
    form->addRow(tr("Axis"), m_archAxisCombo);
    form->addRow(tr("Thickness"), m_archThicknessSpin);
    form->addRow(m_archSpandrelCheck);
    m_paramStack->addWidget(page);

    connect(
      m_archAxisCombo,
      QOverload<int>::of(&QComboBox::currentIndexChanged),
      this,
      [this](const int idx) {
        m_tool.extensionManager().parameters().setAxis(static_cast<vm::axis::type>(idx));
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
    auto* note =
      new QLabel{tr("Splits into 2 separable hemispheres at the equator."), page};
    note->setWordWrap(true);
    form->addRow(tr("Axis"), m_uvSphereAxisCombo);
    form->addRow(note);
    m_paramStack->addWidget(page);

    connect(
      m_uvSphereAxisCombo,
      QOverload<int>::of(&QComboBox::currentIndexChanged),
      this,
      [this](const int idx) {
        m_tool.extensionManager().parameters().setAxis(static_cast<vm::axis::type>(idx));
      });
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
    auto* note = new QLabel{
      tr("6 separable smooth quad Bezier patches (one per cube face) with watertight "
         "seams and no pole pinching."),
      page};
    note->setWordWrap(true);
    form->addRow(note);
    m_paramStack->addWidget(page);
  }

  // Page 9: Stairs
  {
    auto* page = new QGroupBox{tr("Stairs Parameters"), m_paramStack};
    auto* form = new QFormLayout{page};
    m_stairStepHeightSpin = new QDoubleSpinBox{page};
    m_stairStepHeightSpin->setRange(1.0, 1024.0);
    m_stairStepHeightSpin->setDecimals(0);
    m_stairDirCombo = new QComboBox{page};
    m_stairDirCombo->setFocusPolicy(Qt::NoFocus);
    m_stairDirCombo->addItems({"+X", "-X", "+Y", "-Y"});
    m_stairStyleCombo = new QComboBox{page};
    m_stairStyleCombo->setFocusPolicy(Qt::NoFocus);
    m_stairStyleCombo->addItems({tr("Horizontal Layers"), tr("Vertical Columns")});
    form->addRow(tr("Step Height"), m_stairStepHeightSpin);
    form->addRow(tr("Direction"), m_stairDirCombo);
    form->addRow(tr("Style"), m_stairStyleCombo);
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
          dirs[std::clamp(static_cast<size_t>(idx), size_t{0}, dirs.size() - 1u)]);
      });
    connect(
      m_stairStyleCombo,
      QOverload<int>::of(&QComboBox::currentIndexChanged),
      this,
      [this](const int idx) {
        const auto layout =
          idx == 1 ? DrawShapeToolParameters::StairStepLayout::VerticalColumns
                   : DrawShapeToolParameters::StairStepLayout::HorizontalLayers;
        auto& params = m_tool.extensionManager().parameters();
        params.setStairStyle(DrawShapeToolParameters::StairStyle::Square);
        params.setStairFloating(false);
        params.setStairStepLayout(layout);
      });
  }

  m_groupCheck = new QCheckBox{tr("Group Faces"), this};
  m_groupCheck->setFocusPolicy(Qt::NoFocus);
  m_groupCheck->setToolTip(
    tr("When unchecked, created patch faces remain independent so each face can be "
       "selected and separated freely"));
  connect(m_groupCheck, &QCheckBox::toggled, this, [this](const bool checked) {
    m_tool.setGroupCreatedPatches(checked);
    emit requestMapViewFocus();
  });

  m_applyButton = new QPushButton{tr("Convert Brush to Patch Mesh"), this};
  m_applyButton->setFocusPolicy(Qt::NoFocus);
  connect(m_applyButton, &QPushButton::clicked, this, [this]() {
    m_tool.applyShapeToSelection();
    emit requestMapViewFocus();
  });

  m_convertMergeButton = new QPushButton{tr("Convert & Merge Brushes"), this};
  m_convertMergeButton->setFocusPolicy(Qt::NoFocus);
  m_convertMergeButton->setToolTip(
    tr("Convert selected brushes to welded Bezier patches, removing internal faces and "
       "seams"));
  connect(m_convertMergeButton, &QPushButton::clicked, this, [this]() {
    mdl::convertAndMergeBrushesToPatches(m_document.map());
    emit requestMapViewFocus();
  });

  rootLayout->addWidget(shapesGroup);
  rootLayout->addWidget(gridGroup);
  rootLayout->addWidget(m_paramStack);
  rootLayout->addWidget(m_groupCheck);
  rootLayout->addWidget(m_applyButton);
  rootLayout->addWidget(m_convertMergeButton);
  rootLayout->addStretch(1);
  setLayout(rootLayout);
}

void PatchToolPalette::connectObservers()
{
  m_notifierConnection += m_tool.modeDidChangeNotifier.connect([this]() {
    syncFromTool();
  });
  m_notifierConnection += m_tool.refreshViewsNotifier.connect([this](Tool&) {
    syncFromTool();
  });
  m_notifierConnection +=
    m_tool.extensionManager().parameters().parametersDidChangeNotifier.connect([this]() {
      syncFromTool();
    });
  m_notifierConnection += m_document.selectionDidChangeNotifier.connect(
    [this](const mdl::SelectionChange&) { syncFromTool(); });
}

void PatchToolPalette::syncFromTool()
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

  if (m_rowsSpin && m_colsSpin)
  {
    const QSignalBlocker b1{m_rowsSpin};
    const QSignalBlocker b2{m_colsSpin};
    m_rowsSpin->setValue(static_cast<int>(m_tool.pointRowCount()));
    m_colsSpin->setValue(static_cast<int>(m_tool.pointColumnCount()));
  }

  if (m_paramStack)
  {
    m_paramStack->setCurrentIndex(static_cast<int>(slot));
  }

  if (m_createFlatBtn)
  {
    m_createFlatBtn->setEnabled(
      m_tool.shapeKind() == PatchShapeKind::Freeform && m_tool.polyhedron().polygon());
  }

  const auto& params = m_tool.extensionManager().parameters();
  const int axisIdx = static_cast<int>(params.axis());

  if (m_sheetAxisCombo)
  {
    const QSignalBlocker b{m_sheetAxisCombo};
    m_sheetAxisCombo->setCurrentIndex(axisIdx);
  }
  if (m_cylAxisCombo)
  {
    const QSignalBlocker b1{m_cylAxisCombo};
    const QSignalBlocker b2{m_cylHollowCheck};
    const QSignalBlocker b3{m_cylThicknessSpin};
    m_cylAxisCombo->setCurrentIndex(axisIdx);
    m_cylHollowCheck->setChecked(params.hollow());
    m_cylThicknessSpin->setValue(params.thickness());
    m_cylThicknessSpin->setEnabled(params.hollow());
  }
  if (m_coneAxisCombo)
  {
    const QSignalBlocker b{m_coneAxisCombo};
    m_coneAxisCombo->setCurrentIndex(axisIdx);
  }
  if (m_archAxisCombo)
  {
    const QSignalBlocker b1{m_archAxisCombo};
    const QSignalBlocker b2{m_archThicknessSpin};
    const QSignalBlocker b3{m_archSpandrelCheck};
    m_archAxisCombo->setCurrentIndex(axisIdx);
    m_archThicknessSpin->setValue(params.thickness());
    m_archSpandrelCheck->setChecked(params.createSpandrel());
  }
  if (m_stairStepHeightSpin && m_stairDirCombo && m_stairStyleCombo)
  {
    const QSignalBlocker b1{m_stairStepHeightSpin};
    const QSignalBlocker b2{m_stairDirCombo};
    const QSignalBlocker b3{m_stairStyleCombo};
    m_stairStepHeightSpin->setValue(std::max(1.0, std::abs(params.stepHeight())));
    m_stairDirCombo->setCurrentIndex(static_cast<int>(params.stairDirection()));
    m_stairStyleCombo->setCurrentIndex(
      params.stairStepLayout() == DrawShapeToolParameters::StairStepLayout::VerticalColumns
        ? 1
        : 0);
  }
  if (m_uvSphereAxisCombo)
  {
    const QSignalBlocker b{m_uvSphereAxisCombo};
    m_uvSphereAxisCombo->setCurrentIndex(axisIdx);
  }
  if (m_icoAccuracySpin)
  {
    const QSignalBlocker b{m_icoAccuracySpin};
    m_icoAccuracySpin->setValue(static_cast<int>(params.accuracy()));
  }

  if (m_groupCheck)
  {
    const QSignalBlocker b{m_groupCheck};
    m_groupCheck->setChecked(m_tool.groupCreatedPatches());
  }

  const auto& map = m_document.map();
  const auto& sel = map.selection();
  if (m_applyButton)
  {
    if (m_tool.shapeKind() == PatchShapeKind::Freeform)
    {
      m_applyButton->setEnabled(sel.hasAnyBrushFaces());
      m_applyButton->setText(tr("Convert Brush to Patch Mesh"));
    }
    else
    {
      m_applyButton->setEnabled(sel.hasNodes());
      m_applyButton->setText(
        tr("Apply %1 Patch to Selection").arg(tr(PatchShapeSpecs[slot].label)));
    }
  }
  if (m_convertMergeButton)
  {
    m_convertMergeButton->setEnabled(
      mdl::hasPatchSupport(map.worldNode().mapFormat()) && !sel.allBrushes().empty());
  }
}

PatchToolDockWidget::PatchToolDockWidget(QWidget* parent)
  : QDockWidget{tr("Bezier Patch Tool"), parent}
{
  setObjectName("PatchToolDockWidget");
  setAllowedAreas(Qt::AllDockWidgetAreas);
  setFeatures(
    QDockWidget::DockWidgetClosable | QDockWidget::DockWidgetMovable
    | QDockWidget::DockWidgetFloatable);
}

void PatchToolDockWidget::hideFromTool()
{
  m_suppressCloseSignal = true;
  hide();
  m_suppressCloseSignal = false;
}

void PatchToolDockWidget::closeEvent(QCloseEvent* event)
{
  QDockWidget::closeEvent(event);
  if (!m_suppressCloseSignal)
  {
    emit closedByUser();
  }
}

} // namespace tb::ui
