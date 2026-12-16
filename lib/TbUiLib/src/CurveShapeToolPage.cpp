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

#include "ui/CurveShapeToolPage.h"

#include <QAbstractSpinBox>
#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QEvent>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QPointer>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QTimer>

#include "base/PreferenceManager.h"
#include "prefs/Preferences.h"
#include "ui/BorderLine.h"
#include "ui/CurveShapeTool.h"
#include "ui/SwitchableMapViewContainer.h"
#include "ui/ViewConstants.h"

#include <functional>
#include <utility>

namespace tb::ui
{
namespace
{

class SpinBoxFocusReturnFilter : public QObject
{
private:
  QPointer<QAbstractSpinBox> m_spinBox;
  std::function<void()> m_returnFocus;

public:
  SpinBoxFocusReturnFilter(QAbstractSpinBox& spinBox, std::function<void()> returnFocus)
    : QObject{&spinBox}
    , m_spinBox{&spinBox}
    , m_returnFocus{std::move(returnFocus)}
  {
    spinBox.setFocusPolicy(Qt::ClickFocus);
    spinBox.installEventFilter(this);
    if (auto* edit = spinBox.findChild<QLineEdit*>())
    {
      edit->installEventFilter(this);
    }
    QObject::connect(
      &spinBox, &QAbstractSpinBox::editingFinished, this, [this]() {
        if (m_spinBox && m_spinBox->hasFocus())
        {
          m_spinBox->clearFocus();
          m_returnFocus();
        }
      });
  }

