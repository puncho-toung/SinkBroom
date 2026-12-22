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

#include <QString>
#include <QWidget>

#include "mdl/EntityEditorPaths.h"

#include <cstddef>
#include <filesystem>
#include <memory>
#include <optional>
#include <vector>

class QEvent;
class QMenu;
class QPoint;
class QPushButton;
class QStackedLayout;
class QToolButton;
class QTreeWidget;
class QTreeWidgetItem;

namespace tb::ui
{
class VerticalBladeStrip;

struct CollectionPaneEntry
{
  mdl::DiscoveredCollection collection;
  size_t classCount = 0;
  bool isActiveForMap = false;
};

class EntityCollectionPane : public QWidget
{
  Q_OBJECT
private:
  QStackedLayout* m_stack = nullptr;
  QWidget* m_expandedWidget = nullptr;
  VerticalBladeStrip* m_blade = nullptr;
  QToolButton* m_collapseButton = nullptr;
  QTreeWidget* m_tree = nullptr;
  QPushButton* m_newButton = nullptr;
  QPushButton* m_forkButton = nullptr;
  QPushButton* m_setActiveButton = nullptr;
  bool m_collapsed = false;

public:
  static constexpr int ExpandedMinWidth = 180;

  explicit EntityCollectionPane(QWidget* parent = nullptr);

  void setCollections(
    const std::vector<CollectionPaneEntry>& entries,
    const std::filesystem::path& selectedPath);

  std::optional<std::filesystem::path> selectedCollectionPath() const;
  QTreeWidget* treeWidget() const;
  QToolButton* collapseButton() const;
  VerticalBladeStrip* bladeStrip() const;

  bool isCollapsed() const;
  void setCollapsed(bool collapsed);
  int collapsedWidth() const;

  std::unique_ptr<QMenu> createContextMenu(const QPoint& pos);

signals:
  void collectionSelected(const QString& path);
  void newCollectionRequested();
  void duplicateAsForkRequested();
  void setActiveForMapRequested();
  void collapsedChanged(bool collapsed);

protected:
  void changeEvent(QEvent* event) override;

private:
  void updateButtons();
  void applyCollapsedGeometry();
  void showContextMenu(const QPoint& pos);
};

} // namespace tb::ui
