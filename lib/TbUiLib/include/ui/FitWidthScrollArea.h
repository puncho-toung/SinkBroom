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

#include <QPointer>
#include <QScrollArea>

class QEvent;
class QObject;
class QWidget;

namespace tb::ui
{

class FitWidthScrollArea : public QScrollArea
{
  Q_OBJECT
private:
  QPointer<QWidget> m_watchedWidget;
  int m_extraMinimumContentWidth = 0;

public:
  explicit FitWidthScrollArea(QWidget* parent = nullptr);

  void setWidget(QWidget* widget);
  void setExtraMinimumContentWidth(int width);
  int extraMinimumContentWidth() const;

  QSize minimumSizeHint() const override;
  QSize sizeHint() const override;

protected:
  bool eventFilter(QObject* watched, QEvent* event) override;
  void changeEvent(QEvent* event) override;
};

} // namespace tb::ui
