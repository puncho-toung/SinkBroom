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

#include "ui/ToolbarsCustomizationModule.h"

#include <QBoxLayout>
#include <QCheckBox>
#include <QGroupBox>
#include <QIcon>
#include <QLabel>
#include <QListWidget>
#include <QPushButton>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QStringList>
#include <QTreeWidget>

#include "base/PreferenceManager.h"
#include "prefs/Preferences.h"
#include "ui/ImageUtils.h"
#include "ui/QPathUtils.h"
#include "ui/QStyleUtils.h"
#include "ui/ViewConstants.h"

#include <unordered_map>
#include <unordered_set>

namespace tb::ui
{
namespace
{

constexpr int EntryIdRole = Qt::UserRole;

std::vector<QString> catalogIds()
{
  const auto catalog = defaultToolSidebarEntryCatalog();
  auto ids = std::vector<QString>{};
  ids.reserve(catalog.size());
  for (const auto& entry : catalog)
  {
    ids.push_back(entry.id);
  }
  return ids;
}

std::vector<QString> knownIdsWithSaved(const ToolSidebarLayoutConfig& saved)
{
  auto ids = catalogIds();
  auto seen = std::unordered_set<QString>{ids.begin(), ids.end()};
  for (const auto& island : saved.islands)
  {
    for (const auto& id : island)
    {
      if (!id.isEmpty() && seen.insert(id).second)
      {
        ids.push_back(id);
      }
    }
  }
  return ids;
}

std::unordered_map<QString, ToolSidebarEntryMeta> catalogMap()
{
  auto map = std::unordered_map<QString, ToolSidebarEntryMeta>{};
  for (const auto& entry : defaultToolSidebarEntryCatalog())
  {
    map.emplace(entry.id, entry);
  }
  return map;
}

std::unordered_map<QString, TopToolbarEntryMeta> topToolbarCatalogMap()
{
  auto map = std::unordered_map<QString, TopToolbarEntryMeta>{};
  for (const auto& entry : defaultTopToolbarCatalog())
  {
    map.emplace(entry.id, entry);
  }
  return map;
}

} // namespace

ToolbarsCustomizationModule::ToolbarsCustomizationModule(QWidget* parent)
  : UiCustomizationModule{parent}
{
  createGui();
  updateControls();
}

QString ToolbarsCustomizationModule::moduleId() const
{
  return QStringLiteral("toolbars");
}

QString ToolbarsCustomizationModule::title() const
{
  return tr("Toolbars");
}

void ToolbarsCustomizationModule::createGui()
{
  auto* content = new QWidget{};
  auto* contentLayout = new QVBoxLayout{content};
  contentLayout->setContentsMargins(
    LayoutConstants::WideHMargin,
    LayoutConstants::WideVMargin,
    LayoutConstants::WideHMargin,
    LayoutConstants::WideVMargin);
  contentLayout->setSpacing(LayoutConstants::WideVMargin);

  // Sidebar lock setting
  auto* behaviorGroup = new QGroupBox{tr("Left Tool Sidebar"), content};
  auto* behaviorLayout = new QVBoxLayout{behaviorGroup};
  m_lockCheckBox = new QCheckBox{
    tr("Lock left tool sidebar (prevent drag-and-drop)"), behaviorGroup};
  m_lockCheckBox->setObjectName(QStringLiteral("ToolbarsCustomizationModule_lockCheckBox"));
  behaviorLayout->addWidget(m_lockCheckBox);

  auto* infoLabel = new QLabel{
    tr("Arrange left sidebar panels into visual island groups. You can also drag and "
       "drop icons directly on the sidebar when unlocked."),
    behaviorGroup};
  infoLabel->setWordWrap(true);
  setInfoStyle(infoLabel);
  behaviorLayout->addWidget(infoLabel);
  contentLayout->addWidget(behaviorGroup);

  // Island grouping editor
  auto* islandsGroup = new QGroupBox{tr("Sidebar Islands"), content};
  auto* islandsLayout = new QHBoxLayout{islandsGroup};
  islandsLayout->setSpacing(LayoutConstants::MediumHMargin);

  m_islandTree = new QTreeWidget{islandsGroup};
  m_islandTree->setObjectName(QStringLiteral("ToolbarsCustomizationModule_islandTree"));
  m_islandTree->setHeaderHidden(true);
  m_islandTree->setRootIsDecorated(true);
  m_islandTree->setSelectionMode(QAbstractItemView::SingleSelection);
  m_islandTree->setMinimumHeight(200);

  auto* btnCol = new QVBoxLayout{};
  m_moveUpButton = new QPushButton{tr("Move Up"), islandsGroup};
  m_moveDownButton = new QPushButton{tr("Move Down"), islandsGroup};
  m_movePrevIslandButton = new QPushButton{tr("Move to Previous Island"), islandsGroup};
  m_moveNextIslandButton = new QPushButton{tr("Move to Next Island"), islandsGroup};
  m_splitNewIslandButton = new QPushButton{tr("Split to New Island"), islandsGroup};
  m_resetIslandsButton = new QPushButton{tr("Reset Default Islands"), islandsGroup};

  btnCol->addWidget(m_moveUpButton);
  btnCol->addWidget(m_moveDownButton);
  btnCol->addSpacing(LayoutConstants::MediumVMargin);
  btnCol->addWidget(m_movePrevIslandButton);
  btnCol->addWidget(m_moveNextIslandButton);
  btnCol->addWidget(m_splitNewIslandButton);
  btnCol->addStretch(1);
  btnCol->addWidget(m_resetIslandsButton);

  islandsLayout->addWidget(m_islandTree, 1);
  islandsLayout->addLayout(btnCol);
  contentLayout->addWidget(islandsGroup, 1);

  // Top Tool Toolbar editor
  auto* topBarGroup = new QGroupBox{tr("Top Tool Toolbar"), content};
  auto* topBarOuter = new QVBoxLayout{topBarGroup};
  auto* topBarInfo = new QLabel{
    tr("Check tools and actions to display on the top toolbar and use Move Up / Move Down "
       "to reorder them. Grid, Compile & Launch, and viewport panel buttons remain anchored."),
    topBarGroup};
  topBarInfo->setWordWrap(true);
  setInfoStyle(topBarInfo);
  topBarOuter->addWidget(topBarInfo);

  auto* topBarRow = new QHBoxLayout{};
  topBarRow->setSpacing(LayoutConstants::MediumHMargin);
  m_topToolbarList = new QListWidget{topBarGroup};
  m_topToolbarList->setObjectName(
    QStringLiteral("ToolbarsCustomizationModule_topToolbarList"));
  m_topToolbarList->setSelectionMode(QAbstractItemView::SingleSelection);
  m_topToolbarList->setMinimumHeight(200);

  auto* topBarBtnCol = new QVBoxLayout{};
  m_topToolbarMoveUpButton = new QPushButton{tr("Move Up"), topBarGroup};
  m_topToolbarMoveDownButton = new QPushButton{tr("Move Down"), topBarGroup};
  m_topToolbarResetButton = new QPushButton{tr("Reset Default Toolbar"), topBarGroup};
  topBarBtnCol->addWidget(m_topToolbarMoveUpButton);
  topBarBtnCol->addWidget(m_topToolbarMoveDownButton);
  topBarBtnCol->addStretch(1);
  topBarBtnCol->addWidget(m_topToolbarResetButton);

  topBarRow->addWidget(m_topToolbarList, 1);
  topBarRow->addLayout(topBarBtnCol);
  topBarOuter->addLayout(topBarRow, 1);
  contentLayout->addWidget(topBarGroup, 1);

  auto* scrollArea = new QScrollArea{this};
  scrollArea->setWidget(content);
  scrollArea->setWidgetResizable(true);
  scrollArea->setFrameShape(QFrame::NoFrame);
  scrollArea->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);

