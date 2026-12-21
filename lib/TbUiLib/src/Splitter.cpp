/*
 Copyright (C) 2010 Kristian Duske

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

#include "ui/Splitter.h"

#include <QColor>
#include <QDebug>
#include <QPaintEvent>
#include <QPainter>
#include <QtSystemDetection>

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace tb::ui
{
namespace
{

QColor blendColors(const QColor& a, const QColor& b, const double t)
{
  const auto clamped = std::clamp(t, 0.0, 1.0);
  const auto inv = 1.0 - clamped;
  return QColor{
    static_cast<int>(std::lround(a.red() * inv + b.red() * clamped)),
    static_cast<int>(std::lround(a.green() * inv + b.green() * clamped)),
    static_cast<int>(std::lround(a.blue() * inv + b.blue() * clamped)),
    static_cast<int>(std::lround(a.alpha() * inv + b.alpha() * clamped)),
  };
}

} // namespace

SplitterHandle::SplitterHandle(
  const Qt::Orientation orientation, const DrawKnob drawKnob, QSplitter* parent)
  : QSplitterHandle{orientation, parent}
  , m_drawKnob{drawKnob == DrawKnob::Yes}
{
}

QSize SplitterHandle::sizeHint() const
{
  return {6, 6};
}

void SplitterHandle::paintEvent(QPaintEvent* event)
{
  const auto rect = event->rect();

  const auto windowColor = palette().color(QPalette::Window);
  const auto midColor = palette().color(QPalette::Mid);
  const auto midlightColor = palette().color(QPalette::Midlight);
  const bool isDarkWithAccentMid =
    windowColor.lightness() < 128 && midColor.lightness() > windowColor.lightness() + 35;

  const auto barColor =
    isDarkWithAccentMid ? blendColors(windowColor, midColor, 0.42) : midColor;
  const auto knobColor =
    isDarkWithAccentMid ? blendColors(windowColor, midlightColor, 0.65) : midlightColor;

  auto painter = QPainter{this};
  painter.setPen(Qt::NoPen);
  painter.fillRect(rect, QBrush{barColor});

  if (m_drawKnob)
  {
    const auto knob = QRect{rect.center() - QPoint{20, 20}, QSize{40, 40}};
    painter.fillRect(knob.intersected(rect.adjusted(+1, +1, -1, -1)), QBrush{knobColor});
  }
}

Splitter::Splitter(
  const Qt::Orientation orientation, const DrawKnob drawKnob, QWidget* parent)
  : QSplitter{orientation, parent}
  , m_drawKnob{drawKnob}
{
#if defined(Q_OS_MACOS)
  connect(this, &QSplitter::splitterMoved, this, &Splitter::doSplitterMoved);
#endif
}

Splitter::Splitter(const Qt::Orientation orientation, QWidget* parent)
  : Splitter{orientation, DrawKnob::Yes, parent}
{
}

Splitter::Splitter(const DrawKnob drawKnob, QWidget* parent)
  : QSplitter{parent}
  , m_drawKnob{drawKnob}
{
#if defined(Q_OS_MACOS)
  connect(this, &QSplitter::splitterMoved, this, &Splitter::doSplitterMoved);
#endif
}

Splitter::Splitter(QWidget* parent)
  : Splitter{DrawKnob::Yes, parent}
{
}

QSplitterHandle* Splitter::createHandle()
{
  return new SplitterHandle{orientation(), m_drawKnob, this};
}

#if defined(Q_OS_MACOS)
void Splitter::doSplitterMoved()
{
  for (int i = 0; i < count(); ++i)
  {
    auto* widget = this->widget(i);
    widget->repaint();
  }
}
#endif

} // namespace tb::ui