  bool eventFilter(QObject* watched, QEvent* event) override
  {
    if (!m_spinBox)
    {
      return QObject::eventFilter(watched, event);
    }

    if (event->type() == QEvent::KeyPress)
    {
      auto* keyEvent = static_cast<QKeyEvent*>(event);
      if (keyEvent->key() == Qt::Key_Escape)
      {
        m_spinBox->clearFocus();
        m_returnFocus();
        return true;
      }
    }
    else if (watched == m_spinBox && event->type() == QEvent::MouseButtonRelease)
    {
      auto spinPtr = m_spinBox;
      auto selfPtr = QPointer<SpinBoxFocusReturnFilter>{this};
      QTimer::singleShot(0, this, [spinPtr, selfPtr]() {
        if (spinPtr)
        {
          spinPtr->clearFocus();
        }
        if (selfPtr)
        {
          selfPtr->m_returnFocus();
        }
      });
    }
    return QObject::eventFilter(watched, event);
  }
};

} // namespace

CurveShapeToolPage::CurveShapeToolPage(CurveShapeTool& tool, QWidget* parent)
  : QWidget{parent}
  , m_tool{&tool}
{
  createGui();
  syncFromTool();

  m_notifierConnection += m_tool->parametersDidChangeNotifier.connect([this]() {
    syncFromTool();
  });
  m_notifierConnection += m_tool->toolWillBeDestroyedNotifier.connect([this]() {
    m_tool = nullptr;
  });
  m_notifierConnection +=
    PreferenceManager::instance().preferenceDidChangeNotifier.connect(
      this, &CurveShapeToolPage::preferenceDidChange);
}

void CurveShapeToolPage::createGui()
{
  auto* widthLabel = new QLabel{tr("Width"), this};
  m_widthSpin = new QDoubleSpinBox{this};
  m_widthSpin->setRange(1.0, 4096.0);
  m_widthSpin->setDecimals(1);
  m_widthSpin->setSingleStep(8.0);
  m_widthSpin->setValue(32.0);
  m_widthSpin->setToolTip(tr("Full width of the generated curve band in world units"));

  auto* cornersLabel = new QLabel{tr("Corners"), this};
  m_cornerStyleCombo = new QComboBox{this};
  m_cornerStyleCombo->setFocusPolicy(Qt::NoFocus);
  m_cornerStyleCombo->addItem(tr("Square"), static_cast<int>(CurveCornerStyle::Square));
  m_cornerStyleCombo->addItem(tr("Rounded"), static_cast<int>(CurveCornerStyle::Rounded));
  m_cornerStyleCombo->setToolTip(
    tr("Corner geometry: Square mitres or Rounded arcs fanned from the inner corner"));

  auto* facesLabel = new QLabel{tr("Faces / 90\u00B0"), this};
  m_facesPer90Spin = new QSpinBox{this};
  m_facesPer90Spin->setRange(1, 16);
  m_facesPer90Spin->setValue(4);
  m_facesPer90Spin->setToolTip(
    tr("Number of wedge brushes per 90-degree rounded bend (scales with bend angle)"));

  auto* extrudeLabel = new QLabel{tr("Extrusion"), this};
  m_extrudeOrientationCombo = new QComboBox{this};
  m_extrudeOrientationCombo->setObjectName("curveExtrudeOrientationCombo");
  m_extrudeOrientationCombo->setFocusPolicy(Qt::NoFocus);
  m_extrudeOrientationCombo->addItem(
    tr("Orthogonal"), static_cast<int>(CurveExtrudeOrientation::Orthogonal));
  m_extrudeOrientationCombo->addItem(
    tr("X"), static_cast<int>(CurveExtrudeOrientation::X));
  m_extrudeOrientationCombo->addItem(
    tr("Y"), static_cast<int>(CurveExtrudeOrientation::Y));
  m_extrudeOrientationCombo->addItem(
    tr("Z"), static_cast<int>(CurveExtrudeOrientation::Z));
  m_extrudeOrientationCombo->setToolTip(
    tr("Extrusion orientation relative to the curve (Shift+Wheel cycles)"));

  m_groupCheck = new QCheckBox{tr("Group brushes"), this};
  m_groupCheck->setFocusPolicy(Qt::NoFocus);
  m_groupCheck->setChecked(pref(Preferences::GroupBrushesCreatedByShapeTool));
  m_groupCheck->setToolTip(
    tr("Group created curve brushes under \"Curve\" when multiple brushes are created"));

  m_clearButton = new QPushButton{tr("Clear"), this};
  m_clearButton->setFocusPolicy(Qt::NoFocus);
  m_clearButton->setToolTip(tr("Clear the current curve points and preview"));

  connect(
    m_widthSpin,
    QOverload<double>::of(&QDoubleSpinBox::valueChanged),
    this,
    &CurveShapeToolPage::widthChanged);
  connect(
    m_cornerStyleCombo,
    QOverload<int>::of(&QComboBox::currentIndexChanged),
    this,
    &CurveShapeToolPage::cornerStyleChanged);
  connect(
    m_facesPer90Spin,
    QOverload<int>::of(&QSpinBox::valueChanged),
    this,
    &CurveShapeToolPage::facesPer90Changed);
  connect(
    m_extrudeOrientationCombo,
    QOverload<int>::of(&QComboBox::currentIndexChanged),
    this,
    &CurveShapeToolPage::extrudeOrientationChanged);
  connect(m_groupCheck, &QCheckBox::toggled, this, &CurveShapeToolPage::groupChanged);
  connect(
    m_clearButton, &QAbstractButton::clicked, this, &CurveShapeToolPage::clearClicked);

  new SpinBoxFocusReturnFilter{*m_widthSpin, [this]() { returnFocusToMapView(); }};
  new SpinBoxFocusReturnFilter{*m_facesPer90Spin, [this]() { returnFocusToMapView(); }};

  auto* layout = new QHBoxLayout{};
  layout->setContentsMargins(0, 0, 0, 0);
  layout->setSpacing(0);

  layout->addWidget(widthLabel, 0, Qt::AlignVCenter);
  layout->addSpacing(LayoutConstants::NarrowHMargin);
  layout->addWidget(m_widthSpin, 0, Qt::AlignVCenter);
  layout->addSpacing(LayoutConstants::WideHMargin);
  layout->addWidget(cornersLabel, 0, Qt::AlignVCenter);
  layout->addSpacing(LayoutConstants::NarrowHMargin);
  layout->addWidget(m_cornerStyleCombo, 0, Qt::AlignVCenter);
  layout->addSpacing(LayoutConstants::WideHMargin);
  layout->addWidget(facesLabel, 0, Qt::AlignVCenter);
  layout->addSpacing(LayoutConstants::NarrowHMargin);
  layout->addWidget(m_facesPer90Spin, 0, Qt::AlignVCenter);
  layout->addSpacing(LayoutConstants::WideHMargin);
  layout->addWidget(extrudeLabel, 0, Qt::AlignVCenter);
  layout->addSpacing(LayoutConstants::NarrowHMargin);
  layout->addWidget(m_extrudeOrientationCombo, 0, Qt::AlignVCenter);
  layout->addSpacing(LayoutConstants::WideHMargin);
  layout->addWidget(new BorderLine{BorderLine::Direction::Vertical}, 0);
  layout->addSpacing(LayoutConstants::WideHMargin);
  layout->addWidget(m_groupCheck, 0, Qt::AlignVCenter);
  layout->addSpacing(LayoutConstants::WideHMargin);
  layout->addWidget(m_clearButton, 0, Qt::AlignVCenter);
  layout->addStretch(1);

  setLayout(layout);
}

void CurveShapeToolPage::syncFromTool()
{
  if (!m_tool)
  {
    return;
  }

  const auto& params = m_tool->parameters();
  const QSignalBlocker blockWidth{m_widthSpin};
  const QSignalBlocker blockCorners{m_cornerStyleCombo};
  const QSignalBlocker blockFaces{m_facesPer90Spin};
  const QSignalBlocker blockExtrude{m_extrudeOrientationCombo};
  const QSignalBlocker blockGroup{m_groupCheck};

  m_widthSpin->setValue(params.width);
  m_cornerStyleCombo->setCurrentIndex(
    m_cornerStyleCombo->findData(static_cast<int>(params.cornerStyle)));
  m_facesPer90Spin->setValue(static_cast<int>(params.facesPer90));
  m_facesPer90Spin->setEnabled(params.cornerStyle == CurveCornerStyle::Rounded);
  m_extrudeOrientationCombo->setCurrentIndex(
    m_extrudeOrientationCombo->findData(static_cast<int>(params.extrudeOrientation)));
  m_groupCheck->setChecked(pref(Preferences::GroupBrushesCreatedByShapeTool));
}

void CurveShapeToolPage::preferenceDidChange(const std::filesystem::path& path)
{
  if (path == Preferences::GroupBrushesCreatedByShapeTool.path && m_groupCheck)
  {
    const QSignalBlocker blockGroup{m_groupCheck};
    m_groupCheck->setChecked(pref(Preferences::GroupBrushesCreatedByShapeTool));
  }
}

void CurveShapeToolPage::returnFocusToMapView()
{
  if (!m_tool)
  {
    return;
  }

  for (auto* widget = parentWidget(); widget != nullptr; widget = widget->parentWidget())
  {
    if (auto* container = qobject_cast<SwitchableMapViewContainer*>(widget))
    {
      container->activateAndFocus();
      return;
    }
  }
}

void CurveShapeToolPage::widthChanged(const double value)
{
  if (m_tool)
  {
    m_tool->setWidth(value);
  }
}

void CurveShapeToolPage::cornerStyleChanged(const int index)
{
  if (m_tool && index >= 0)
  {
    const auto style =
      static_cast<CurveCornerStyle>(m_cornerStyleCombo->itemData(index).toInt());
    m_tool->setCornerStyle(style);
    returnFocusToMapView();
  }
}

void CurveShapeToolPage::facesPer90Changed(const int value)
{
  if (m_tool && value >= 1)
  {
    m_tool->setFacesPer90(static_cast<size_t>(value));
  }
}

void CurveShapeToolPage::extrudeOrientationChanged(const int index)
{
  if (m_tool && index >= 0)
  {
    const auto orientation = static_cast<CurveExtrudeOrientation>(
      m_extrudeOrientationCombo->itemData(index).toInt());
    m_tool->setExtrudeOrientation(orientation);
    returnFocusToMapView();
  }
}

void CurveShapeToolPage::groupChanged(const bool checked)
{
  if (!m_tool)
  {
    return;
  }
  setPref(Preferences::GroupBrushesCreatedByShapeTool, checked);
  returnFocusToMapView();
}

void CurveShapeToolPage::clearClicked()
{
  if (m_tool)
  {
    m_tool->clearCurve();
    returnFocusToMapView();
  }
}

} // namespace tb::ui
