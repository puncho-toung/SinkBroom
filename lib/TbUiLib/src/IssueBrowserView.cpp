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

#include "ui/IssueBrowserView.h"

#include <QHeaderView>
#include <QItemSelectionModel>
#include <QLabel>
#include <QMenu>
#include <QStackedLayout>
#include <QStandardItemModel>
#include <QTableView>
#include <QTimer>

#include "mdl/BrushNode.h"
#include "mdl/EntityNode.h"
#include "mdl/GroupNode.h"
#include "mdl/Issue.h"
#include "mdl/IssueQuickFix.h"
#include "mdl/LayerNode.h"
#include "mdl/Map.h"
#include "mdl/Map_Selection.h"
#include "mdl/PatchNode.h"
#include "mdl/Transaction.h"
#include "mdl/WorldNode.h"
#include "ui/MapDocument.h"
#include "ui/SignalDelayer.h"

#include "kd/overload.h"
#include "kd/ranges/to.h"
#include "kd/vector_utils.h"

#include <fmt/format.h>

#include <algorithm>
#include <chrono> // IWYU pragma: keep
#include <vector>

namespace tb::ui
{
namespace
{

/**
 * Measures the height of a single row of unwrapped text and sets it as a fixed
 * row height for all rows. Letting Qt resize every row to its contents becomes
 * pathologically slow once the table holds a lot of issues.
 */
void fixRowHeightToContents(QTableView& tableView)
{
  auto measurementModel = QStandardItemModel{1, 2};
  measurementModel.setItem(0, 0, new QStandardItem{"0"});
  measurementModel.setItem(0, 1, new QStandardItem{"Issue"});

  auto* previousModel = tableView.model();

  tableView.setModel(&measurementModel);
  tableView.verticalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
  tableView.resizeRowsToContents();
  tableView.verticalHeader()->setSectionResizeMode(QHeaderView::Fixed);
  tableView.verticalHeader()->setDefaultSectionSize(
    tableView.verticalHeader()->sectionSize(0));

  tableView.setModel(previousModel);
}

} // namespace

using namespace std::chrono_literals;

IssueBrowserView::IssueBrowserView(MapDocument& document, QWidget* parent)
  : QWidget{parent}
  , m_document{document}
  , m_validateSignalDelayer{new SignalDelayer{500ms, this}}
  , m_chunkTimer{new QTimer{this}}
{
  m_chunkTimer->setSingleShot(true);
  m_chunkTimer->setInterval(0);
  createGui();
  bindEvents();
}

void IssueBrowserView::createGui()
{
  m_tableModel = new IssueBrowserModel{this};

  m_tableView = new QTableView{};
  m_tableView->setModel(m_tableModel);
  m_tableView->verticalHeader()->setVisible(false);
  m_tableView->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Fixed);
  m_tableView->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
  m_tableView->horizontalHeader()->setSectionsClickable(false);
  m_tableView->setSelectionBehavior(QAbstractItemView::SelectRows);

  fixRowHeightToContents(*m_tableView);

  m_validatingLabel = new QLabel{tr("Validating, please wait...")};
  m_validatingLabel->setAlignment(Qt::AlignCenter);
  m_validatingLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);

  auto font = m_validatingLabel->font();
  font.setPointSize(font.pointSize() + 8);
  m_validatingLabel->setFont(font);

  auto palette = m_validatingLabel->palette();
  palette.setColor(
    QPalette::WindowText, palette.color(QPalette::Disabled, QPalette::WindowText));
  m_validatingLabel->setPalette(palette);

  m_stackedLayout = new QStackedLayout{};
  m_stackedLayout->setContentsMargins(0, 0, 0, 0);
  m_stackedLayout->addWidget(m_tableView);
  m_stackedLayout->addWidget(m_validatingLabel);
  setLayout(m_stackedLayout);
}

int IssueBrowserView::hiddenIssueTypes() const
{
  return m_hiddenIssueTypes;
}

void IssueBrowserView::setHiddenIssueTypes(const int hiddenIssueTypes)
{
  if (hiddenIssueTypes != m_hiddenIssueTypes)
  {
    m_hiddenIssueTypes = hiddenIssueTypes;
    if (m_valid)
    {
      refreshDisplayedRows();
    }
    else if (!m_validating)
    {
      invalidate();
    }
  }
}