  auto* rootLayout = new QVBoxLayout{this};
  rootLayout->setContentsMargins(0, 0, 0, 0);
  rootLayout->addWidget(scrollArea);

  connect(
    m_lockCheckBox,
    &QCheckBox::toggled,
    this,
    &ToolbarsCustomizationModule::onLockToggled);
  connect(
    m_islandTree,
    &QTreeWidget::currentItemChanged,
    this,
    [this](QTreeWidgetItem*, QTreeWidgetItem*) { updateButtonStates(); });
  connect(
    m_islandTree,
    &QTreeWidget::itemChanged,
    this,
    &ToolbarsCustomizationModule::onIslandItemChanged);
  connect(
    m_moveUpButton,
    &QPushButton::clicked,
    this,
    &ToolbarsCustomizationModule::onMoveUp);
  connect(
    m_moveDownButton,
    &QPushButton::clicked,
    this,
    &ToolbarsCustomizationModule::onMoveDown);
  connect(
    m_movePrevIslandButton,
    &QPushButton::clicked,
    this,
    &ToolbarsCustomizationModule::onMovePrevIsland);
  connect(
    m_moveNextIslandButton,
    &QPushButton::clicked,
    this,
    &ToolbarsCustomizationModule::onMoveNextIsland);
  connect(
    m_splitNewIslandButton,
    &QPushButton::clicked,
    this,
    &ToolbarsCustomizationModule::onSplitNewIsland);
  connect(
    m_resetIslandsButton,
    &QPushButton::clicked,
    this,
    &ToolbarsCustomizationModule::onResetIslands);

