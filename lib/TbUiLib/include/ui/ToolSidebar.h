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

#include <QPoint>
#include <QPointer>
#include <QRect>
#include <QString>
#include <QToolBar>

#include "base/NotifierConnection.h"
#include "ui/ToolSidebarConfig.h"

#include <cstddef>
#include <filesystem>
#include <optional>
#include <vector>

class QAction;
class QDragEnterEvent;
class QDragLeaveEvent;
class QDragMoveEvent;
class QDropEvent;
class QEvent;
class QPaintEvent;
class QWidget;

namespace tb::ui
{

/**
 * A strip of icon buttons at the left edge of the map window, grouped into separated
 * visual islands that can be rearranged via drag-and-drop or Preferences. Its bottom
 * hosts a compact unobtrusive lock toggle (visible only while expanded) above the
 * collapse/expand button.
 *
 * The entries are shared actions (a dock's toggle action is also in View > Sidebar), so
 * the strip never changes their visibility: collapsing removes them from the strip and
 * expanding inserts them again.
 */
class ToolSidebar : public QToolBar
{
  Q_OBJECT
private:
  struct RegisteredEntry
  {
    QString id;
    QPointer<QAction> action;
  };

  struct DropTarget
  {
    size_t islandIndex = 0u;
    size_t entryIndex = 0u;
    bool createNewIsland = false;
    int indicatorY = 0;
    QRect indicatorRect;

    bool operator==(const DropTarget&) const = default;
  };

  std::vector<RegisteredEntry> m_entries;
  ToolSidebarLayoutConfig m_layout;
  std::vector<QPointer<QAction>> m_islandGapActions;
  std::vector<QPointer<QWidget>> m_filteredButtons;

  QAction* m_spacerAction = nullptr;
  QAction* m_lockAction = nullptr;
  QAction* m_lockWidgetAction = nullptr;
  QAction* m_expandAction = nullptr;

  bool m_expanded = false;
  bool m_locked = false;
  bool m_updatingPreferences = false;
  int m_batchUpdateDepth = 0;
  bool m_dragInProgress = false;
  bool m_deferredRebuild = false;

  QPoint m_dragPressPos;
  QString m_dragEntryId;
  QPointer<QWidget> m_dragButton;
  QPointer<QWidget> m_suppressedButton;
  std::optional<DropTarget> m_dropTarget;

  NotifierConnection m_notifierConnection;

public:
  explicit ToolSidebar(QWidget* parent = nullptr);
  ~ToolSidebar() override;

  /**
   * The strip's last action; not checkable. Its icon and text follow expanded().
   */
  QAction* expandAction() const;

  /**
   * Checkable action controlling whether drag-and-drop rearrangement is locked.
   */
  QAction* lockAction() const;

  bool expanded() const;

  /**
   * Inserts the island entries and gaps before the spacer and shows the spacer and lock
   * control, or removes them and hides the spacer and lock control; saves the state and
   * emits expandedChanged. Does nothing if the state does not change.
   */
  void setExpanded(bool expanded);

  bool locked() const;

  /**
   * Locks or unlocks drag-and-drop rearrangement of entries; persists to
   * Preferences::ToolSidebarLocked and emits lockedChanged.
   */
  void setLocked(bool locked);

  /**
   * Registers an action under the given stable entry ID and updates the island strip.
   */
  void addEntry(const QString& entryId, QAction* action);

  /**
   * Batches multiple addEntry() calls so layout reconciliation and toolbar strip
   * construction happen once when the outermost batch ends.
   */
  void beginBatchUpdate();
  void endBatchUpdate();

  /**
   * Convenience overload that derives the entry ID from the action's label.
   */
  void addEntry(QAction* action);

  /**
   * Detaches all registered entries without persisting layout changes. Used during
   * MapWindow teardown to avoid redundant JSON parses and toolbar rebuilds as docks
   * are destroyed one by one.
   */
  void clearEntries();

  /**
   * The live entries in their current island display order.
   */
  std::vector<QAction*> entries() const;

  ToolSidebarLayoutConfig layoutConfig() const;

  /**
   * Reconciles `config` against registered entries, persists it to
   * Preferences::ToolSidebarLayout, rebuilds the toolbar strip, and emits layoutChanged.
   */
  void setLayoutConfig(const ToolSidebarLayoutConfig& config);

  /**
   * Deterministic test helper that performs a drop of `entryId` at `localPos`.
   * Returns false when locked, collapsed, or invalid.
   */
  bool performDropForTesting(const QString& entryId, const QPoint& localPos);

signals:
  void expandedChanged(bool expanded);
  void lockedChanged(bool locked);
  void layoutChanged();

protected:
  void paintEvent(QPaintEvent* event) override;
  bool eventFilter(QObject* watched, QEvent* event) override;
  void dragEnterEvent(QDragEnterEvent* event) override;
  void dragMoveEvent(QDragMoveEvent* event) override;
  void dragLeaveEvent(QDragLeaveEvent* event) override;
  void dropEvent(QDropEvent* event) override;

private:
  void applyExpanded(bool expanded);
  void applyLocked(bool locked);
  void rebuildStrip();
  void clearIslandGaps();
  void clearButtonEventFilters();
  void dropDeadEntries();
  void onEntryDestroyed(const QString& entryId);

  std::vector<QString> registeredIds() const;
  QAction* findActionById(const QString& entryId) const;
  QString findEntryIdForAction(const QAction* action) const;
  bool hasEntry(const QString& entryId) const;

  void reconcileLayoutFromPreferences();
  void preferenceDidChange(const std::filesystem::path& path);

  std::optional<DropTarget> computeDropTarget(const QPoint& localPos) const;
  void applyDropTarget(const QString& entryId, const DropTarget& target);
  void showEntryContextMenu(const QString& entryId, const QPoint& globalPos);
};

/**
 * The order of the tool sidebar's fallback entries and of View > Sidebar: the actions'
 * texts without mnemonic ampersands, compared with QString::localeAwareCompare.
 */
bool toolSidebarEntryLess(const QAction& lhs, const QAction& rhs);

} // namespace tb::ui
