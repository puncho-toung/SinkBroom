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

#include <QEvent>
#include <QMouseEvent>
#include <QObject>
#include <QPaintEvent>
#include <QPainter>
#include <QRectF>
#include <QVariant>
#include <QtSystemDetection>

#include "ui/SinkChromeStyle.h"

namespace tb::ui
{
namespace
{

constexpr auto SplitterPressedProperty = "_sinkSplitterPressed";

class SplitterHandleInteractionFilter : public QObject
{
public:
  explicit SplitterHandleInteractionFilter(QSplitterHandle* handle)
    : QObject{handle}
    , m_handle{handle}
  {
  }

protected:
  bool eventFilter(QObject* watched, QEvent* event) override
  {
    if (watched == m_handle && event)
    {
      switch (event->type())
      {
      case QEvent::HoverEnter:
      case QEvent::HoverLeave:
        m_handle->update();
        break;
      case QEvent::MouseButtonPress:
        if (static_cast<QMouseEvent*>(event)->button() == Qt::LeftButton)
        {
          m_handle->setProperty(SplitterPressedProperty, true);
          m_handle->update();
        }
        break;
      case QEvent::MouseButtonRelease:
        if (static_cast<QMouseEvent*>(event)->button() == Qt::LeftButton)
        {
          m_handle->setProperty(SplitterPressedProperty, false);
          m_handle->update();
        }
        break;
      case QEvent::UngrabMouse:
      case QEvent::Hide:
        if (m_handle->property(SplitterPressedProperty).toBool())
        {
          m_handle->setProperty(SplitterPressedProperty, false);
          m_handle->update();
        }
        break;
      default:
        break;
      }
    }
    return QObject::eventFilter(watched, event);
  }

private:
  QSplitterHandle* m_handle;
};

} // namespace

SplitterHandle::SplitterHandle(
  const Qt::Orientation orientation, const DrawKnob drawKnob, QSplitter* parent)
  : QSplitterHandle{orientation, parent}
  , m_drawKnob{drawKnob == DrawKnob::Yes}
{
  setAttribute(Qt::WA_Hover, true);
  installEventFilter(new SplitterHandleInteractionFilter{this});
}

QSize SplitterHandle::sizeHint() const
{
  return {6, 6};
}

void SplitterHandle::paintEvent(QPaintEvent* /* event */)
{
  auto painter = QPainter{this};
  const auto state = SurfaceState{
    .enabled = isEnabled(),
    .hovered = underMouse(),
    .pressed = property(SplitterPressedProperty).toBool(),
    .active = m_drawKnob,
    .vertical = (orientation() == Qt::Horizontal),
  };
  SinkChromeStyle::drawSurface(
    painter, QRectF{rect()}, SurfaceRole::SplitterHandle, state, this);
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
