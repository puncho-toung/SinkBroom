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

#include "ui/ElidingPushButton.h"

#include <QFontMetrics>
#include <QResizeEvent>
#include <QShowEvent>
#include <QStyle>
#include <QStyleOptionButton>

#include <algorithm>

namespace tb::ui
{

ElidingPushButton::ElidingPushButton(
  const QString& text, QWidget* parent, const Qt::TextElideMode mode)
  : QPushButton{parent}
  , m_elideMode{mode}
{
  setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
  setFullText(text);
}

const QString& ElidingPushButton::fullText() const
{
  return m_fullText;
}

void ElidingPushButton::setFullText(const QString& text)
{
  m_fullText = text;
  setToolTip(m_fullText);
  updateElidedText(width());
  updateGeometry();
}

QSize ElidingPushButton::sizeHint() const
{
  const auto fm = fontMetrics();
  const auto textSize = fm.size(Qt::TextShowMnemonic, m_fullText);
  QStyleOptionButton opt;
  initStyleOption(&opt);
  return style()->sizeFromContents(QStyle::CT_PushButton, &opt, textSize, this);
}

QSize ElidingPushButton::minimumSizeHint() const
{
  const auto fm = fontMetrics();
  const auto minTextSize = fm.size(Qt::TextShowMnemonic, QStringLiteral("XXXX\u2026"));
  QStyleOptionButton opt;
  initStyleOption(&opt);
  auto sz = style()->sizeFromContents(QStyle::CT_PushButton, &opt, minTextSize, this);
  sz.setWidth(std::max(sz.width(), 68));
  return sz;
}

void ElidingPushButton::resizeEvent(QResizeEvent* event)
{
  QPushButton::resizeEvent(event);
  updateElidedText(event ? event->size().width() : width());
}

void ElidingPushButton::showEvent(QShowEvent* event)
{
  QPushButton::showEvent(event);
  updateElidedText(width());
}

void ElidingPushButton::updateElidedText(const int availableWidth)
{
  const int hMargin = style()->pixelMetric(QStyle::PM_ButtonMargin, nullptr, this) * 2 + 8;
  const int textWidth = std::max(16, availableWidth - hMargin);
  const auto elided = fontMetrics().elidedText(m_fullText, m_elideMode, textWidth);
  if (QPushButton::text() != elided)
  {
    QPushButton::setText(elided);
  }
}

} // namespace tb::ui