  connect(
    m_topToolbarList,
    &QListWidget::currentRowChanged,
    this,
    [this](int) { updateTopToolbarButtonStates(); });
  connect(
    m_topToolbarList,
    &QListWidget::itemChanged,
    this,
    &ToolbarsCustomizationModule::onTopToolbarItemChanged);
  connect(
    m_topToolbarMoveUpButton,
    &QPushButton::clicked,
    this,
    &ToolbarsCustomizationModule::onTopToolbarMoveUp);
  connect(
    m_topToolbarMoveDownButton,
    &QPushButton::clicked,
    this,
    &ToolbarsCustomizationModule::onTopToolbarMoveDown);
  connect(
    m_topToolbarResetButton,
    &QPushButton::clicked,
    this,
    &ToolbarsCustomizationModule::onTopToolbarReset);
}

void ToolbarsCustomizationModule::updateControls()
{
  if (m_updatingControls)
  {
    return;
  }

  auto& prefs = PreferenceManager::instance();
  const bool pendingLocked = prefs.getPendingValue(Preferences::ToolSidebarLocked);
  const auto parsed =
    parseToolSidebarLayout(prefs.getPendingValue(Preferences::ToolSidebarLayout));
  auto nextLayout = reconcileToolSidebarLayout(parsed, knownIdsWithSaved(parsed));
  if (nextLayout.islands.empty())
  {
    nextLayout = defaultToolSidebarLayout();
  }
  const auto nextTopToolbarLayout =
    parseTopToolbarLayout(prefs.getPendingValue(Preferences::TopToolbarLayout));

  if (
    m_initialized && nextLayout == m_layout && nextTopToolbarLayout == m_topToolbarLayout
    && pendingLocked == m_locked)
  {
    return;
  }

  m_updatingControls = true;
  m_locked = pendingLocked;
  m_layout = std::move(nextLayout);
  m_topToolbarLayout = nextTopToolbarLayout;
  m_initialized = true;

  {
    const QSignalBlocker blocker{m_lockCheckBox};
    m_lockCheckBox->setChecked(m_locked);
  }

  const auto prevSelected = selectedEntry();
  rebuildIslandTree(prevSelected ? prevSelected->id : QString{});
  rebuildTopToolbarList(selectedTopToolbarEntryId());

  m_updatingControls = false;
}

void ToolbarsCustomizationModule::resetToDefaults()
{
  m_updatingControls = true;
  m_initialized = false;
  auto& prefs = PreferenceManager::instance();
  prefs.resetToDefault(Preferences::ToolSidebarLocked);
  prefs.resetToDefault(Preferences::ToolSidebarLayout);
  prefs.resetToDefault(Preferences::TopToolbarLayout);
  m_updatingControls = false;
  updateControls();
}

