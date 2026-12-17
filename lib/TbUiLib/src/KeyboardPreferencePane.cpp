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

#include "ui/KeyboardPreferencePane.h"

#include <QBoxLayout>
#include <QHeaderView>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QMetaType>
#include <QSortFilterProxyModel>
#include <QTabBar>
#include <QTableView>
#include <QTimer>
#include <QtGlobal>

#include "base/PreferenceManager.h"
#include "prefs/Preferences.h"
#include "ui/ActionManager.h"
#include "ui/AppController.h"
#include "ui/KeyboardShortcutItemDelegate.h"
#include "ui/KeyboardShortcutModel.h"
#include "ui/KeyboardShortcutUtils.h"
#include "ui/MapDocument.h"
#include "ui/QStyleUtils.h"
#include "ui/SearchBox.h"
#include "ui/ViewConstants.h"

namespace tb::ui
{

class KeyboardShortcutFilterProxyModel : public QSortFilterProxyModel
{
private:
  ShortcutCategory m_category = ShortcutCategory::All;
  QString m_searchText;

public:
  explicit KeyboardShortcutFilterProxyModel(QObject* parent = nullptr)
    : QSortFilterProxyModel{parent}
  {
  }

  void setCategory(const ShortcutCategory category)
  {
    if (m_category == category)
    {
      return;
    }
#if QT_VERSION >= QT_VERSION_CHECK(6, 10, 0)
    beginFilterChange();
    m_category = category;
    endFilterChange(QSortFilterProxyModel::Direction::Rows);
#else
    m_category = category;
    invalidateFilter();
#endif
  }

