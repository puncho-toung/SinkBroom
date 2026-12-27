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

#include "ui/Console.h"

#include <QAbstractItemView>
#include <QComboBox>
#include <QDebug>
#include <QEvent>
#include <QHBoxLayout>
#include <QLabel>
#include <QMenu>
#include <QMutexLocker>
#include <QPalette>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QSizePolicy>
#include <QTextCharFormat>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextEdit>
#include <QTimer>
#include <QVBoxLayout>
#include <QVariant>

#include "base/Macros.h"
#include "ui/BorderLine.h"
#include "ui/FileLogger.h"
#include "ui/FixedWidthFont.h"
#include "ui/QThreadUtils.h"
#include "ui/ViewConstants.h"

#include "kd/contracts.h"

#include <algorithm>
#include <array>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace tb::ui
{
namespace
{

constexpr std::array<ConsoleFilter, ConsoleFilterCount> AllConsoleFilters = {
  ConsoleFilter::AllMessages,
  ConsoleFilter::AllWarningsAndErrors,
  ConsoleFilter::MaterialsAndShaders,
  ConsoleFilter::ModelsAndSkins,
  ConsoleFilter::EntitiesAndDefinitions,
  ConsoleFilter::MapAndGeometry,
  ConsoleFilter::LitPreview,
  ConsoleFilter::AasTerrainPrefabs,
  ConsoleFilter::Other,
};

constexpr size_t filterIndex(const ConsoleFilter filter)
{
  return static_cast<size_t>(filter);
}

size_t logLevelIndex(const LogLevel level)
{
  switch (level)
  {
  case LogLevel::Debug:
    return 0;
  case LogLevel::Info:
    return 1;
  case LogLevel::Warn:
    return 2;
  case LogLevel::Error:
    return 3;
    switchDefault();
  }
}

QColor getForegroundColor(const LogLevel level, const QPalette& palette)
{
  // NOTE: QPalette::Text is the correct color role for contrast against QPalette::Base
  // which is the background of text entry widgets
  const bool lightBase = palette.color(QPalette::Base).lightness() >= 128;

  switch (level)
  {
  case LogLevel::Debug:
    return palette.color(QPalette::Disabled, QPalette::Text);
  case LogLevel::Info:
    return palette.color(QPalette::Normal, QPalette::Text);
  case LogLevel::Warn:
    return lightBase ? QColor{122, 69, 0} : QColor{245, 190, 65};
  case LogLevel::Error:
    return lightBase ? QColor{155, 20, 32} : QColor{250, 30, 60};
    switchDefault();
  }
}

std::array<QColor, 4> resolveForegroundColors(const QPalette& palette)
{
  auto colors = std::array<QColor, 4>{};
  for (const auto level :
       {LogLevel::Debug, LogLevel::Info, LogLevel::Warn, LogLevel::Error})
  {
    colors[logLevelIndex(level)] = getForegroundColor(level, palette);
  }
  return colors;
}

std::array<QTextCharFormat, 4> makeLogFormats(const QPalette& palette)
{
  const auto font = Fonts::fixedWidthFont();
  const auto colors = resolveForegroundColors(palette);
  auto formats = std::array<QTextCharFormat, 4>{};

  for (size_t i = 0; i < formats.size(); ++i)
  {
    formats[i].setForeground(QBrush{colors[i]});
    formats[i].setFont(font);
  }

  return formats;
}

size_t normalizeMessageAndCountBlocks(std::string& message)
{
  size_t writePos = 0;
  size_t newlines = 0;
  const size_t len = message.size();

  for (size_t readPos = 0; readPos < len;)
  {
    const auto b0 = static_cast<unsigned char>(message[readPos]);
    if (b0 == '\r')
    {
      if (readPos + 1 < len && message[readPos + 1] == '\n')
      {
        readPos += 2;
      }
      else
      {
        ++readPos;
      }
      message[writePos++] = '\n';
      ++newlines;
    }
    else if (b0 == '\n')
    {
      message[writePos++] = '\n';
      ++newlines;
      ++readPos;
    }
    else if (
      b0 == 0xE2 && readPos + 2 < len
      && static_cast<unsigned char>(message[readPos + 1]) == 0x80
      && static_cast<unsigned char>(message[readPos + 2]) == 0xA9)
    {
      message[writePos++] = '\n';
      ++newlines;
      readPos += 3;
    }
    else if (
      b0 == 0xEF && readPos + 2 < len
      && static_cast<unsigned char>(message[readPos + 1]) == 0xB7
      && (static_cast<unsigned char>(message[readPos + 2]) == 0x90
          || static_cast<unsigned char>(message[readPos + 2]) == 0x91))
    {
      message[writePos++] = ' ';
      readPos += 3;
    }
    else
    {
      message[writePos++] = message[readPos++];
    }
  }

  message.resize(writePos);
  return newlines + size_t{1};
}

QString formatFilterLabel(const ConsoleFilter filter, const size_t count)
{
  const auto label = consoleFilterLabel(filter);
  return QStringLiteral("%1 (%2)")
    .arg(QString::fromUtf8(label.data(), static_cast<qsizetype>(label.size())))
    .arg(static_cast<qulonglong>(count));
}

template <typename GetEntry>
void appendBatchedRuns(
  QTextCursor& cursor,
  const std::array<QTextCharFormat, 4>& formats,
  const size_t count,
  const GetEntry& getEntry,
  const ConsoleFilter activeFilter)
{
  auto run = std::string{};
  bool hasRun = false;
  auto runLevel = LogLevel::Info;

  const auto flushRun = [&]() {
    if (!run.empty())
    {
      cursor.insertText(
        QString::fromUtf8(run.data(), static_cast<qsizetype>(run.size())),
        formats[logLevelIndex(runLevel)]);
      run.clear();
    }
  };

  for (size_t i = 0; i < count; ++i)
  {
    const auto& entry = getEntry(i);
    if (!consoleEntryMatchesFilter(entry.level, entry.category, activeFilter))
    {
      continue;
    }

    if (hasRun && entry.level != runLevel)
    {
      flushRun();
    }

    runLevel = entry.level;
    hasRun = true;
    run.append(entry.message);
    run.push_back('\n');
  }

  flushRun();
}

} // namespace

Console::Console(QWidget* parent, const size_t maxStoredEntries)
  : SidebarPanel{parent}
  , m_timer{new QTimer{this}}
  , m_maxStoredEntries{maxStoredEntries}
{
  // no lower than the info panel that held this page
  setMinimumHeight(100);

  m_textView = new QTextEdit{};
  m_textView->setReadOnly(true);
  m_textView->setUndoRedoEnabled(false);
  m_textView->setWordWrapMode(QTextOption::NoWrap);
  // with QTextEdit::WidgetWidth, the whole log would be laid out again on every width
  // change, although no line wraps
  m_textView->setLineWrapMode(QTextEdit::NoWrap);
  m_textView->setContextMenuPolicy(Qt::CustomContextMenu);
  connect(
    m_textView, &QWidget::customContextMenuRequested, this, &Console::showContextMenu);

  auto* sizer = new QVBoxLayout{};
  sizer->setContentsMargins(0, 0, 0, 0);
  sizer->setSpacing(0);
  sizer->addWidget(createControlBar(), 0);
  sizer->addWidget(new BorderLine{}, 0);
  sizer->addWidget(m_textView, 1);
  setLayout(sizer);

  m_lastRenderedColors = resolveForegroundColors(m_textView->palette());
  m_textView->installEventFilter(this);

  connect(m_timer, &QTimer::timeout, this, &Console::logCachedMessages);
  m_timer->start(50);
}

QString Console::panelId() const
{
  return QString::fromLatin1(PanelId);
}

QString Console::title() const
{
  return tr("Console");
}

std::filesystem::path Console::iconPath() const
{
  return "Console.svg";
}

bool Console::shownByDefault() const
{
  return true;
}

Qt::DockWidgetArea Console::defaultArea() const
{
  return Qt::BottomDockWidgetArea;
}

void Console::clear()
{
  contract_pre(isMainThread());

  auto pending = std::vector<std::pair<LogLevel, std::string>>{};
  {
    auto lock = QMutexLocker{&m_cacheMutex};
    m_cache.getCachedMessages([&pending](const auto level, const auto& message) {
      pending.emplace_back(level, message);
    });
  }

  for (const auto& [level, message] : pending)
  {
    logToDebugOut(level, message);
    FileLogger::instance().log(level, message);
  }

  clearEntries();
  m_counts = {};
  m_textView->clear();
  updateCategoryDropdownLabels();
}

ConsoleFilter Console::activeFilter() const
{
  return m_activeFilter;
}

void Console::setActiveFilter(const ConsoleFilter filter)
{
  const auto rawFilter = static_cast<int>(filter);
  contract_pre(
    rawFilter >= 0 && static_cast<size_t>(rawFilter) < m_filterComboIndices.size());

  if (m_activeFilter == filter)
  {
    return;
  }

  m_activeFilter = filter;
  if (m_categoryCombo)
  {
    const auto comboIndex = m_filterComboIndices[filterIndex(filter)];
    if (m_categoryCombo->currentIndex() != comboIndex)
    {
      const auto blocker = QSignalBlocker{m_categoryCombo};
      m_categoryCombo->setCurrentIndex(comboIndex);
    }
  }

  rebuildTextView();
}

const ConsoleCategoryCounts& Console::categoryCounts() const
{
  return m_counts;
}

bool Console::eventFilter(QObject* watched, QEvent* event)
{
  if (
    watched == m_textView && event
    && (event->type() == QEvent::PaletteChange || event->type() == QEvent::StyleChange))
  {
    const auto currentColors = resolveForegroundColors(m_textView->palette());
    if (currentColors != m_lastRenderedColors)
    {
      m_lastRenderedColors = currentColors;
      if (m_size > 0)
      {
        rebuildTextView();
      }
    }
  }

  return SidebarPanel::eventFilter(watched, event);
}

const Console::Entry& Console::entryAt(const size_t logicalIndex) const
{
  contract_pre(logicalIndex < m_size);
  return m_entries[(m_head + logicalIndex) % m_entries.size()];
}

void Console::pushEntry(Entry entry)
{
  contract_pre(m_maxStoredEntries > 0);
  if (m_entries.size() < m_maxStoredEntries)
  {
    contract_assert(m_head == 0 && m_size == m_entries.size());
    m_entries.push_back(std::move(entry));
    ++m_size;
  }
  else if (m_size < m_entries.size())
  {
    m_entries[(m_head + m_size) % m_entries.size()] = std::move(entry);
    ++m_size;
  }
  else
  {
    m_entries[m_head] = std::move(entry);
    m_head = (m_head + size_t{1}) % m_entries.size();
  }
}

void Console::clearEntries()
{
  m_entries.clear();
  m_head = 0;
  m_size = 0;
}

QWidget* Console::createControlBar()
{
  auto* bar = new QWidget{};
  auto* categoryLabel = new QLabel{tr("Category:")};

  m_categoryCombo = new QComboBox{};
  m_categoryCombo->setObjectName("Console_CategoryCombo");
  m_categoryCombo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
  m_categoryCombo->setMinimumContentsLength(8);
  m_categoryCombo->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
  m_categoryCombo->setMaximumWidth(260);
  m_categoryCombo->setToolTip(tr("Filter console messages by category"));

  const auto addFilterItem = [this](const ConsoleFilter filter) {
    const auto comboIndex = m_categoryCombo->count();
    m_categoryCombo->addItem(
      formatFilterLabel(filter, 0), QVariant{static_cast<int>(filter)});
    m_filterComboIndices[filterIndex(filter)] = comboIndex;
  };

  addFilterItem(ConsoleFilter::AllMessages);
  addFilterItem(ConsoleFilter::AllWarningsAndErrors);
  m_categoryCombo->insertSeparator(m_categoryCombo->count());
  addFilterItem(ConsoleFilter::MaterialsAndShaders);
  addFilterItem(ConsoleFilter::ModelsAndSkins);
  addFilterItem(ConsoleFilter::EntitiesAndDefinitions);
  addFilterItem(ConsoleFilter::MapAndGeometry);
  addFilterItem(ConsoleFilter::LitPreview);
  addFilterItem(ConsoleFilter::AasTerrainPrefabs);
  addFilterItem(ConsoleFilter::Other);

  if (auto* popupView = m_categoryCombo->view())
  {
    const auto fm = m_categoryCombo->fontMetrics();
    int maxLabelWidth = 0;
    for (const auto filter : AllConsoleFilters)
    {
      maxLabelWidth =
        std::max(maxLabelWidth, fm.horizontalAdvance(formatFilterLabel(filter, 99999)));
    }
    popupView->setMinimumWidth(maxLabelWidth + 36);
  }

  auto* barSizer = new QHBoxLayout{};
  barSizer->setContentsMargins(
    LayoutConstants::NarrowHMargin,
    LayoutConstants::NarrowVMargin,
    LayoutConstants::NarrowHMargin,
    LayoutConstants::NarrowVMargin);
  barSizer->setSpacing(LayoutConstants::MediumHMargin);
  barSizer->addWidget(categoryLabel, 0, Qt::AlignVCenter);
  barSizer->addWidget(m_categoryCombo, 1, Qt::AlignVCenter);
  barSizer->addStretch(1);
  bar->setLayout(barSizer);

  connect(
    m_categoryCombo,
    &QComboBox::currentIndexChanged,
    this,
    &Console::categoryFilterChanged);

  updateCategoryDropdownLabels();

  return bar;
}

void Console::doLog(const LogLevel level, const std::string_view message)
{
  if (!message.empty())
  {
    auto lock = QMutexLocker{&m_cacheMutex};
    m_cache.cacheMessage(level, message);
  }
}

void Console::logToDebugOut(const LogLevel /* level */, const std::string& message)
{
  qDebug("%s", message.c_str());
}

void Console::logCachedMessages()
{
  contract_pre(isMainThread());

  auto batch = std::vector<std::pair<LogLevel, std::string>>{};
  {
    auto lock = QMutexLocker{&m_cacheMutex};
    m_cache.getCachedMessages([&batch](const auto level, const auto& message) {
      batch.emplace_back(level, message);
    });
  }

  if (batch.empty())
  {
    return;
  }

  if (m_maxStoredEntries == 0)
  {
    for (const auto& [level, message] : batch)
    {
      logToDebugOut(level, message);
      FileLogger::instance().log(level, message);
    }
    return;
  }

  if (batch.size() >= m_maxStoredEntries)
  {
    const auto skipCount = batch.size() - m_maxStoredEntries;
    for (size_t i = 0; i < skipCount; ++i)
    {
      const auto& [level, message] = batch[i];
      logToDebugOut(level, message);
      FileLogger::instance().log(level, message);
    }

    clearEntries();
    m_counts = {};
    m_entries.reserve(m_maxStoredEntries);

    for (size_t i = skipCount; i < batch.size(); ++i)
    {
      auto& [level, message] = batch[i];
      logToDebugOut(level, message);
      FileLogger::instance().log(level, message);

      const auto blockCount = normalizeMessageAndCountBlocks(message);
      const auto category = isConsoleProblemLevel(level)
                              ? classifyConsoleMessage(message)
                              : ConsoleCategory::Other;

      ++m_counts.totalMessages;
      if (isConsoleProblemLevel(level))
      {
        ++m_counts.totalProblems;
        ++m_counts.byCategory[static_cast<size_t>(category)];
      }

      pushEntry(Entry{level, category, blockCount, std::move(message)});
    }

    rebuildTextView();
    updateCategoryDropdownLabels();
    return;
  }

  size_t evictedVisibleBlocks = 0;
  bool hasMatchingNewEntries = false;

  for (auto& [level, message] : batch)
  {
    logToDebugOut(level, message);
    FileLogger::instance().log(level, message);

    const auto blockCount = normalizeMessageAndCountBlocks(message);
    const auto category = isConsoleProblemLevel(level) ? classifyConsoleMessage(message)
                                                       : ConsoleCategory::Other;

    if (m_size >= m_maxStoredEntries)
    {
      const auto& oldest = entryAt(0);
      contract_assert(m_counts.totalMessages > 0);
      --m_counts.totalMessages;
      if (isConsoleProblemLevel(oldest.level))
      {
        contract_assert(m_counts.totalProblems > 0);
        --m_counts.totalProblems;
        const auto oldestCategoryIdx = static_cast<size_t>(oldest.category);
        contract_assert(m_counts.byCategory[oldestCategoryIdx] > 0);
        --m_counts.byCategory[oldestCategoryIdx];
      }
      if (consoleEntryMatchesFilter(oldest.level, oldest.category, m_activeFilter))
      {
        evictedVisibleBlocks += oldest.blockCount;
      }
    }

    ++m_counts.totalMessages;
    if (isConsoleProblemLevel(level))
    {
      ++m_counts.totalProblems;
      ++m_counts.byCategory[static_cast<size_t>(category)];
    }

    if (consoleEntryMatchesFilter(level, category, m_activeFilter))
    {
      hasMatchingNewEntries = true;
    }

    pushEntry(Entry{level, category, blockCount, std::move(message)});
  }

  auto* vScroll = m_textView->verticalScrollBar();
  const int savedScrollValue = vScroll ? vScroll->value() : 0;
  const int oldScrollMax = vScroll ? vScroll->maximum() : 0;
  const bool atBottom = !vScroll || savedScrollValue >= oldScrollMax - 4;

  const auto currentRenderedBlocks =
    static_cast<size_t>(std::max(0, m_textView->document()->blockCount() - 1));
  const bool fullRebuild =
    evictedVisibleBlocks > 0
    && (evictedVisibleBlocks >= currentRenderedBlocks
        || evictedVisibleBlocks > static_cast<size_t>(std::numeric_limits<int>::max()));

  if (fullRebuild)
  {
    rebuildTextView();
    if (!atBottom && vScroll)
    {
      vScroll->setValue(
        std::clamp(savedScrollValue, vScroll->minimum(), vScroll->maximum()));
    }
  }
  else if (evictedVisibleBlocks > 0 || hasMatchingNewEntries)
  {
    int postRemovalMax = oldScrollMax;

    // Edit Block 1: top eviction only (separate from bottom append so Qt does not merge
    // the dirty block range across the entire document).
    if (evictedVisibleBlocks > 0)
    {
      auto removeCursor = QTextCursor{m_textView->document()};
      removeCursor.beginEditBlock();
      removeCursor.movePosition(QTextCursor::MoveOperation::Start);
      removeCursor.movePosition(
        QTextCursor::MoveOperation::NextBlock,
        QTextCursor::MoveMode::KeepAnchor,
        static_cast<int>(evictedVisibleBlocks));
      removeCursor.removeSelectedText();
      removeCursor.endEditBlock();

      postRemovalMax = vScroll ? vScroll->maximum() : 0;
    }

    // Edit Block 2: bottom append only, batched by consecutive same-level runs.
    if (hasMatchingNewEntries)
    {
      const auto formats = makeLogFormats(m_textView->palette());
      auto appendCursor = QTextCursor{m_textView->document()};
      appendCursor.beginEditBlock();
      appendCursor.movePosition(QTextCursor::MoveOperation::End);
      const auto startIndex = m_size - batch.size();
      appendBatchedRuns(
        appendCursor,
        formats,
        m_size - startIndex,
        [this, startIndex](const size_t offset) -> const Entry& {
          return entryAt(startIndex + offset);
        },
        m_activeFilter);
      appendCursor.endEditBlock();
    }

    if (vScroll)
    {
      if (atBottom)
      {
        vScroll->setValue(vScroll->maximum());
      }
      else if (evictedVisibleBlocks > 0)
      {
        const int removedDelta = std::max(0, oldScrollMax - postRemovalMax);
        vScroll->setValue(std::clamp(
          savedScrollValue - removedDelta, vScroll->minimum(), vScroll->maximum()));
      }
      else
      {
        vScroll->setValue(
          std::clamp(savedScrollValue, vScroll->minimum(), vScroll->maximum()));
      }
    }
  }

  updateCategoryDropdownLabels();
}

void Console::rebuildTextView()
{
  contract_pre(isMainThread());

  const auto viewPalette = m_textView->palette();
  m_lastRenderedColors = resolveForegroundColors(viewPalette);
  const auto formats = makeLogFormats(viewPalette);

  m_textView->clear();

  if (m_size > 0)
  {
    auto appendCursor = QTextCursor{m_textView->document()};
    appendCursor.beginEditBlock();
    appendBatchedRuns(
      appendCursor,
      formats,
      m_size,
      [this](const size_t logicalIndex) -> const Entry& { return entryAt(logicalIndex); },
      m_activeFilter);
    appendCursor.endEditBlock();
  }

  if (auto* vScroll = m_textView->verticalScrollBar())
  {
    vScroll->setValue(vScroll->maximum());
  }
}

void Console::updateCategoryDropdownLabels()
{
  if (!m_categoryCombo)
  {
    return;
  }

  for (const auto filter : AllConsoleFilters)
  {
    const auto newCount = consoleCountForFilter(m_counts, filter);
    const auto oldCount = consoleCountForFilter(m_displayedCounts, filter);
    if (!m_displayedCountsInitialized || newCount != oldCount)
    {
      m_categoryCombo->setItemText(
        m_filterComboIndices[filterIndex(filter)], formatFilterLabel(filter, newCount));
    }
  }

  m_displayedCounts = m_counts;
  m_displayedCountsInitialized = true;
}

void Console::categoryFilterChanged(const int index)
{
  if (!m_categoryCombo || index < 0)
  {
    return;
  }

  const auto filterData = m_categoryCombo->itemData(index, Qt::UserRole);
  if (!filterData.isValid())
  {
    return;
  }

  bool ok = false;
  const auto rawFilter = filterData.toInt(&ok);
  if (
    !ok || rawFilter < 0
    || static_cast<size_t>(rawFilter) >= m_filterComboIndices.size())
  {
    return;
  }

  const auto filter = static_cast<ConsoleFilter>(rawFilter);
  if (m_activeFilter != filter)
  {
    m_activeFilter = filter;
    rebuildTextView();
  }
}

void Console::showContextMenu(const QPoint& pos)
{
  auto* menu = m_textView->createStandardContextMenu();
  menu->setAttribute(Qt::WA_DeleteOnClose);
  menu->addSeparator();
  menu->addAction(tr("Clear"), this, &Console::clear);
  menu->popup(m_textView->mapToGlobal(pos));
}

} // namespace tb::ui