void ToolbarsCustomizationModule::rebuildIslandTree(const QString& selectEntryId)
{
  const QSignalBlocker blocker{m_islandTree};
  m_islandTree->clear();

  const auto metaById = catalogMap();
  QTreeWidgetItem* itemToSelect = nullptr;

  for (size_t i = 0u; i < m_layout.islands.size(); ++i)
  {
    auto* islandItem =
      new QTreeWidgetItem{m_islandTree, QStringList{tr("Island %1").arg(i + 1u)}};
    islandItem->setFlags(Qt::ItemIsEnabled);
    auto boldFont = islandItem->font(0);
    boldFont.setBold(true);
    islandItem->setFont(0, boldFont);

    for (const auto& entryId : m_layout.islands[i])
    {
      QString label = entryId;
      QIcon icon;
      if (const auto it = metaById.find(entryId); it != metaById.end())
      {
        label = it->second.label;
        if (!it->second.iconFile.isEmpty())
        {
          icon = loadSVGIcon(pathFromQString(it->second.iconFile));
        }
      }

      auto* entryItem = new QTreeWidgetItem{islandItem, QStringList{label}};
      entryItem->setFlags(
        Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsUserCheckable);
      entryItem->setCheckState(
        0, isToolSidebarEntryHidden(m_layout, entryId) ? Qt::Unchecked : Qt::Checked);
      entryItem->setIcon(0, icon);
      entryItem->setData(0, EntryIdRole, entryId);
      if (!selectEntryId.isEmpty() && entryId == selectEntryId)
      {
        itemToSelect = entryItem;
      }
    }

    islandItem->setExpanded(true);
  }

  if (itemToSelect)
  {
    m_islandTree->setCurrentItem(itemToSelect);
  }
  updateButtonStates();
}

std::optional<ToolbarsCustomizationModule::SelectedEntry> ToolbarsCustomizationModule::
  selectedEntry() const
{
  const auto* item = m_islandTree ? m_islandTree->currentItem() : nullptr;
  if (!item || !item->parent())
  {
    return std::nullopt;
  }

  const QString entryId = item->data(0, EntryIdRole).toString();
  if (entryId.isEmpty())
  {
    return std::nullopt;
  }

  for (size_t i = 0u; i < m_layout.islands.size(); ++i)
  {
    for (size_t j = 0u; j < m_layout.islands[i].size(); ++j)
    {
      if (m_layout.islands[i][j] == entryId)
      {
        return SelectedEntry{entryId, i, j};
      }
    }
  }
  return std::nullopt;
}

void ToolbarsCustomizationModule::updateButtonStates()
{
  const auto sel = selectedEntry();
  if (!sel)
  {
    m_moveUpButton->setEnabled(false);
    m_moveDownButton->setEnabled(false);
    m_movePrevIslandButton->setEnabled(false);
    m_moveNextIslandButton->setEnabled(false);
    m_splitNewIslandButton->setEnabled(false);
    return;
  }

  const auto& island = m_layout.islands[sel->islandIndex];
  m_moveUpButton->setEnabled(sel->entryIndex > 0u);
  m_moveDownButton->setEnabled(sel->entryIndex + 1u < island.size());
  m_movePrevIslandButton->setEnabled(sel->islandIndex > 0u);
  m_moveNextIslandButton->setEnabled(sel->islandIndex + 1u < m_layout.islands.size());
  m_splitNewIslandButton->setEnabled(island.size() > 1u);
}

void ToolbarsCustomizationModule::persistLayout()
{
  auto& prefs = PreferenceManager::instance();
  const auto& committedRaw = prefs.get(Preferences::ToolSidebarLayout);
  const auto committedParsed = parseToolSidebarLayout(committedRaw);
  const auto committedReconciled =
    reconcileToolSidebarLayout(committedParsed, knownIdsWithSaved(committedParsed));
  const auto valueToStore =
    (m_layout == committedReconciled)
      ? committedRaw
      : (m_layout == defaultToolSidebarLayout() ? std::string{} : serializeToolSidebarLayout(m_layout));

  const bool prevUpdating = m_updatingControls;
  m_updatingControls = true;
  prefs.set(Preferences::ToolSidebarLayout, valueToStore);
  m_updatingControls = prevUpdating;
}

