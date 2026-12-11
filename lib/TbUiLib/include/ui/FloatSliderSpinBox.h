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

#pragma once

#include <QString>
#include <QWidget>

class QDoubleSpinBox;
class QEvent;
class QSlider;

namespace tb::ui
{

/**
 * Compact horizontal slider paired with a numeric QDoubleSpinBox for continuous
 * floating-point adjustments (e.g. Material Assembler filter and lighting controls).
 * Ignores wheel events when unfocused so scrolling a parent QScrollArea never
 * accidentally scrubs values.
 */
class FloatSliderSpinBox : public QWidget
{
  Q_OBJECT
public:
  FloatSliderSpinBox(
    double min,
    double max,
    double step,
    double initial,
    int decimals = 2,
    QWidget* parent = nullptr);

  double value() const;
  void setValue(double value);

  void setSuffix(const QString& suffix);
  void setControlToolTip(const QString& tip);

  QSlider* slider() const;
  QDoubleSpinBox* spinBox() const;

signals:
  void valueChanged(double value);
  void sliderPressed();
  void sliderReleased();

protected:
  bool eventFilter(QObject* watched, QEvent* event) override;

private:
  int toSliderValue(double v) const;
  double fromSliderValue(int v) const;

  QSlider* m_slider = nullptr;
  QDoubleSpinBox* m_spin = nullptr;
  double m_min = 0.0;
  double m_max = 1.0;
  double m_scale = 100.0;
};

} // namespace tb::ui
