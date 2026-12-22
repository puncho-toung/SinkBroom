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

#include "mdl/EntityFgdCollection.h"

#include <memory>

class QCheckBox;
class QEvent;
class QLineEdit;
class QMenu;
class QPoint;
class QPushButton;
class QStackedLayout;
class QStandardItemModel;
class QToolButton;
class QTreeView;

namespace tb::ui
{
class VerticalBladeStrip;

class EntityGroupPane : public QWidget
{
  Q_OBJECT
private:
  const mdl::EntityFgdCollection* m_collection = nullptr;
  QStackedLayout* m_stack = nullptr;
  QWidget* m_expandedWidget = nullptr;
  VerticalBladeStrip* m_blade = nullptr;
  QToolButton* m_collapseButton = nullptr;
  QLineEdit* m_searchBox = nullptr;
  QCheckBox* m_rootOnlyCheck = nullptr;
  QTreeView* m_treeView = nullptr;
  QStandardItemModel* m_model = nullptr;
  QPushButton* m_newEntityButton = nullptr;
  QPushButton* m_cloneEntityButton = nullptr;
  QString m_selectedClassName;
  bool m_collapsed = false;

public:
  static constexpr int ExpandedMinWidth = 220;

  explicit EntityGroupPane(QWidget* parent = nullptr);

  void setCollection(
    const mdl::EntityFgdCollection* collection, const QString& selectedClassName = {});
  void selectClass(const QString& className);

  QString selectedClassName() const;
  QString filterText() const;
  bool rootOnly() const;

  QTreeView* treeView() const;
  QLineEdit* searchBox() const;
  QCheckBox* rootOnlyCheckBox() const;
  QToolButton* collapseButton() const;
  VerticalBladeStrip* bladeStrip() const;

  bool isCollapsed() const;
  void setCollapsed(bool collapsed);
  int collapsedWidth() const;

  std::unique_ptr<QMenu> createContextMenu(const QPoint& pos);

signals:
  void entitySelected(const QString& className);
  void newEntityRequested();
  void cloneEntityRequested();
  void collapsedChanged(bool collapsed);

protected:
  void changeEvent(QEvent* event) override;

private:
  void rebuildTree();
  void updateButtons();
  void applyCollapsedGeometry();
  void showContextMenu(const QPoint& pos);
};

} // namespace tb::ui
