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

#include <QString>

#include "base/NotifierConnection.h"
#include "ui/ProblemCategories.h"
#include "ui/SidebarPanel.h"

#include <array>
#include <filesystem>

class QCheckBox;
class QComboBox;
class QStackedLayout;
class QWidget;

namespace tb
{
namespace mdl
{
class Issue;
} // namespace mdl

namespace ui
{
class FlagsPopupEditor;
class IssueBrowserView;
class MapDocument;

class IssueBrowser : public SidebarPanel
{
  Q_OBJECT
public:
  static constexpr auto PanelId = "Issues";

private:
  static const int SelectObjectsCommandId = 1;
  static const int ShowIssuesCommandId = 2;
  static const int HideIssuesCommandId = 3;
  static const int FixObjectsBaseId = 4;

  MapDocument& m_document;
  IssueBrowserView* m_view = nullptr;
  QComboBox* m_categoryCombo = nullptr;
  QCheckBox* m_showHiddenIssuesCheckBox = nullptr;
  FlagsPopupEditor* m_filterEditor = nullptr;
  std::array<int, IssueFilterCount> m_filterComboIndices{};
  IssueCategoryCounts m_displayedCounts{};
  bool m_displayedCountsInitialized = false;

  NotifierConnection m_notifierConnection;

public:
  explicit IssueBrowser(MapDocument& document, QWidget* parent = nullptr);

  QString panelId() const override;
  QString title() const override;
  std::filesystem::path iconPath() const override;
  bool shownByDefault() const override;
  Qt::DockWidgetArea defaultArea() const override;

  IssueFilter selectedCategory() const;
  void setSelectedCategory(IssueFilter filter);

private:
  QWidget* createControlBar();
  void connectObservers();

  void updateFilterFlags();
  void resetCategoryFilter();
  void updateCategoryCounts();

  void categoryFilterChanged(int index);
  void showHiddenIssuesChanged();
  void filterChanged(size_t index, int value, int setFlag, int mixedFlag);
};

} // namespace ui
} // namespace tb
