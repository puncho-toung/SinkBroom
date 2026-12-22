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

#include <QEvent>
#include <QScrollBar>
#include <QStyle>

#include "ui/FitWidthScrollArea.h"

#include <algorithm>

namespace tb::ui
{

FitWidthScrollArea::FitWidthScrollArea(QWidget* parent)
  : QScrollArea{parent}
{
  setWidgetResizable(true);
  setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  setFrameShape(QFrame::NoFrame);
}

void FitWidthScrollArea::setWidget(QWidget* widget)
{
  if (m_watchedWidget)
  {
    m_watchedWidget->removeEventFilter(this);
  }
  QScrollArea::setWidget(widget);
  m_watchedWidget = widget;
  if (m_watchedWidget)
  {
    m_watchedWidget->installEventFilter(this);
  }
  updateGeometry();
}

void FitWidthScrollArea::setExtraMinimumContentWidth(const int width)
{
  const auto clamped = std::max(0, width);
  if (m_extraMinimumContentWidth != clamped)
  {
    m_extraMinimumContentWidth = clamped;
    updateGeometry();
  }
}

int FitWidthScrollArea::extraMinimumContentWidth() const
{
  return m_extraMinimumContentWidth;
}

QSize FitWidthScrollArea::minimumSizeHint() const
{
  const auto baseHint = QScrollArea::minimumSizeHint();
  const auto contentMinW = widget() ? std::max(0, widget()->minimumSizeHint().width()) : 0;
  const auto requiredContentW = std::max(contentMinW, m_extraMinimumContentWidth);

  int vBarW = verticalScrollBar() ? verticalScrollBar()->sizeHint().width() : 0;
  if (vBarW <= 0)
  {
    vBarW = style()->pixelMetric(QStyle::PM_ScrollBarExtent, nullptr, this);
  }

  return QSize{
    std::max(baseHint.width(), requiredContentW + vBarW + 2 * frameWidth()),
    baseHint.height(),
  };
}

QSize FitWidthScrollArea::sizeHint() const
{
  const auto baseHint = QScrollArea::sizeHint();
  const auto minHint = minimumSizeHint();
  return QSize{std::max(baseHint.width(), minHint.width()), baseHint.height()};
}

bool FitWidthScrollArea::eventFilter(QObject* watched, QEvent* event)
{
  if (watched == m_watchedWidget && event)
  {
    switch (event->type())
    {
    case QEvent::LayoutRequest:
    case QEvent::StyleChange:
    case QEvent::FontChange:
      updateGeometry();
      break;
    default:
      break;
    }
  }
  return QScrollArea::eventFilter(watched, event);
}

void FitWidthScrollArea::changeEvent(QEvent* event)
{
  QScrollArea::changeEvent(event);
  if (
    event
    && (event->type() == QEvent::StyleChange || event->type() == QEvent::FontChange))
  {
    updateGeometry();
  }
}

} // namespace tb::ui
