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

#include "ui/ElidedLabel.h"

#include <QBoxLayout>
#include <QLabel>
#include <QResizeEvent>

namespace tb::ui
{

ElidedLabel::ElidedLabel(
  const QString& text, const Qt::TextElideMode elideMode, QWidget* parent)
  : QWidget{parent}
  , m_label{new QLabel{this}}
  , m_elideMode{elideMode}
{
  setContentsMargins(0, 0, 0, 0);
  setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
  setText(text);
}

ElidedLabel::ElidedLabel(const Qt::TextElideMode elideMode, QWidget* parent)
  : ElidedLabel{"", elideMode, parent}
{
}

const QString& ElidedLabel::text() const
{
  return m_fullText;
}

void ElidedLabel::setFullToolTip(QString toolTip)
{
  m_fullToolTip = std::move(toolTip);
  const int w = contentsRect().width() > 0 ? contentsRect().width() : width();
  updateElidedText(w);
}

void ElidedLabel::setText(const QString& text)
{
  m_fullText = text;
  const int w = contentsRect().width() > 0 ? contentsRect().width() : width();
  updateElidedText(w);
  updateGeometry();
}

void ElidedLabel::updateElidedText(const int width)
{
  m_elidedText = m_label->fontMetrics().elidedText(m_fullText, m_elideMode, width);
  m_label->setText(m_elidedText);
  if (!m_fullToolTip.isEmpty())
  {
    m_label->setToolTip(m_fullToolTip);
  }
  else if (m_elidedText.length() < m_fullText.length())
  {
    m_label->setToolTip(m_fullText);
  }
  else
  {
    m_label->setToolTip("");
  }
}

QSize ElidedLabel::sizeHint() const
{
  const auto margins = contentsMargins();
  const auto fm = m_label->fontMetrics();
  const int textW =
    m_fullText.isEmpty() ? 0 : std::clamp(fm.horizontalAdvance(m_fullText), 32, 120);
  const int textH = std::max(fm.height(), m_label->sizeHint().height());
  return {
    textW + margins.left() + margins.right(),
    textH + margins.top() + margins.bottom(),
  };
}

QSize ElidedLabel::minimumSizeHint() const
{
  return {-1, m_label->sizeHint().height()};
}

void ElidedLabel::resizeEvent(QResizeEvent* event)
{
  QWidget::resizeEvent(event);
  const auto cr = contentsRect();
  updateElidedText(cr.width() > 0 ? cr.width() : event->size().width());
  m_label->setGeometry(cr);
}

} // namespace tb::ui