void ToolbarsCustomizationModule::onLockToggled(const bool locked)
{
  if (m_updatingControls)
  {
    return;
  }
  m_locked = locked;
  m_updatingControls = true;
  PreferenceManager::instance().set(Preferences::ToolSidebarLocked, locked);
  m_updatingControls = false;
}

void ToolbarsCustomizationModule::onMoveUp()
{
  const auto sel = selectedEntry();
  if (!sel || sel->entryIndex == 0u)
  {
    return;
  }
  m_layout = moveToolSidebarEntry(
    std::move(m_layout), sel->id, sel->islandIndex, sel->entryIndex - 1u);
  persistLayout();
  rebuildIslandTree(sel->id);
}

void ToolbarsCustomizationModule::onMoveDown()
{
  const auto sel = selectedEntry();
  if (!sel || sel->entryIndex + 1u >= m_layout.islands[sel->islandIndex].size())
  {
    return;
  }
  // moveToolSidebarEntry decrements targetIndex by 1 when moving forward in the same island.
  m_layout = moveToolSidebarEntry(
    std::move(m_layout), sel->id, sel->islandIndex, sel->entryIndex + 2u);
  persistLayout();
  rebuildIslandTree(sel->id);
}

void ToolbarsCustomizationModule::onMovePrevIsland()
{
  const auto sel = selectedEntry();
  if (!sel || sel->islandIndex == 0u)
  {
    return;
  }
  const size_t destIsland = sel->islandIndex - 1u;
  const size_t destIndex = m_layout.islands[destIsland].size();
  m_layout = moveToolSidebarEntry(std::move(m_layout), sel->id, destIsland, destIndex);
  persistLayout();
  rebuildIslandTree(sel->id);
}

void ToolbarsCustomizationModule::onMoveNextIsland()
{
  const auto sel = selectedEntry();
  if (!sel || sel->islandIndex + 1u >= m_layout.islands.size())
  {
    return;
  }
  const size_t destIsland = sel->islandIndex + 1u;
  m_layout = moveToolSidebarEntry(std::move(m_layout), sel->id, destIsland, 0u);
  persistLayout();
  rebuildIslandTree(sel->id);
}

void ToolbarsCustomizationModule::onSplitNewIsland()
{
  const auto sel = selectedEntry();
  if (!sel || m_layout.islands[sel->islandIndex].size() <= 1u)
  {
    return;
  }
  m_layout =
    moveToolSidebarEntryToNewIsland(std::move(m_layout), sel->id, sel->islandIndex + 1u);
  persistLayout();
  rebuildIslandTree(sel->id);
}

void ToolbarsCustomizationModule::onResetIslands()
{
  m_layout = defaultToolSidebarLayout();
  persistLayout();
  rebuildIslandTree();
}

void ToolbarsCustomizationModule::onIslandItemChanged(
  QTreeWidgetItem* item, const int column)
{
  if (m_updatingControls || !item || !item->parent() || column != 0)
  {
    return;
  }
  const QString entryId = item->data(0, EntryIdRole).toString();
  if (entryId.isEmpty())
  {
    return;
  }
  const bool hidden = (item->checkState(0) != Qt::Checked);
  m_layout = setToolSidebarEntryHidden(std::move(m_layout), entryId, hidden);
  persistLayout();
}

