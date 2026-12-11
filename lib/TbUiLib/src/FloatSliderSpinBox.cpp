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

#include "ui/FloatSliderSpinBox.h"

#include <QDoubleSpinBox>
#include <QEvent>
#include <QHBoxLayout>
#include <QSignalBlocker>
#include <QSlider>

#include <algorithm>
#include <cmath>

namespace tb::ui
{

FloatSliderSpinBox::FloatSliderSpinBox(
  const double min,
  const double max,
  const double step,
  const double initial,
  const int decimals,
  QWidget* parent)
  : QWidget{parent}
  , m_min{min}
  , m_max{std::max(min, max)}
  , m_scale{std::pow(10.0, std::clamp(decimals, 0, 3))}
{
  auto* layout = new QHBoxLayout{this};
  layout->setContentsMargins(0, 0, 0, 0);
  layout->setSpacing(6);

  m_slider = new QSlider{Qt::Horizontal, this};
  m_slider->setFocusPolicy(Qt::StrongFocus);
  m_slider->setRange(toSliderValue(m_min), toSliderValue(m_max));
  const int sliderStep = std::max(1, static_cast<int>(std::lround(step * m_scale)));
  m_slider->setSingleStep(sliderStep);
  m_slider->setPageStep(std::max(sliderStep * 5, (m_slider->maximum() - m_slider->minimum()) / 10));
  m_slider->installEventFilter(this);

  m_spin = new QDoubleSpinBox{this};
  m_spin->setFocusPolicy(Qt::StrongFocus);
  m_spin->setRange(m_min, m_max);
  m_spin->setSingleStep(step);
  m_spin->setDecimals(std::clamp(decimals, 0, 3));
  m_spin->setFixedWidth(74);
  m_spin->installEventFilter(this);

  const double clampedInitial = std::clamp(initial, m_min, m_max);
  m_spin->setValue(clampedInitial);
  m_slider->setValue(toSliderValue(clampedInitial));

  layout->addWidget(m_slider, 1);
  layout->addWidget(m_spin, 0);
  setLayout(layout);

  connect(m_slider, &QSlider::valueChanged, this, [this](const int sliderVal) {
    const double v = std::clamp(fromSliderValue(sliderVal), m_min, m_max);
    {
      const auto block = QSignalBlocker{m_spin};
      m_spin->setValue(v);
    }
    emit valueChanged(m_spin->value());
  });

  connect(
    m_spin,
    qOverload<double>(&QDoubleSpinBox::valueChanged),
    this,
    [this](const double spinVal) {
      {
        const auto block = QSignalBlocker{m_slider};
        m_slider->setValue(toSliderValue(spinVal));
      }
      emit valueChanged(spinVal);
    });

  connect(m_slider, &QSlider::sliderPressed, this, &FloatSliderSpinBox::sliderPressed);
  connect(m_slider, &QSlider::sliderReleased, this, &FloatSliderSpinBox::sliderReleased);
}

double FloatSliderSpinBox::value() const
{
  return m_spin->value();
}

void FloatSliderSpinBox::setValue(const double value)
{
  const double clamped = std::clamp(value, m_min, m_max);
  const bool changed = std::abs(clamped - m_spin->value()) > (0.5 / (m_scale * 10.0));
  {
    const auto blockSpin = QSignalBlocker{m_spin};
    const auto blockSlider = QSignalBlocker{m_slider};
    m_spin->setValue(clamped);
    m_slider->setValue(toSliderValue(clamped));
  }
  if (changed && !signalsBlocked())
  {
    emit valueChanged(m_spin->value());
  }
}

void FloatSliderSpinBox::setSuffix(const QString& suffix)
{
  m_spin->setSuffix(suffix);
}

void FloatSliderSpinBox::setControlToolTip(const QString& tip)
{
  setToolTip(tip);
  m_slider->setToolTip(tip);
  m_spin->setToolTip(tip);
}

QSlider* FloatSliderSpinBox::slider() const
{
  return m_slider;
}

QDoubleSpinBox* FloatSliderSpinBox::spinBox() const
{
  return m_spin;
}

bool FloatSliderSpinBox::eventFilter(QObject* watched, QEvent* event)
{
  if (event->type() == QEvent::Wheel && (watched == m_slider || watched == m_spin))
  {
    if (auto* w = qobject_cast<QWidget*>(watched); w && !w->hasFocus())
    {
      event->ignore();
      return true;
    }
  }
  return QWidget::eventFilter(watched, event);
}

int FloatSliderSpinBox::toSliderValue(const double v) const
{
  return static_cast<int>(std::lround(std::clamp(v, m_min, m_max) * m_scale));
}

double FloatSliderSpinBox::fromSliderValue(const int v) const
{
  return static_cast<double>(v) / m_scale;
}

} // namespace tb::ui
