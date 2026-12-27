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

#include "ui/IssueBrowser.h"

#include <QAbstractItemView>
#include <QCheckBox>
#include <QComboBox>
#include <QHBoxLayout>
#include <QList>
#include <QSignalBlocker>
#include <QStringList>
#include <QVBoxLayout>

#include "mdl/Map.h"
#include "mdl/Validator.h"
#include "mdl/WorldNode.h"
#include "ui/BorderLine.h"
#include "ui/FlagsPopupEditor.h"
#include "ui/IssueBrowserView.h"
#include "ui/MapDocument.h"
#include "ui/ViewConstants.h"

#include "kd/contracts.h"

namespace tb::ui
{
namespace
{

constexpr std::array<IssueFilter, IssueFilterCount> AllIssueFilters = {
  IssueFilter::AllIssues,
  IssueFilter::EntitiesAndDefinitions,
  IssueFilter::PropertiesAndLinks,
  IssueFilter::GeometryAndUv,
  IssueFilter::MapBoundsAndPaths,
  IssueFilter::Groups,
  IssueFilter::Other,
};

QString formatIssueFilterItemText(const IssueFilter filter, const size_t count)
{
  const auto label = issueFilterLabel(filter);
  return QString{"%1 (%2)"}
    .arg(QString::fromUtf8(label.data(), static_cast<qsizetype>(label.size())))
    .arg(static_cast<qulonglong>(count));
}

} // namespace

IssueBrowser::IssueBrowser(MapDocument& document, QWidget* parent)
  : SidebarPanel{parent}
  , m_document{document}
  , m_view{new IssueBrowserView{m_document}}
{
  // no lower than the info panel that held this page
  setMinimumHeight(100);

  // the dock's tab bar has no room for the controls, so they head the panel: category
  // filter on the left, hidden-issues toggle and validator filter on the right
  auto* sizer = new QVBoxLayout{};
  sizer->setContentsMargins(0, 0, 0, 0);
  sizer->setSpacing(0);
  sizer->addWidget(createControlBar(), 0);
  sizer->addWidget(new BorderLine{}, 0);
  sizer->addWidget(m_view, 1);
  setLayout(sizer);

  connect(
    m_view,
    &IssueBrowserView::categoryCountsChanged,
    this,
    &IssueBrowser::updateCategoryCounts);

  connectObservers();
  updateFilterFlags();
  updateCategoryCounts();
}

QString IssueBrowser::panelId() const
{
  return QString::fromLatin1(PanelId);
}

QString IssueBrowser::title() const
{
  return tr("Issues");
}

std::filesystem::path IssueBrowser::iconPath() const
{
  return "Issues.svg";
}

bool IssueBrowser::shownByDefault() const
{
  return true;
}

Qt::DockWidgetArea IssueBrowser::defaultArea() const
{
  return Qt::BottomDockWidgetArea;
}

IssueFilter IssueBrowser::selectedCategory() const
{
  return m_view->selectedCategory();
}

void IssueBrowser::setSelectedCategory(const IssueFilter filter)
{
  const auto filterIndex = static_cast<size_t>(filter);
  contract_pre(filterIndex < m_filterComboIndices.size());

  if (m_categoryCombo)
  {
    const auto blocker = QSignalBlocker{m_categoryCombo};
    m_categoryCombo->setCurrentIndex(m_filterComboIndices[filterIndex]);
  }
  m_view->setSelectedCategory(filter);
}

QWidget* IssueBrowser::createControlBar()
{
  auto* barPage = new QWidget{};

  m_categoryCombo = new QComboBox{};
  m_categoryCombo->setObjectName("IssueBrowser_CategoryCombo");
  m_categoryCombo->setToolTip(tr("Filter issues by category"));
  m_categoryCombo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
  m_categoryCombo->setMinimumContentsLength(8);
  m_categoryCombo->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
  m_categoryCombo->setMaximumWidth(230);
  if (auto* popupView = m_categoryCombo->view())
  {
    popupView->setMinimumWidth(
      m_categoryCombo->fontMetrics().horizontalAdvance(
        QStringLiteral("Entities & Definitions (99999)"))
      + 36);
  }

  const auto addFilterItem = [&](const IssueFilter filter) {
    const auto comboIndex = m_categoryCombo->count();
    m_categoryCombo->addItem(
      formatIssueFilterItemText(filter, 0u), static_cast<int>(filter));
    m_filterComboIndices[static_cast<size_t>(filter)] = comboIndex;
  };

  addFilterItem(IssueFilter::AllIssues);
  m_categoryCombo->insertSeparator(m_categoryCombo->count());
  for (size_t i = 0u; i < IssueCategoryCount; ++i)
  {
    addFilterItem(issueFilterForCategory(static_cast<IssueCategory>(i)));
  }

  connect(
    m_categoryCombo,
    &QComboBox::currentIndexChanged,
    this,
    &IssueBrowser::categoryFilterChanged);

  m_showHiddenIssuesCheckBox = new QCheckBox{"Show hidden issues"};
  connect(
    m_showHiddenIssuesCheckBox,
    &QCheckBox::checkStateChanged,
    this,
    &IssueBrowser::showHiddenIssuesChanged);

  m_filterEditor = new FlagsPopupEditor{1, "Filter", false};
  connect(
    m_filterEditor, &FlagsPopupEditor::flagChanged, this, &IssueBrowser::filterChanged);

  auto* barPageSizer = new QHBoxLayout{};
  barPageSizer->setContentsMargins(
    LayoutConstants::NarrowHMargin,
    LayoutConstants::NarrowVMargin,
    LayoutConstants::NarrowHMargin,
    LayoutConstants::NarrowVMargin);
  barPageSizer->setSpacing(LayoutConstants::MediumHMargin);
  barPageSizer->addWidget(m_categoryCombo, 1, Qt::AlignVCenter);
  barPageSizer->addStretch(1);
  barPageSizer->addWidget(m_showHiddenIssuesCheckBox, 0, Qt::AlignVCenter);
  barPageSizer->addWidget(m_filterEditor, 0, Qt::AlignVCenter);
  barPage->setLayout(barPageSizer);

  return barPage;
}

void IssueBrowser::connectObservers()
{
  m_notifierConnection += m_document.documentWasLoadedNotifier.connect([&] {
    m_view->reload();
    updateFilterFlags();
    resetCategoryFilter();
  });
  m_notifierConnection +=
    m_document.documentWasSavedNotifier.connect([&] { m_view->update(); });
  m_notifierConnection += m_document.nodesWereAddedNotifier.connect(
    [&](const auto& nodes) { m_view->nodesWereAdded(nodes); });
  m_notifierConnection += m_document.nodesWillBeRemovedNotifier.connect(
    [&](const auto& nodes) { m_view->nodesWillBeRemoved(nodes); });
  m_notifierConnection += m_document.nodesWillChangeNotifier.connect(
    [&](const auto& nodes) { m_view->nodesWillChange(nodes); });
  m_notifierConnection += m_document.nodesDidChangeNotifier.connect(
    [&](const auto& nodes) { m_view->nodesDidChange(nodes); });
  m_notifierConnection +=
    m_document.materialCollectionsDidChangeNotifier.connect([&] { m_view->reload(); });
  m_notifierConnection +=
    m_document.entityDefinitionsDidChangeNotifier.connect([&] { m_view->reload(); });
}

void IssueBrowser::updateFilterFlags()
{
  auto flags = QList<int>{};
  auto labels = QStringList{};

  const auto& map = m_document.map();
  const auto validators = map.worldNode().registeredValidators();

  for (const auto* validator : validators)
  {
    flags.push_back(validator->type());
    labels.push_back(QString::fromStdString(validator->description()));
  }

  m_view->setCategoryMasks(buildIssueCategoryMasks(validators));
  m_filterEditor->setFlags(flags, labels);
  m_view->setHiddenIssueTypes(0);
  m_filterEditor->setFlagValue(~0);
}

void IssueBrowser::resetCategoryFilter()
{
  setSelectedCategory(IssueFilter::AllIssues);
}

void IssueBrowser::updateCategoryCounts()
{
  const auto& counts = m_view->categoryCounts();
  for (const auto filter : AllIssueFilters)
  {
    const auto newCount = issueCountForFilter(counts, filter);
    const auto oldCount = issueCountForFilter(m_displayedCounts, filter);
    if (!m_displayedCountsInitialized || newCount != oldCount)
    {
      const auto comboIndex = m_filterComboIndices[static_cast<size_t>(filter)];
      m_categoryCombo->setItemText(
        comboIndex, formatIssueFilterItemText(filter, newCount));
    }
  }

  m_displayedCounts = counts;
  m_displayedCountsInitialized = true;
}

void IssueBrowser::categoryFilterChanged(const int index)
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

  m_view->setSelectedCategory(static_cast<IssueFilter>(rawFilter));
}

void IssueBrowser::showHiddenIssuesChanged()
{
  m_view->setShowHiddenIssues(m_showHiddenIssuesCheckBox->isChecked());
}

void IssueBrowser::filterChanged(
  const size_t /* index */,
  const int /* value */,
  const int setFlag,
  const int /* mixedFlag */)
{
  m_view->setHiddenIssueTypes(~setFlag);
}

} // namespace tb::ui