void IssueBrowserView::setShowHiddenIssues(const bool show)
{
  if (show != m_showHiddenIssues)
  {
    m_showHiddenIssues = show;
    if (m_valid)
    {
      refreshDisplayedRows();
    }
    else if (!m_validating)
    {
      invalidate();
    }
  }
}

void IssueBrowserView::setCategoryMasks(const IssueCategoryMasks& masks)
{
  if (masks != m_categoryMasks)
  {
    m_categoryMasks = masks;
    if (m_valid)
    {
      refreshDisplayedRows();
    }
  }
}

IssueFilter IssueBrowserView::selectedCategory() const
{
  return m_selectedCategory;
}

void IssueBrowserView::setSelectedCategory(const IssueFilter filter)
{
  if (filter != m_selectedCategory)
  {
    m_selectedCategory = filter;
    if (m_valid)
    {
      refreshDisplayedRows();
    }
    else if (!m_validating)
    {
      invalidate();
    }
  }
}

const IssueCategoryCounts& IssueBrowserView::categoryCounts() const
{
  return m_categoryCounts;
}

void IssueBrowserView::reload()
{
  m_valid = false;
  m_fullRescan = true;
  m_dirtyNodes.clear();
  m_workQueue.clear();
  m_scanStack.clear();
  m_nodeIssues.clear();
  m_stagingNodeIssues.clear();
  m_tableModel->setRows({});
  if (m_categoryCounts != IssueCategoryCounts{})
  {
    m_categoryCounts = {};
    emit categoryCountsChanged();
  }
  invalidate();
}

void IssueBrowserView::deselectAll()
{
  m_tableView->clearSelection();
}

void IssueBrowserView::collectSubtreeNodes(
  const std::vector<mdl::Node*>& roots, std::unordered_set<mdl::Node*>& out) const
{
  for (auto* root : roots)
  {
    if (root == nullptr)
    {
      continue;
    }
    root->accept(kdl::overload(
      [&](auto&& thisLambda, mdl::WorldNode& worldNode) {
        out.insert(&worldNode);
        worldNode.visitChildren(thisLambda);
      },
      [&](auto&& thisLambda, mdl::LayerNode& layerNode) {
        out.insert(&layerNode);
        layerNode.visitChildren(thisLambda);
      },
      [&](auto&& thisLambda, mdl::GroupNode& groupNode) {
        out.insert(&groupNode);
        groupNode.visitChildren(thisLambda);
      },
      [&](auto&& thisLambda, mdl::EntityNode& entityNode) {
        out.insert(&entityNode);
        entityNode.visitChildren(thisLambda);
      },
      [&](mdl::BrushNode& brushNode) { out.insert(&brushNode); },
      [&](mdl::PatchNode& patchNode) { out.insert(&patchNode); }));
  }
}

void IssueBrowserView::collectAncestorNodes(
  const std::vector<mdl::Node*>& roots, std::unordered_set<mdl::Node*>& out) const
{
  for (auto* root : roots)
  {
    if (root == nullptr)
    {
      continue;
    }
    for (auto* parent = root->parent(); parent != nullptr; parent = parent->parent())
    {
      if (!out.insert(parent).second)
      {
        break;
      }
    }
  }
}

void IssueBrowserView::detachAncestorIssues(const std::unordered_set<mdl::Node*>& ancestors)
{
  if (ancestors.empty())
  {
    return;
  }
  std::unordered_set<const mdl::Node*> ancestorsConst;
  ancestorsConst.reserve(ancestors.size());
  for (auto* a : ancestors)
  {
    m_nodeIssues.erase(a);
    m_stagingNodeIssues.erase(a);
    ancestorsConst.insert(a);
  }
  m_tableModel->detachIssuesForNodes(ancestorsConst);
}

