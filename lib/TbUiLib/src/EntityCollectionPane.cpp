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

#include <QAction>
#include <QEvent>
#include <QFont>
#include <QHBoxLayout>
#include <QLabel>
#include <QMenu>
#include <QPushButton>
#include <QSignalBlocker>
#include <QStackedLayout>
#include <QToolButton>
#include <QTreeWidget>
#include <QVBoxLayout>

#include "ui/CollapsibleBlade.h"
#include "ui/EntityCollectionPane.h"
#include "ui/QPathUtils.h"
#include "ui/QStyleUtils.h"
#include "ui/ViewConstants.h"

namespace tb::ui
{
namespace
{

constexpr int PathRole = Qt::UserRole + 1;
constexpr int IsEntryRole = Qt::UserRole + 2;

} // namespace

EntityCollectionPane::EntityCollectionPane(QWidget* parent)
  : QWidget{parent}
{
  setObjectName("EntityCollectionPane");
  setMinimumWidth(ExpandedMinWidth);

  m_expandedWidget = new QWidget{this};
  auto* header = new QLabel{tr("Collections (.fgd)"), m_expandedWidget};
  setEmphasizedStyle(header);

  m_collapseButton = new QToolButton{m_expandedWidget};
  m_collapseButton->setObjectName("EntityCollectionPane_CollapseButton");
  m_collapseButton->setArrowType(Qt::LeftArrow);
  m_collapseButton->setAutoRaise(true);
  m_collapseButton->setFixedSize(20, 20);
  m_collapseButton->setToolTip(tr("Minimize Collections pane"));

  auto* headerRow = new QHBoxLayout{};
  headerRow->setContentsMargins(0, 0, 0, 0);
  headerRow->setSpacing(LayoutConstants::NarrowHMargin);
  headerRow->addWidget(header);
  headerRow->addStretch(1);
  headerRow->addWidget(m_collapseButton);

  m_tree = new QTreeWidget{m_expandedWidget};
  m_tree->setObjectName("EntityCollectionPane_Tree");
  m_tree->setHeaderHidden(true);
  m_tree->setIndentation(14);
  m_tree->setRootIsDecorated(true);
  m_tree->setSelectionMode(QAbstractItemView::SingleSelection);
  m_tree->setUniformRowHeights(true);
  m_tree->setContextMenuPolicy(Qt::CustomContextMenu);

  m_newButton = new QPushButton{tr("+ New Collection..."), m_expandedWidget};
  m_newButton->setObjectName("EntityCollectionPane_NewButton");
  m_newButton->setMinimumWidth(0);

  m_forkButton = new QPushButton{tr("Duplicate as Fork..."), m_expandedWidget};
  m_forkButton->setObjectName("EntityCollectionPane_ForkButton");
  m_forkButton->setMinimumWidth(0);

  m_setActiveButton = new QPushButton{tr("Set Active for Map"), m_expandedWidget};
  m_setActiveButton->setObjectName("EntityCollectionPane_SetActiveButton");
  m_setActiveButton->setMinimumWidth(0);

  auto* expandedLayout = new QVBoxLayout{m_expandedWidget};
  expandedLayout->setContentsMargins(
    LayoutConstants::NarrowHMargin,
    LayoutConstants::NarrowVMargin,
    LayoutConstants::NarrowHMargin,
    LayoutConstants::NarrowVMargin);
  expandedLayout->setSpacing(LayoutConstants::NarrowVMargin);
  expandedLayout->addLayout(headerRow);
  expandedLayout->addWidget(m_tree, 1);
  expandedLayout->addWidget(m_newButton);
  expandedLayout->addWidget(m_forkButton);
  expandedLayout->addWidget(m_setActiveButton);

  m_blade = new VerticalBladeStrip{tr("Collections"), this};
  m_blade->setObjectName("EntityCollectionPane_Blade");

  m_stack = new QStackedLayout{this};
  m_stack->setContentsMargins(0, 0, 0, 0);
  m_stack->addWidget(m_expandedWidget);
  m_stack->addWidget(m_blade);
  m_stack->setCurrentWidget(m_expandedWidget);

  connect(
    m_collapseButton, &QToolButton::clicked, this, [this]() { setCollapsed(true); });
  connect(m_blade, &QAbstractButton::clicked, this, [this]() { setCollapsed(false); });
  connect(
    m_tree,
    &QTreeWidget::customContextMenuRequested,
    this,
    &EntityCollectionPane::showContextMenu);
  connect(
    m_tree,
    &QTreeWidget::currentItemChanged,
    this,
    [this](QTreeWidgetItem* current, QTreeWidgetItem*) {
      updateButtons();
      if (current && current->data(0, IsEntryRole).toBool())
      {
        emit collectionSelected(current->data(0, PathRole).toString());
      }
    });
  connect(
    m_newButton, &QPushButton::clicked, this, &EntityCollectionPane::newCollectionRequested);
  connect(
    m_forkButton,
    &QPushButton::clicked,
    this,
    &EntityCollectionPane::duplicateAsForkRequested);
  connect(
    m_setActiveButton,
    &QPushButton::clicked,
    this,
    &EntityCollectionPane::setActiveForMapRequested);

  updateButtons();
}

void EntityCollectionPane::setCollections(
  const std::vector<CollectionPaneEntry>& entries,
  const std::filesystem::path& selectedPath)
{
  const auto blocker = QSignalBlocker{m_tree};
  m_tree->clear();

  const auto makeGroupItem = [&](const QString& title) {
    auto* group = new QTreeWidgetItem{m_tree};
    group->setText(0, title);
    group->setFlags(Qt::ItemIsEnabled);
    auto f = group->font(0);
    f.setBold(true);
    group->setFont(0, f);
    group->setExpanded(true);
    return group;
  };

  auto* userGroup = makeGroupItem(tr("User"));
  auto* engineGroup = makeGroupItem(tr("Engine-Generated"));
  auto* builtinGroup = makeGroupItem(tr("Builtin"));

  const auto selectedQStr = pathAsGenericQString(selectedPath);
  QTreeWidgetItem* itemToSelect = nullptr;

  for (const auto& entry : entries)
  {
    auto* parentGroup = entry.collection.origin == mdl::CollectionOrigin::User
                          ? userGroup
                        : entry.collection.origin == mdl::CollectionOrigin::EngineGenerated
                          ? engineGroup
                          : builtinGroup;

    auto label = QString::fromStdString(entry.collection.displayName);
    if (entry.classCount > 0)
    {
      label += QStringLiteral(" (%1)").arg(entry.classCount);
    }
    if (entry.collection.readOnly)
    {
      label += QStringLiteral(" [RO]");
    }
    if (entry.isActiveForMap)
    {
      label = QString::fromUtf8("\u25CF ") + label;
    }

    auto* item = new QTreeWidgetItem{parentGroup};
    item->setText(0, label);
    item->setData(0, PathRole, pathAsGenericQString(entry.collection.path));
    item->setData(0, IsEntryRole, true);

    auto tooltip = pathAsQString(entry.collection.path);
    if (entry.collection.readOnly)
    {
      tooltip += tr("\n(Read-only collection; edits will prompt to save to a User collection)");
    }
    if (entry.isActiveForMap)
    {
      tooltip += tr("\n(Active entity definition file for this map)");
    }
    item->setToolTip(0, tooltip);

    if (
      !selectedQStr.isEmpty()
      && pathAsGenericQString(entry.collection.path).compare(
           selectedQStr, Qt::CaseInsensitive)
           == 0)
    {
      itemToSelect = item;
    }
  }

  for (auto* group : {userGroup, engineGroup, builtinGroup})
  {
    group->setHidden(group->childCount() == 0);
  }

  if (itemToSelect)
  {
    m_tree->setCurrentItem(itemToSelect);
  }
  updateButtons();
}

std::optional<std::filesystem::path> EntityCollectionPane::selectedCollectionPath() const
{
  const auto* item = m_tree->currentItem();
  if (!item || !item->data(0, IsEntryRole).toBool())
  {
    return std::nullopt;
  }
  return pathFromQString(item->data(0, PathRole).toString());
}

QTreeWidget* EntityCollectionPane::treeWidget() const
{
  return m_tree;
}

QToolButton* EntityCollectionPane::collapseButton() const
{
  return m_collapseButton;
}

VerticalBladeStrip* EntityCollectionPane::bladeStrip() const
{
  return m_blade;
}

bool EntityCollectionPane::isCollapsed() const
{
  return m_collapsed;
}

void EntityCollectionPane::setCollapsed(const bool collapsed)
{
  if (m_collapsed == collapsed)
  {
    return;
  }
  m_collapsed = collapsed;
  m_stack->setCurrentWidget(m_collapsed ? static_cast<QWidget*>(m_blade) : m_expandedWidget);
  applyCollapsedGeometry();
  emit collapsedChanged(m_collapsed);
}

int EntityCollectionPane::collapsedWidth() const
{
  return m_blade ? m_blade->bladeWidth() : (fontMetrics().height() + 4);
}

std::unique_ptr<QMenu> EntityCollectionPane::createContextMenu(const QPoint& pos)
{
  if (auto* item = m_tree->itemAt(pos); item && item->data(0, IsEntryRole).toBool())
  {
    m_tree->setCurrentItem(item);
  }

  auto menu = std::make_unique<QMenu>(this);
  const auto hasSelection = selectedCollectionPath().has_value();

  auto* newAction = menu->addAction(tr("New Collection..."));
  connect(
    newAction, &QAction::triggered, this, &EntityCollectionPane::newCollectionRequested);

  auto* forkAction = menu->addAction(tr("Duplicate as Fork..."));
  forkAction->setEnabled(hasSelection);
  connect(
    forkAction,
    &QAction::triggered,
    this,
    &EntityCollectionPane::duplicateAsForkRequested);

  auto* setActiveAction = menu->addAction(tr("Set Active for Map"));
  setActiveAction->setEnabled(hasSelection);
  connect(
    setActiveAction,
    &QAction::triggered,
    this,
    &EntityCollectionPane::setActiveForMapRequested);

  return menu;
}

void EntityCollectionPane::changeEvent(QEvent* event)
{
  QWidget::changeEvent(event);
  if (
    event
    && (event->type() == QEvent::FontChange || event->type() == QEvent::StyleChange))
  {
    applyCollapsedGeometry();
  }
}

void EntityCollectionPane::updateButtons()
{
  const auto hasSelection = selectedCollectionPath().has_value();
  m_forkButton->setEnabled(hasSelection);
  m_setActiveButton->setEnabled(hasSelection);
}

void EntityCollectionPane::applyCollapsedGeometry()
{
  if (m_collapsed)
  {
    const auto w = collapsedWidth();
    setMinimumWidth(w);
    setMaximumWidth(w);
  }
  else
  {
    setMinimumWidth(ExpandedMinWidth);
    setMaximumWidth(QWIDGETSIZE_MAX);
  }
  updateGeometry();
}

void EntityCollectionPane::showContextMenu(const QPoint& pos)
{
  auto menu = createContextMenu(pos);
  menu->exec(m_tree->viewport()->mapToGlobal(pos));
}

} // namespace tb::ui
