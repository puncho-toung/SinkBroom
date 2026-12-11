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

#include <QPushButton>
#include <QString>

class QResizeEvent;
class QShowEvent;

namespace tb::ui
{

/**
 * QPushButton whose label elides with "..." when constrained to a narrower width,
 * keeping its full label in the tooltip so neighboring buttons are never pushed off-screen.
 */
class ElidingPushButton : public QPushButton
{
  Q_OBJECT
private:
  QString m_fullText;
  Qt::TextElideMode m_elideMode = Qt::ElideRight;

public:
  explicit ElidingPushButton(
    const QString& text, QWidget* parent = nullptr, Qt::TextElideMode mode = Qt::ElideRight);

  const QString& fullText() const;
  void setFullText(const QString& text);

  QSize sizeHint() const override;
  QSize minimumSizeHint() const override;

protected:
  void resizeEvent(QResizeEvent* event) override;
  void showEvent(QShowEvent* event) override;

private:
  void updateElidedText(int availableWidth);
};

} // namespace tb::ui