void IssueBrowserView::nodesWereAdded(const std::vector<mdl::Node*>& nodes)
{
  if (nodes.empty())
  {
    return;
  }
  std::unordered_set<mdl::Node*> added;
  collectSubtreeNodes(nodes, added);
  std::unordered_set<mdl::Node*> ancestors;
  collectAncestorNodes(nodes, ancestors);
  detachAncestorIssues(ancestors);

  const bool hasEntityOrWorld = std::ranges::any_of(added, [](const mdl::Node* n) {
    return dynamic_cast<const mdl::EntityNode*>(n) != nullptr
           || dynamic_cast<const mdl::WorldNode*>(n) != nullptr;
  });
  if (hasEntityOrWorld)
  {
    reload();
    return;
  }
  if (!m_fullRescan)
  {
    m_dirtyNodes.insert(added.begin(), added.end());
    m_dirtyNodes.insert(ancestors.begin(), ancestors.end());
  }
  invalidate();
}

void IssueBrowserView::nodesWillBeRemoved(const std::vector<mdl::Node*>& nodes)
{
  if (nodes.empty())
  {
    return;
  }
  std::unordered_set<mdl::Node*> removed;
  collectSubtreeNodes(nodes, removed);
  std::unordered_set<mdl::Node*> ancestors;
  collectAncestorNodes(nodes, ancestors);
  std::erase_if(ancestors, [&](mdl::Node* n) { return removed.contains(n); });
  detachAncestorIssues(ancestors);

  bool hasEntityOrWorld = false;
  std::unordered_set<const mdl::Node*> removedConst;
  removedConst.reserve(removed.size());
  for (auto* n : removed)
  {
    hasEntityOrWorld = hasEntityOrWorld
                       || dynamic_cast<const mdl::EntityNode*>(n) != nullptr
                       || dynamic_cast<const mdl::WorldNode*>(n) != nullptr;
    m_nodeIssues.erase(n);
    m_stagingNodeIssues.erase(n);
    m_dirtyNodes.erase(n);
    removedConst.insert(n);
  }

  std::erase_if(m_workQueue, [&](mdl::Node* n) { return removed.contains(n); });
  std::erase_if(m_scanStack, [&](mdl::Node* n) { return removed.contains(n); });
  m_tableModel->removeIssuesForNodes(removedConst);
  if (hasEntityOrWorld)
  {
    reload();
    return;
  }
  if (!m_fullRescan)
  {
    m_dirtyNodes.insert(ancestors.begin(), ancestors.end());
  }
  invalidate();
}

void IssueBrowserView::nodesWillChange(const std::vector<mdl::Node*>& nodes)
{
  if (nodes.empty())
  {
    return;
  }
  std::unordered_set<mdl::Node*> modified;
  collectSubtreeNodes(nodes, modified);
  collectAncestorNodes(nodes, modified);

  std::unordered_set<const mdl::Node*> modifiedConst;
  modifiedConst.reserve(modified.size());
  for (auto* n : modified)
  {
    m_nodeIssues.erase(n);
    m_stagingNodeIssues.erase(n);
    modifiedConst.insert(n);
  }
  m_tableModel->detachIssuesForNodes(modifiedConst);
}

void IssueBrowserView::nodesDidChange(const std::vector<mdl::Node*>& nodes)
{
  if (nodes.empty())
  {
    return;
  }

  // WorldNode or EntityNode changes can affect cross-entity validators (duplicate names,
  // links, soft map bounds), so trigger a non-blocking chunked full rescan; brush/patch/
  // group edits stay O(K) incremental.
  const bool needsFullRescan = std::ranges::any_of(nodes, [](const mdl::Node* n) {
    return dynamic_cast<const mdl::WorldNode*>(n) != nullptr
           || dynamic_cast<const mdl::EntityNode*>(n) != nullptr;
  });

  if (needsFullRescan)
  {
    reload();
    return;
  }

  if (!m_fullRescan)
  {
    collectSubtreeNodes(nodes, m_dirtyNodes);
    collectAncestorNodes(nodes, m_dirtyNodes);
  }
  invalidate();
}

/**
 * Updates the MapDocument selection to match the table view
 */
void IssueBrowserView::updateSelection()
{
  if (!m_valid)
  {
    return;
  }

  auto& map = m_document.map();

  auto nodes = std::vector<mdl::Node*>{};
  for (const auto* issue : collectIssues(getSelection()))
  {
    if (!issue->addSelectableNodes(nodes))
    {
      nodes.clear();
      break;
    }
  }

  mdl::deselectAll(map);
  selectNodes(map, nodes);
}

