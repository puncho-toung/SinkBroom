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

#include <QColor>
#include <QMutex>
#include <QString>

#include "base/Logger.h"
#include "base/LoggerCache.h"
#include "ui/ProblemCategories.h"
#include "ui/SidebarPanel.h"

#include <array>
#include <cstddef>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

class QComboBox;
class QEvent;
class QObject;
class QTextEdit;
class QTimer;
class QWidget;

namespace tb::ui
{
class Console : public SidebarPanel, public Logger
{
  Q_OBJECT
public:
  static constexpr auto PanelId = "Console";
  static constexpr size_t DefaultMaxStoredEntries = 20'000;

private:
  struct Entry
  {
    LogLevel level;
    ConsoleCategory category;
    size_t blockCount;
    std::string message;
  };

  QComboBox* m_categoryCombo = nullptr;
  QTextEdit* m_textView = nullptr;
  QTimer* m_timer = nullptr;

  LoggerCache m_cache;
  QMutex m_cacheMutex;

  std::vector<Entry> m_entries;
  size_t m_head = 0;
  size_t m_size = 0;
  size_t m_maxStoredEntries = DefaultMaxStoredEntries;
  ConsoleFilter m_activeFilter = ConsoleFilter::AllMessages;
  ConsoleCategoryCounts m_counts{};
  ConsoleCategoryCounts m_displayedCounts{};
  bool m_displayedCountsInitialized = false;
  std::array<int, ConsoleFilterCount> m_filterComboIndices{};
  std::array<QColor, 4> m_lastRenderedColors{};

public:
  explicit Console(
    QWidget* parent = nullptr, size_t maxStoredEntries = DefaultMaxStoredEntries);

  QString panelId() const override;
  QString title() const override;
  std::filesystem::path iconPath() const override;
  bool shownByDefault() const override;
  Qt::DockWidgetArea defaultArea() const override;

  void clear();
  ConsoleFilter activeFilter() const;
  void setActiveFilter(ConsoleFilter filter);
  const ConsoleCategoryCounts& categoryCounts() const;

protected:
  bool eventFilter(QObject* watched, QEvent* event) override;

private:
  const Entry& entryAt(size_t logicalIndex) const;
  void pushEntry(Entry entry);
  void clearEntries();

  QWidget* createControlBar();
  void doLog(LogLevel level, std::string_view message) override;
  void logToDebugOut(LogLevel level, const std::string& message);

  void logCachedMessages();
  void rebuildTextView();
  void updateCategoryDropdownLabels();
  void categoryFilterChanged(int index);

  void showContextMenu(const QPoint& pos);
};

} // namespace tb::ui
