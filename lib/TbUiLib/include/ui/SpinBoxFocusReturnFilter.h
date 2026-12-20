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

#include <QAbstractSpinBox>
#include <QEvent>
#include <QKeyEvent>
#include <QLineEdit>
#include <QObject>
#include <QPointer>
#include <QTimer>
#include <QWidget>

#include <functional>
#include <utility>

namespace tb::ui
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
    m_spinBox->setFocusPolicy(Qt::ClickFocus);
    m_spinBox->installEventFilter(this);
    if (auto* edit = m_spinBox->findChild<QLineEdit*>())
    {
      edit->installEventFilter(this);
    }
    QObject::connect(
      m_spinBox, &QAbstractSpinBox::editingFinished, this, [this]() {
        if (m_spinBox && m_spinBox->hasFocus())
        {
          m_spinBox->clearFocus();
          if (m_returnFocus)
          {
            m_returnFocus();
          }
        }
      });
  }

  bool eventFilter(QObject* watched, QEvent* event) override
  {
    if (!m_spinBox)
    {
      return false;
    }

    if (event->type() == QEvent::KeyPress)
    {
      auto* keyEvent = static_cast<QKeyEvent*>(event);
      if (keyEvent->key() == Qt::Key_Escape)
      {
        m_spinBox->clearFocus();
        if (m_returnFocus)
        {
          m_returnFocus();
        }
        return true;
      }
    }
    else if (watched == m_spinBox && event->type() == QEvent::MouseButtonRelease)
    {
      QTimer::singleShot(0, this, [this]() {
        if (m_spinBox)
        {
          m_spinBox->clearFocus();
          if (m_returnFocus)
          {
            m_returnFocus();
          }
        }
      });
    }
    return QObject::eventFilter(watched, event);
  }
};

inline void installSpinBoxFocusReturnFilters(
  QWidget& root, std::function<void()> returnFocus = {})
{
  for (auto* spinBox : root.findChildren<QAbstractSpinBox*>())
  {
    if (spinBox)
    {
      new SpinBoxFocusReturnFilter{*spinBox, returnFocus};
    }
  }
}

} // namespace tb::ui