void IssueBrowserView::refreshDisplayedRows()
{
  auto counts = IssueCategoryCounts{};
  auto rows = std::vector<IssueBrowserRow>{};
  rows.reserve(m_tableModel->rows().size());
  for (const auto& [node, nodeIssueList] : m_nodeIssues)
  {
    for (const auto* issue : nodeIssueList)
    {
      const bool visibleByBaseFilter =
        m_showHiddenIssues
        || (!issue->hidden() && (issue->type() & m_hiddenIssueTypes) == 0);
      if (visibleByBaseFilter)
      {
        const auto category = issueCategoryForType(issue->type(), m_categoryMasks);
        ++counts.total;
        ++counts.byCategory[static_cast<size_t>(category)];

        if (
          m_selectedCategory == IssueFilter::AllIssues
          || issueFilterForCategory(category) == m_selectedCategory)
        {
          rows.push_back(IssueBrowserRow{
            issue,
            node,
            issue->seqId(),
            issue->lineNumber(),
            QString::fromStdString(issue->description()),
            issue->type(),
            issue->hidden()});
        }
      }
    }
  }

  std::ranges::sort(rows, [](const auto& lhs, const auto& rhs) {
    return lhs.seqId > rhs.seqId;
  });
  m_tableModel->setRows(std::move(rows));

  if (counts != m_categoryCounts)
  {
    m_categoryCounts = counts;
    emit categoryCountsChanged();
  }
}

void IssueBrowserView::processValidationChunk()
{
  if (!m_validating)
  {
    return;
  }

  auto& map = m_document.map();
  const auto validators = map.worldNode().registeredValidators();
  constexpr auto ChunkBudget = std::chrono::milliseconds{6};
  const auto startTime = std::chrono::steady_clock::now();
  size_t processed = 0u;

  const auto validateNode = [&](
                              mdl::Node* node,
                              std::unordered_map<mdl::Node*, std::vector<const mdl::Issue*>>&
                                targetMap) {
    auto issues = node->issues(validators);
    if (!issues.empty())
    {
      targetMap.insert_or_assign(node, std::move(issues));
    }
    else
    {
      targetMap.erase(node);
    }
  };

  while (!m_workQueue.empty() || !m_scanStack.empty())
  {
    if (!m_scanStack.empty())
    {
      auto* node = m_scanStack.back();
      m_scanStack.pop_back();
      validateNode(node, m_stagingNodeIssues);
      const auto& children = node->children();
      m_scanStack.insert(m_scanStack.end(), children.rbegin(), children.rend());
    }
    else
    {
      auto* node = m_workQueue.back();
      m_workQueue.pop_back();
      validateNode(node, m_nodeIssues);
    }

    ++processed;
    if (
      (processed & 255u) == 0u
      && (std::chrono::steady_clock::now() - startTime) >= ChunkBudget)
    {
      m_chunkTimer->start(0);
      return;
    }
  }

  if (m_fullRescan)
  {
    m_nodeIssues = std::move(m_stagingNodeIssues);
    m_stagingNodeIssues.clear();
    m_fullRescan = false;
  }

  refreshDisplayedRows();
  m_valid = true;
  m_hasValidatedOnce = true;
  m_validating = false;
  m_tableView->setEnabled(true);
  m_tableView->setUpdatesEnabled(true);
  m_stackedLayout->setCurrentWidget(m_tableView);
}

void IssueBrowserView::applyQuickFix(const mdl::IssueQuickFix& quickFix)
{
  auto& map = m_document.map();
  const auto issues = collectIssues(getSelection());

  auto transaction =
    mdl::Transaction{map, fmt::format("Apply Quick Fix ({})", quickFix.description())};
  updateSelection();
  quickFix.apply(map, issues);
  transaction.commit();
}

