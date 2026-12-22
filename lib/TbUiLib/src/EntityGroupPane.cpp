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
#include <QCheckBox>
#include <QEvent>
#include <QFont>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPushButton>
#include <QSignalBlocker>
#include <QStackedLayout>
#include <QStandardItem>
#include <QStandardItemModel>
#include <QToolButton>
#include <QTreeView>
#include <QVBoxLayout>

#include "ui/CollapsibleBlade.h"
#include "ui/EntityGroupPane.h"
#include "ui/QStyleUtils.h"
#include "ui/SearchBox.h"
#include "ui/ViewConstants.h"

namespace tb::ui
{
namespace
{

constexpr int ClassNameRole = Qt::UserRole + 1;
constexpr int IsClassRole = Qt::UserRole + 2;

QString kindTag(const mdl::BlueprintClassKind kind)
{
  switch (kind)
  {
  case mdl::BlueprintClassKind::Point:
    return QStringLiteral("[P]");
  case mdl::BlueprintClassKind::Solid:
    return QStringLiteral("[S]");
  case mdl::BlueprintClassKind::Base:
    return QStringLiteral("[B]");
  }
  return QStringLiteral("[P]");
}

} // namespace

EntityGroupPane::EntityGroupPane(QWidget* parent)
  : QWidget{parent}
{
  setObjectName("EntityGroupPane");
  setMinimumWidth(ExpandedMinWidth);

  m_expandedWidget = new QWidget{this};
  auto* header = new QLabel{tr("Entities"), m_expandedWidget};
  setEmphasizedStyle(header);

  m_collapseButton = new QToolButton{m_expandedWidget};
  m_collapseButton->setObjectName("EntityGroupPane_CollapseButton");
  m_collapseButton->setArrowType(Qt::LeftArrow);
  m_collapseButton->setAutoRaise(true);
  m_collapseButton->setFixedSize(20, 20);
  m_collapseButton->setToolTip(tr("Minimize Entities pane"));

  auto* headerRow = new QHBoxLayout{};
  headerRow->setContentsMargins(0, 0, 0, 0);
  headerRow->setSpacing(LayoutConstants::NarrowHMargin);
  headerRow->addWidget(header);
  headerRow->addStretch(1);
  headerRow->addWidget(m_collapseButton);

  m_searchBox = createSearchBox(m_expandedWidget);
  m_searchBox->setObjectName("EntityGroupPane_SearchBox");
  m_searchBox->setPlaceholderText(tr("Filter entities..."));

  m_rootOnlyCheck = new QCheckBox{tr("This file only"), m_expandedWidget};
  m_rootOnlyCheck->setObjectName("EntityGroupPane_RootOnlyCheck");
  m_rootOnlyCheck->setToolTip(
    tr("Show only entity classes defined directly in the selected FGD file (hide @included classes)"));

  m_model = new QStandardItemModel{this};
  m_treeView = new QTreeView{m_expandedWidget};
  m_treeView->setObjectName("EntityGroupPane_TreeView");
  m_treeView->setModel(m_model);
  m_treeView->setHeaderHidden(true);
  m_treeView->setEditTriggers(QAbstractItemView::NoEditTriggers);
  m_treeView->setUniformRowHeights(true);
  m_treeView->setSelectionMode(QAbstractItemView::SingleSelection);
  m_treeView->setContextMenuPolicy(Qt::CustomContextMenu);

  m_newEntityButton = new QPushButton{tr("+ New Entity..."), m_expandedWidget};
  m_newEntityButton->setObjectName("EntityGroupPane_NewEntityButton");
  m_newEntityButton->setMinimumWidth(0);

  m_cloneEntityButton = new QPushButton{tr("Clone from Existing..."), m_expandedWidget};
  m_cloneEntityButton->setObjectName("EntityGroupPane_CloneEntityButton");
  m_cloneEntityButton->setMinimumWidth(0);

  auto* buttonRow = new QHBoxLayout{};
  buttonRow->setContentsMargins(0, 0, 0, 0);
  buttonRow->setSpacing(LayoutConstants::NarrowHMargin);
  buttonRow->addWidget(m_newEntityButton, 1);
  buttonRow->addWidget(m_cloneEntityButton, 1);

  auto* expandedLayout = new QVBoxLayout{m_expandedWidget};
  expandedLayout->setContentsMargins(
    LayoutConstants::NarrowHMargin,
    LayoutConstants::NarrowVMargin,
    LayoutConstants::NarrowHMargin,
    LayoutConstants::NarrowVMargin);
  expandedLayout->setSpacing(LayoutConstants::NarrowVMargin);
  expandedLayout->addLayout(headerRow);
  expandedLayout->addWidget(m_searchBox);
  expandedLayout->addWidget(m_rootOnlyCheck);
  expandedLayout->addWidget(m_treeView, 1);
  expandedLayout->addLayout(buttonRow);

  m_blade = new VerticalBladeStrip{tr("Entities"), this};
  m_blade->setObjectName("EntityGroupPane_Blade");

  m_stack = new QStackedLayout{this};
  m_stack->setContentsMargins(0, 0, 0, 0);
  m_stack->addWidget(m_expandedWidget);
  m_stack->addWidget(m_blade);
  m_stack->setCurrentWidget(m_expandedWidget);

  connect(
    m_collapseButton, &QToolButton::clicked, this, [this]() { setCollapsed(true); });
  connect(m_blade, &QAbstractButton::clicked, this, [this]() { setCollapsed(false); });
  connect(
    m_treeView,
    &QTreeView::customContextMenuRequested,
    this,
    &EntityGroupPane::showContextMenu);
  connect(m_searchBox, &QLineEdit::textChanged, this, [this]() { rebuildTree(); });
  connect(m_rootOnlyCheck, &QCheckBox::toggled, this, [this]() { rebuildTree(); });
  connect(
    m_treeView->selectionModel(),
    &QItemSelectionModel::currentChanged,
    this,
    [this](const QModelIndex& current, const QModelIndex&) {
      if (current.isValid() && current.data(IsClassRole).toBool())
      {
        m_selectedClassName = current.data(ClassNameRole).toString();
        updateButtons();
        emit entitySelected(m_selectedClassName);
      }
      else
      {
        updateButtons();
      }
    });
  connect(
    m_newEntityButton, &QPushButton::clicked, this, &EntityGroupPane::newEntityRequested);
  connect(
    m_cloneEntityButton,
    &QPushButton::clicked,
    this,
    &EntityGroupPane::cloneEntityRequested);

  updateButtons();
}

void EntityGroupPane::setCollection(
  const mdl::EntityFgdCollection* collection, const QString& selectedClassName)
{
  m_collection = collection;
  if (!selectedClassName.isEmpty())
  {
    m_selectedClassName = selectedClassName;
  }
  rebuildTree();
}

void EntityGroupPane::selectClass(const QString& className)
{
  m_selectedClassName = className;
  if (className.isEmpty())
  {
    const auto blocker = QSignalBlocker{m_treeView->selectionModel()};
    m_treeView->clearSelection();
    m_treeView->setCurrentIndex(QModelIndex{});
    updateButtons();
    return;
  }

  for (int g = 0; g < m_model->rowCount(); ++g)
  {
    const auto* groupItem = m_model->item(g);
    if (!groupItem)
    {
      continue;
    }
    for (int c = 0; c < groupItem->rowCount(); ++c)
    {
      const auto* child = groupItem->child(c);
      if (
        child
        && child->data(ClassNameRole).toString().compare(className, Qt::CaseInsensitive)
             == 0)
      {
        const auto idx = child->index();
        m_treeView->expand(groupItem->index());
        {
          const auto blocker = QSignalBlocker{m_treeView->selectionModel()};
          m_treeView->setCurrentIndex(idx);
        }
        m_treeView->scrollTo(idx);
        updateButtons();
        return;
      }
    }
  }
  {
    const auto blocker = QSignalBlocker{m_treeView->selectionModel()};
    m_treeView->clearSelection();
    m_treeView->setCurrentIndex(QModelIndex{});
  }
  updateButtons();
}

QString EntityGroupPane::selectedClassName() const
{
  const auto idx = m_treeView->currentIndex();
  if (idx.isValid() && idx.data(IsClassRole).toBool())
  {
    return idx.data(ClassNameRole).toString();
  }
  return {};
}

QString EntityGroupPane::filterText() const
{
  return m_searchBox->text();
}

bool EntityGroupPane::rootOnly() const
{
  return m_rootOnlyCheck->isChecked();
}

QTreeView* EntityGroupPane::treeView() const
{
  return m_treeView;
}

QLineEdit* EntityGroupPane::searchBox() const
{
  return m_searchBox;
}

QCheckBox* EntityGroupPane::rootOnlyCheckBox() const
{
  return m_rootOnlyCheck;
}

QToolButton* EntityGroupPane::collapseButton() const
{
  return m_collapseButton;
}

VerticalBladeStrip* EntityGroupPane::bladeStrip() const
{
  return m_blade;
}

bool EntityGroupPane::isCollapsed() const
{
  return m_collapsed;
}

void EntityGroupPane::setCollapsed(const bool collapsed)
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

int EntityGroupPane::collapsedWidth() const
{
  return m_blade ? m_blade->bladeWidth() : (fontMetrics().height() + 4);
}

std::unique_ptr<QMenu> EntityGroupPane::createContextMenu(const QPoint& pos)
{
  const auto clickedIdx = m_treeView->indexAt(pos);
  const auto clickedClass =
    (clickedIdx.isValid() && clickedIdx.data(IsClassRole).toBool())
      ? clickedIdx.data(ClassNameRole).toString()
      : QString{};

  auto menu = std::make_unique<QMenu>(this);
  const auto hasCollection = m_collection != nullptr;
  const auto hasSelection =
    hasCollection && (!clickedClass.isEmpty() || !selectedClassName().isEmpty());

  auto* newAction = menu->addAction(tr("New Entity..."));
  newAction->setEnabled(hasCollection);
  connect(newAction, &QAction::triggered, this, &EntityGroupPane::newEntityRequested);

  auto* cloneAction = menu->addAction(tr("Clone from Existing..."));
  cloneAction->setEnabled(hasSelection);
  connect(cloneAction, &QAction::triggered, this, [this, clickedClass]() {
    if (!clickedClass.isEmpty())
    {
      selectClass(clickedClass);
    }
    emit cloneEntityRequested();
  });

  return menu;
}

void EntityGroupPane::changeEvent(QEvent* event)
{
  QWidget::changeEvent(event);
  if (
    event
    && (event->type() == QEvent::FontChange || event->type() == QEvent::StyleChange))
  {
    applyCollapsedGeometry();
  }
}

void EntityGroupPane::rebuildTree()
{
  const auto blocker = QSignalBlocker{m_treeView->selectionModel()};
  m_model->clear();

  if (!m_collection)
  {
    updateButtons();
    return;
  }

  const auto filter = m_searchBox->text().toStdString();
  const auto groups =
    mdl::groupCollectionClasses(*m_collection, filter, m_rootOnlyCheck->isChecked());
  const auto expandAll = !m_searchBox->text().trimmed().isEmpty() || groups.size() <= 3u;

  QStandardItem* itemToSelect = nullptr;
  for (const auto& group : groups)
  {
    auto* groupItem = new QStandardItem{
      QStringLiteral("%1 (%2)")
        .arg(QString::fromStdString(group.displayName))
        .arg(group.classes.size())};
    groupItem->setFlags(Qt::ItemIsEnabled);
    auto f = groupItem->font();
    f.setBold(true);
    groupItem->setFont(f);

    for (const auto* cls : group.classes)
    {
      if (!cls)
      {
        continue;
      }
      const auto className = QString::fromStdString(cls->name);
      auto* child = new QStandardItem{
        QStringLiteral("%1 %2").arg(kindTag(cls->kind), className)};
      child->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
      child->setData(className, ClassNameRole);
      child->setData(true, IsClassRole);
      child->setToolTip(
        QStringLiteral("%1 (%2)")
          .arg(
            className,
            QString::fromUtf8(
              mdl::blueprintClassKindToString(cls->kind).data(),
              static_cast<qsizetype>(mdl::blueprintClassKindToString(cls->kind).size()))));
      groupItem->appendRow(child);

      if (
        !m_selectedClassName.isEmpty()
        && className.compare(m_selectedClassName, Qt::CaseInsensitive) == 0)
      {
        itemToSelect = child;
      }
    }

    m_model->appendRow(groupItem);
    if (expandAll)
    {
      m_treeView->expand(groupItem->index());
    }
  }

  if (itemToSelect)
  {
    const auto indexToSelect = itemToSelect->index();
    if (indexToSelect.isValid())
    {
      m_treeView->expand(indexToSelect.parent());
      m_treeView->setCurrentIndex(indexToSelect);
      m_treeView->scrollTo(indexToSelect);
    }
  }
  updateButtons();
}

void EntityGroupPane::updateButtons()
{
  m_newEntityButton->setEnabled(m_collection != nullptr);
  m_cloneEntityButton->setEnabled(m_collection != nullptr && !selectedClassName().isEmpty());
}

void EntityGroupPane::applyCollapsedGeometry()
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

void EntityGroupPane::showContextMenu(const QPoint& pos)
{
  auto menu = createContextMenu(pos);
  menu->exec(m_treeView->viewport()->mapToGlobal(pos));
}

} // namespace tb::ui