  void setSearchText(const QString& text)
  {
    if (m_searchText == text)
    {
      return;
    }
#if QT_VERSION >= QT_VERSION_CHECK(6, 10, 0)
    beginFilterChange();
    m_searchText = text;
    endFilterChange(QSortFilterProxyModel::Direction::Rows);
#else
    m_searchText = text;
    invalidateFilter();
#endif
  }

protected:
  bool filterAcceptsRow(
    const int sourceRow, const QModelIndex& sourceParent) const override
  {
    const auto* model = sourceModel();
    if (!model)
    {
      return true;
    }

    const auto idx0 = model->index(sourceRow, 0, sourceParent);
    if (m_category != ShortcutCategory::All)
    {
      const auto rowCategory = static_cast<ShortcutCategory>(
        model->data(idx0, KeyboardShortcutModel::CategoryRole).toInt());
      if (rowCategory != m_category)
      {
        return false;
      }
    }

    if (m_searchText.isEmpty())
    {
      return true;
    }

    for (const int col : {0, 2, 3})
    {
      const auto val =
        model->data(model->index(sourceRow, col, sourceParent), Qt::DisplayRole);
      if (val.metaType() == QMetaType::fromType<QKeySequence>())
      {
        const auto seq = val.value<QKeySequence>();
        if (
          seq.toString(QKeySequence::NativeText).contains(m_searchText, Qt::CaseInsensitive)
          || seq.toString(QKeySequence::PortableText)
               .contains(m_searchText, Qt::CaseInsensitive))
        {
          return true;
        }
      }
      else if (val.toString().contains(m_searchText, Qt::CaseInsensitive))
      {
        return true;
      }
    }

    return false;
  }
};

KeyboardPreferencePane::KeyboardPreferencePane(
  AppController& appController, MapDocument* document, QWidget* parent)
  : PreferencePane{parent}
  , m_appController{appController}
  , m_categoryTabs{new QTabBar{this}}
  , m_table{new QTableView{this}}
  , m_model{new KeyboardShortcutModel{m_appController.actionManager(), document, this}}
  , m_proxy{new KeyboardShortcutFilterProxyModel{this}}
{
  m_categoryTabs->setObjectName(QStringLiteral("KeyboardPreferencePane_categoryTabs"));
  m_categoryTabs->setExpanding(false);
  m_categoryTabs->setDrawBase(true);
  m_categoryTabs->setUsesScrollButtons(true);
  for (const auto category : allShortcutCategories())
  {
    auto escapedLabel = shortcutCategoryLabel(category);
    escapedLabel.replace(QLatin1Char('&'), QStringLiteral("&&"));
    const int tabIndex = m_categoryTabs->addTab(escapedLabel);
    m_categoryTabs->setTabData(tabIndex, static_cast<int>(category));
  }

  m_proxy->setSourceModel(m_model);
  m_proxy->setFilterCaseSensitivity(Qt::CaseInsensitive);
  m_proxy->setSortRole(KeyboardShortcutModel::ConflictRole);
  m_proxy->sort(0); // Sort rows with conflicts to the top

  m_table->setModel(m_proxy);

  // Keep the current row in view when sorting moves it, e.g. when editing a shortcut
  // introduces or resolves a conflict.
  connect(m_proxy, &QAbstractItemModel::layoutChanged, this, [&] {
    if (const auto currentIndex = m_table->currentIndex(); currentIndex.isValid())
    {
      m_table->scrollTo(currentIndex);
    }
  });

  m_table->setHorizontalHeader(new QHeaderView(Qt::Horizontal));
  m_table->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeMode::Fixed);
  m_table->horizontalHeader()->setSectionResizeMode(3, QHeaderView::ResizeMode::Fixed);
  m_table->horizontalHeader()->resizeSection(2, 100);
  m_table->horizontalHeader()->resizeSection(3, 100);
  m_table->horizontalHeader()->setSectionResizeMode(
    0, QHeaderView::ResizeMode::ResizeToContents);
  m_table->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeMode::Stretch);

  // Tighter than default vertical row height, without the overhead of autoresizing
  m_table->verticalHeader()->setDefaultSectionSize(
    m_table->fontMetrics().lineSpacing() + 2);

  m_table->setSelectionMode(QAbstractItemView::SelectionMode::SingleSelection);
  m_table->setSelectionBehavior(QAbstractItemView::SelectionBehavior::SelectRows);

  m_table->setEditTriggers(
    QAbstractItemView::EditTrigger::SelectedClicked
    | QAbstractItemView::EditTrigger::DoubleClicked
    | QAbstractItemView::EditTrigger::EditKeyPressed);
  m_table->setItemDelegate(new KeyboardShortcutItemDelegate{*m_model, m_table});

  auto* searchBox = createSearchBox();
  searchBox->setObjectName(QStringLiteral("KeyboardPreferencePane_searchBox"));
  setSmallStyle(searchBox);

  auto* infoLabel = new QLabel{
    tr("Double-click an item to begin editing it. Click anywhere else to end editing.")};
  setInfoStyle(infoLabel);

  auto* infoAndSearchLayout = new QHBoxLayout{};
  infoAndSearchLayout->setContentsMargins(
    LayoutConstants::WideHMargin,
    LayoutConstants::MediumVMargin,
    LayoutConstants::MediumHMargin,
    LayoutConstants::MediumVMargin);
  infoAndSearchLayout->setSpacing(LayoutConstants::WideHMargin);
  infoAndSearchLayout->addWidget(infoLabel, 1);
  infoAndSearchLayout->addWidget(searchBox);

  auto* layout = new QVBoxLayout{};
  layout->setContentsMargins(0, 0, 0, 0);
  layout->setSpacing(0);
  layout->addWidget(m_categoryTabs);
  layout->addWidget(m_table, 1);
  layout->addLayout(infoAndSearchLayout);
  setLayout(layout);

  connect(searchBox, &QLineEdit::textChanged, this, [this](const QString& newText) {
    m_proxy->setSearchText(newText);
  });
  connect(m_categoryTabs, &QTabBar::currentChanged, this, [this](const int index) {
    if (index >= 0)
    {
      const auto category =
        static_cast<ShortcutCategory>(m_categoryTabs->tabData(index).toInt());
      m_proxy->setCategory(category);
    }
  });
  connect(
    m_model,
    &KeyboardShortcutModel::conflictsChanged,
    this,
    &KeyboardPreferencePane::updateCategoryTabTitles);

  updateCategoryTabTitles();
}

QSortFilterProxyModel* KeyboardPreferencePane::proxyModel() const
{
  return m_proxy;
}

void KeyboardPreferencePane::updateCategoryTabTitles()
{
  for (int i = 0; i < m_categoryTabs->count(); ++i)
  {
    const auto category =
      static_cast<ShortcutCategory>(m_categoryTabs->tabData(i).toInt());
    auto baseLabel = shortcutCategoryLabel(category);
    baseLabel.replace(QLatin1Char('&'), QStringLiteral("&&"));
    const auto conflicts = m_model->conflictCountForCategory(category);
    const auto newText =
      conflicts > 0u ? QStringLiteral("%1 (%2)").arg(baseLabel).arg(conflicts) : baseLabel;
    if (m_categoryTabs->tabText(i) != newText)
    {
      m_categoryTabs->setTabText(i, newText);
    }
  }
}

bool KeyboardPreferencePane::canResetToDefaults()
{
  return true;
}

void KeyboardPreferencePane::doResetToDefaults()
{
  auto& prefs = PreferenceManager::instance();
  for (auto* preference : Preferences::keyPreferences())
  {
    prefs.resetToDefault(*preference);
  }

  m_appController.actionManager().resetAllKeySequences();
  m_model->reset();
  updateCategoryTabTitles();
}

void KeyboardPreferencePane::updateControls()
{
  updateCategoryTabTitles();
  m_table->update();
}

bool KeyboardPreferencePane::validate()
{
  return true;
}

} // namespace tb::ui
