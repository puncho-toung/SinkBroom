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

#pragma once

#include "ui/PreferencePane.h"

class QSortFilterProxyModel;
class QTabBar;
class QTableView;
class QWidget;

namespace tb::ui
{
class AppController;
class KeyboardShortcutFilterProxyModel;
class KeyboardShortcutModel;
class MapDocument;

class KeyboardPreferencePane : public PreferencePane
{
  Q_OBJECT
private:
  AppController& m_appController;
  QTabBar* m_categoryTabs = nullptr;
  QTableView* m_table = nullptr;
  KeyboardShortcutModel* m_model = nullptr;
  KeyboardShortcutFilterProxyModel* m_proxy = nullptr;

public:
  explicit KeyboardPreferencePane(
    AppController& appController, MapDocument* document, QWidget* parent = nullptr);

  QTabBar* categoryTabs() const { return m_categoryTabs; }
  QTableView* tableView() const { return m_table; }
  KeyboardShortcutModel* shortcutModel() const { return m_model; }
  QSortFilterProxyModel* proxyModel() const;

private:
  void updateCategoryTabTitles();
  bool canResetToDefaults() override;
  void doResetToDefaults() override;
  void updateControls() override;
  bool validate() override;
};

} // namespace tb::ui
