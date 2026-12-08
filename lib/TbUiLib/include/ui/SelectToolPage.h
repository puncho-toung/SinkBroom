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

#include <QWidget>

#include "base/NotifierConnection.h"

class QCheckBox;

namespace tb::ui
{
class MarqueeSelectTool;

class SelectToolPage : public QWidget
{
  Q_OBJECT
private:
  MarqueeSelectTool& m_tool;
  QCheckBox* m_encloseCheckBox = nullptr;
  NotifierConnection m_notifierConnection;

public:
  explicit SelectToolPage(MarqueeSelectTool& tool, QWidget* parent = nullptr);

private:
  void createGui();
  void encloseModeDidChange(bool enclose);
};

} // namespace tb::ui