std::vector<const mdl::Issue*> IssueBrowserView::collectIssues(
  const QList<QModelIndex>& indices) const
{
  if (!m_valid)
  {
    return {};
  }

  const auto& rows = m_tableModel->rows();
  auto issues = std::vector<const mdl::Issue*>{};
  issues.reserve(static_cast<size_t>(indices.size()));
  for (const auto& index : indices)
  {
    if (!index.isValid())
    {
      continue;
    }
    const auto row = static_cast<size_t>(index.row());
    if (row < rows.size() && rows[row].issue != nullptr)
    {
      issues.push_back(rows[row].issue);
    }
  }

  // The QModelIndex list returned by getSelection() contains duplicates
  // (not sure why, current row and selected row?)
  kdl::vec_sort_and_remove_duplicates(issues);
  return issues;
}

std::vector<const mdl::IssueQuickFix*> IssueBrowserView::collectQuickFixes(
  const QList<QModelIndex>& indices) const
{
  if (!m_valid || indices.empty())
  {
    return {};
  }

  const auto& rows = m_tableModel->rows();
  auto issueTypes = ~static_cast<mdl::IssueType>(0);
  for (const auto& index : indices)
  {
    if (!index.isValid())
    {
      continue;
    }
    const auto rowIdx = static_cast<size_t>(index.row());
    if (rowIdx >= rows.size())
    {
      continue;
    }
    const auto& row = rows[rowIdx];
    issueTypes &= row.type;
  }

  return m_document.map().worldNode().quickFixes(issueTypes);
}

mdl::IssueType IssueBrowserView::issueTypeMask() const
{
  auto result = ~static_cast<mdl::IssueType>(0);
  for (const auto* issue : collectIssues(getSelection()))
  {
    result &= issue->type();
  }
  return result;
}

void IssueBrowserView::setIssueVisibility(const bool show)
{
  auto& map = m_document.map();
  for (const auto* issue : collectIssues(getSelection()))
  {
    map.setIssueHidden(*issue, !show);
  }

  if (m_valid)
  {
    refreshDisplayedRows();
  }
  else
  {
    invalidate();
  }
}

QList<QModelIndex> IssueBrowserView::getSelection() const
{
  return m_tableView->selectionModel()->selectedIndexes();
}

void IssueBrowserView::bindEvents()
{
  m_tableView->setContextMenuPolicy(Qt::CustomContextMenu);
  connect(
    m_tableView,
    &QWidget::customContextMenuRequested,
    this,
    &IssueBrowserView::itemRightClicked);

  connect(
    m_tableView->selectionModel(),
    &QItemSelectionModel::selectionChanged,
    this,
    &IssueBrowserView::itemSelectionChanged);

  connect(
    m_validateSignalDelayer,
    &SignalDelayer::processSignal,
    this,
    &IssueBrowserView::validate);

  connect(
    m_chunkTimer, &QTimer::timeout, this, &IssueBrowserView::processValidationChunk);
}

void IssueBrowserView::itemRightClicked(const QPoint& pos)
{
  if (!m_valid)
  {
    return;
  }

  const auto selectedIndexes = m_tableView->selectionModel()->selectedIndexes();
  if (selectedIndexes.empty())
  {
    return;
  }

  auto* popupMenu = new QMenu{this};
  popupMenu->setAttribute(Qt::WA_DeleteOnClose);
  popupMenu->addAction(tr("Show"), this, &IssueBrowserView::showIssues);
  popupMenu->addAction(tr("Hide"), this, &IssueBrowserView::hideIssues);

  const auto quickFixes = collectQuickFixes(selectedIndexes);
  if (!quickFixes.empty())
  {
    popupMenu->addSeparator();
    auto* quickFixMenu = popupMenu->addMenu(tr("Fix"));

    for (const auto* quickFix : quickFixes)
    {
      quickFixMenu->addAction(
        QString::fromStdString(quickFix->description()), this, [&, quickFix]() {
          applyQuickFix(*quickFix);
        });
    }
  }

  // `pos` is in m_tableView->viewport() coordinates as per:
  // http://doc.qt.io/qt-5/qwidget.html#customContextMenuRequested
  popupMenu->popup(m_tableView->viewport()->mapToGlobal(pos));
}

void IssueBrowserView::itemSelectionChanged()
{
  updateSelection();
}

void IssueBrowserView::showIssues()
{
  setIssueVisibility(true);
}

void IssueBrowserView::hideIssues()
{
  setIssueVisibility(false);
}

