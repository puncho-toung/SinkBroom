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

#include <QAbstractTableModel>
#include <QString>
#include <QWidget>

#include "mdl/IssueType.h"
#include "ui/ProblemCategories.h"

#include <unordered_map>
#include <unordered_set>
#include <vector>

class QLabel;
class QStackedLayout;
class QTableView;
class QTimer;

namespace tb
{
namespace mdl
{
class Issue;
class IssueQuickFix;
class Node;
} // namespace mdl

namespace ui
{
class IssueBrowserModel;
class MapDocument;
class SignalDelayer;

struct IssueBrowserRow
{
  const mdl::Issue* issue = nullptr;
  const mdl::Node* node = nullptr;
  size_t seqId = 0u;
  size_t lineNumber = 0u;
  QString description;
  mdl::IssueType type = 0;
  bool hidden = false;
};

class IssueBrowserView : public QWidget
{
  Q_OBJECT
private:
  MapDocument& m_document;

  int m_hiddenIssueTypes = 0;
  bool m_showHiddenIssues = false;
  IssueCategoryMasks m_categoryMasks{};
  IssueFilter m_selectedCategory = IssueFilter::AllIssues;
  IssueCategoryCounts m_categoryCounts{};

  bool m_valid = false;
  bool m_hasValidatedOnce = false;
  bool m_fullRescan = true;
  bool m_validating = false;

  QStackedLayout* m_stackedLayout = nullptr;
  QTableView* m_tableView = nullptr;
  QLabel* m_validatingLabel = nullptr;
  IssueBrowserModel* m_tableModel = nullptr;

  SignalDelayer* m_validateSignalDelayer = nullptr;
  QTimer* m_chunkTimer = nullptr;

  std::unordered_map<mdl::Node*, std::vector<const mdl::Issue*>> m_nodeIssues;
  std::unordered_map<mdl::Node*, std::vector<const mdl::Issue*>> m_stagingNodeIssues;
  std::unordered_set<mdl::Node*> m_dirtyNodes;
  std::vector<mdl::Node*> m_workQueue;
  std::vector<mdl::Node*> m_scanStack;

public:
  explicit IssueBrowserView(MapDocument& document, QWidget* parent = nullptr);

private:
  void createGui();

public:
  int hiddenIssueTypes() const;
  void setHiddenIssueTypes(int hiddenIssueTypes);
  void setShowHiddenIssues(bool show);
  void setCategoryMasks(const IssueCategoryMasks& masks);
  IssueFilter selectedCategory() const;
  void setSelectedCategory(IssueFilter filter);
  const IssueCategoryCounts& categoryCounts() const;
  void reload();
  void deselectAll();

  void nodesWereAdded(const std::vector<mdl::Node*>& nodes);
  void nodesWillBeRemoved(const std::vector<mdl::Node*>& nodes);
  void nodesWillChange(const std::vector<mdl::Node*>& nodes);
  void nodesDidChange(const std::vector<mdl::Node*>& nodes);

private:
  void collectSubtreeNodes(
    const std::vector<mdl::Node*>& roots, std::unordered_set<mdl::Node*>& out) const;
  void collectAncestorNodes(
    const std::vector<mdl::Node*>& roots, std::unordered_set<mdl::Node*>& out) const;
  void detachAncestorIssues(const std::unordered_set<mdl::Node*>& ancestors);
  void refreshDisplayedRows();
  void processValidationChunk();

  std::vector<const mdl::Issue*> collectIssues(const QList<QModelIndex>& indices) const;
  std::vector<const mdl::IssueQuickFix*> collectQuickFixes(
    const QList<QModelIndex>& indices) const;
  mdl::IssueType issueTypeMask() const;

  void setIssueVisibility(bool show);

  QList<QModelIndex> getSelection() const;
  void updateSelection();
  void bindEvents();

  void itemRightClicked(const QPoint& pos);
  void itemSelectionChanged();
  void showIssues();
  void hideIssues();
  void applyQuickFix(const mdl::IssueQuickFix& quickFix);

private:
  void invalidate();
public slots:
  void validate();

signals:
  void categoryCountsChanged();
};

/**
 * Table model storing snapshot issue display rows so stale greyed rows remain safe to
 * paint during incremental/chunked background validation (ES D14).
 */
class IssueBrowserModel : public QAbstractTableModel
{
  Q_OBJECT
private:
  std::vector<IssueBrowserRow> m_rows;

public:
  explicit IssueBrowserModel(QObject* parent);

  void setRows(std::vector<IssueBrowserRow> rows);
  void removeIssuesForNodes(const std::unordered_set<const mdl::Node*>& removedNodes);
  void detachIssuesForNodes(const std::unordered_set<const mdl::Node*>& modifiedNodes);
  const std::vector<IssueBrowserRow>& rows() const;

public: // QAbstractTableModel overrides
  int rowCount(const QModelIndex& parent) const override;
  int columnCount(const QModelIndex& parent) const override;
  QVariant data(const QModelIndex& index, int role) const override;
  QVariant headerData(int section, Qt::Orientation orientation, int role) const override;
};
} // namespace ui
} // namespace tb