void ToolbarsCustomizationModule::rebuildTopToolbarList(const QString& selectEntryId)
{
  if (!m_topToolbarList)
  {
    return;
  }
  const QSignalBlocker blocker{m_topToolbarList};
  m_topToolbarList->clear();

  const auto metaById = topToolbarCatalogMap();
  int selectRow = -1;

  for (size_t i = 0u; i < m_topToolbarLayout.order.size(); ++i)
  {
    const auto& entryId = m_topToolbarLayout.order[i];
    QString label = entryId;
    QIcon icon;
    if (const auto it = metaById.find(entryId); it != metaById.end())
    {
      label = it->second.label;
      if (!it->second.iconFile.isEmpty())
      {
        icon = loadSVGIcon(pathFromQString(it->second.iconFile));
      }
    }
    auto* item = new QListWidgetItem{icon, label, m_topToolbarList};
    item->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsUserCheckable);
    item->setCheckState(
      isTopToolbarEntryHidden(m_topToolbarLayout, entryId) ? Qt::Unchecked : Qt::Checked);
    item->setData(EntryIdRole, entryId);
    if (!selectEntryId.isEmpty() && entryId == selectEntryId)
    {
      selectRow = static_cast<int>(i);
    }
  }

  if (selectRow >= 0)
  {
    m_topToolbarList->setCurrentRow(selectRow);
  }
  updateTopToolbarButtonStates();
}

QString ToolbarsCustomizationModule::selectedTopToolbarEntryId() const
{
  const auto* item = m_topToolbarList ? m_topToolbarList->currentItem() : nullptr;
  return item ? item->data(EntryIdRole).toString() : QString{};
}

void ToolbarsCustomizationModule::updateTopToolbarButtonStates()
{
  const int row = m_topToolbarList ? m_topToolbarList->currentRow() : -1;
  const int count = m_topToolbarList ? m_topToolbarList->count() : 0;
  m_topToolbarMoveUpButton->setEnabled(row > 0);
  m_topToolbarMoveDownButton->setEnabled(row >= 0 && row + 1 < count);
}

void ToolbarsCustomizationModule::persistTopToolbarLayout()
{
  auto& prefs = PreferenceManager::instance();
  const auto& committedRaw = prefs.get(Preferences::TopToolbarLayout);
  const auto committedParsed = parseTopToolbarLayout(committedRaw);
  const auto valueToStore =
    (m_topToolbarLayout == committedParsed)
      ? committedRaw
      : (m_topToolbarLayout == defaultTopToolbarLayout()
           ? std::string{}
           : serializeTopToolbarLayout(m_topToolbarLayout));

  const bool prevUpdating = m_updatingControls;
  m_updatingControls = true;
  prefs.set(Preferences::TopToolbarLayout, valueToStore);
  m_updatingControls = prevUpdating;
}

void ToolbarsCustomizationModule::onTopToolbarItemChanged(QListWidgetItem* item)
{
  if (m_updatingControls || !item)
  {
    return;
  }
  const QString entryId = item->data(EntryIdRole).toString();
  if (entryId.isEmpty())
  {
    return;
  }
  const bool hidden = (item->checkState() != Qt::Checked);
  m_topToolbarLayout =
    setTopToolbarEntryHidden(std::move(m_topToolbarLayout), entryId, hidden);
  persistTopToolbarLayout();
}

void ToolbarsCustomizationModule::onTopToolbarMoveUp()
{
  const int row = m_topToolbarList ? m_topToolbarList->currentRow() : -1;
  const QString id = selectedTopToolbarEntryId();
  if (row <= 0 || id.isEmpty())
  {
    return;
  }
  m_topToolbarLayout =
    moveTopToolbarEntry(std::move(m_topToolbarLayout), id, static_cast<size_t>(row - 1));
  persistTopToolbarLayout();
  rebuildTopToolbarList(id);
}

void ToolbarsCustomizationModule::onTopToolbarMoveDown()
{
  const int row = m_topToolbarList ? m_topToolbarList->currentRow() : -1;
  const int count = m_topToolbarList ? m_topToolbarList->count() : 0;
  const QString id = selectedTopToolbarEntryId();
  if (row < 0 || row + 1 >= count || id.isEmpty())
  {
    return;
  }
  m_topToolbarLayout =
    moveTopToolbarEntry(std::move(m_topToolbarLayout), id, static_cast<size_t>(row + 1));
  persistTopToolbarLayout();
  rebuildTopToolbarList(id);
}

void ToolbarsCustomizationModule::onTopToolbarReset()
{
  m_topToolbarLayout = defaultTopToolbarLayout();
  persistTopToolbarLayout();
  rebuildTopToolbarList();
}

} // namespace tb::ui