void IssueBrowserView::invalidate()
{
  m_valid = false;
  m_validating = false;
  m_chunkTimer->stop();
  m_tableView->setEnabled(false);
  // D14: keep the existing issue rows visible and greyed out rather than replacing
  // the panel with "Validating, please wait...".
  m_tableView->setUpdatesEnabled(true);
  m_stackedLayout->setCurrentWidget(m_tableView);

  m_validateSignalDelayer->queueSignal();
}

void IssueBrowserView::validate()
{
  if (!m_valid)
  {
    m_validating = true;
    if (m_fullRescan)
    {
      m_stagingNodeIssues.clear();
      m_scanStack.clear();
      m_workQueue.clear();
      m_scanStack.push_back(&m_document.map().worldNode());
    }
    else
    {
      m_dirtyNodes.insert(m_workQueue.begin(), m_workQueue.end());
      m_workQueue.clear();
      m_workQueue.reserve(m_dirtyNodes.size());
      for (auto* node : m_dirtyNodes)
      {
        m_workQueue.push_back(node);
      }
      m_dirtyNodes.clear();
    }
    processValidationChunk();
  }
}

// IssueBrowserModel

IssueBrowserModel::IssueBrowserModel(QObject* parent)
  : QAbstractTableModel{parent}
{
}

void IssueBrowserModel::setRows(std::vector<IssueBrowserRow> rows)
{
  beginResetModel();
  m_rows = std::move(rows);
  endResetModel();
}

void IssueBrowserModel::removeIssuesForNodes(
  const std::unordered_set<const mdl::Node*>& removedNodes)
{
  if (removedNodes.empty() || m_rows.empty())
  {
    return;
  }

  const auto anyRemoved = std::ranges::any_of(
    m_rows, [&](const auto& row) { return removedNodes.contains(row.node); });
  if (!anyRemoved)
  {
    return;
  }

  beginResetModel();
  std::erase_if(
    m_rows, [&](const auto& row) { return removedNodes.contains(row.node); });
  endResetModel();
}

void IssueBrowserModel::detachIssuesForNodes(
  const std::unordered_set<const mdl::Node*>& modifiedNodes)
{
  if (modifiedNodes.empty() || m_rows.empty())
  {
    return;
  }

  for (auto& row : m_rows)
  {
    if (modifiedNodes.contains(row.node))
    {
      row.issue = nullptr;
    }
  }
}

const std::vector<IssueBrowserRow>& IssueBrowserModel::rows() const
{
  return m_rows;
}

int IssueBrowserModel::rowCount(const QModelIndex& parent) const
{
  return parent.isValid() ? 0 : static_cast<int>(m_rows.size());
}

int IssueBrowserModel::columnCount(const QModelIndex& parent) const
{
  return parent.isValid() ? 0 : 2;
}

QVariant IssueBrowserModel::data(const QModelIndex& index, const int role) const
{
  if (
    !index.isValid() || index.row() < 0
    || index.row() >= static_cast<int>(m_rows.size()) || index.column() < 0
    || index.column() >= 2)
  {
    return QVariant{};
  }

  const auto& row = m_rows.at(static_cast<size_t>(index.row()));

  if (role == Qt::DisplayRole)
  {
    if (index.column() == 0)
    {
      if (row.lineNumber > 0)
      {
        return QVariant::fromValue<size_t>(row.lineNumber);
      }
    }
    else
    {
      return QVariant{row.description};
    }
  }
  else if (role == Qt::FontRole)
  {
    if (row.hidden)
    {
      // hidden issues are italic
      auto italicFont = QFont{};
      italicFont.setItalic(true);
      return QVariant{italicFont};
    }
  }

  return QVariant{};
}

QVariant IssueBrowserModel::headerData(
  const int section, const Qt::Orientation orientation, const int role) const
{
  if (role != Qt::DisplayRole)
  {
    return QVariant{};
  }

  if (orientation == Qt::Horizontal)
  {
    if (section == 0)
    {
      return QVariant{tr("Line")};
    }
    if (section == 1)
    {
      return QVariant{tr("Description")};
    }
  }
  return QVariant{};
}

} // namespace tb::ui
