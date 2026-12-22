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

#include <QApplication>
#include <QFont>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QHideEvent>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListView>
#include <QPalette>
#include <QPushButton>
#include <QRegularExpression>
#include <QScreen>
#include <QSignalBlocker>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>

#include "ui/SearchablePicker.h"
#include "ui/ViewConstants.h"

#include <algorithm>
#include <utility>

namespace tb::ui
{
namespace
{

QString effectiveSearchText(const PickerItem& item)
{
  if (!item.searchKey.isEmpty())
  {
    return item.searchKey;
  }
  auto combined = item.value;
  if (!item.detail.isEmpty())
  {
    combined += QLatin1Char{' '} + item.detail;
  }
  if (!item.section.isEmpty())
  {
    combined += QLatin1Char{' '} + item.section;
  }
  return combined;
}

QStringView basenameOf(const QString& value)
{
  const auto slashPos =
    std::max(value.lastIndexOf(QLatin1Char{'/'}), value.lastIndexOf(QLatin1Char{'\\'}));
  return slashPos >= 0 ? QStringView{value}.sliced(slashPos + 1) : QStringView{value};
}

} // namespace

std::vector<int> filterPickerItems(
  const std::vector<PickerItem>& items, const QString& query)
{
  const auto trimmed = query.trimmed();
  if (trimmed.isEmpty())
  {
    auto all = std::vector<int>(items.size());
    for (size_t i = 0; i < items.size(); ++i)
    {
      all[i] = static_cast<int>(i);
    }
    return all;
  }

  static const auto whitespaceRe = QRegularExpression{QStringLiteral("\\s+")};
  const auto tokens = trimmed.split(whitespaceRe, Qt::SkipEmptyParts);
  const auto firstToken = tokens.front();

  struct ScoredMatch
  {
    int index = 0;
    int basenamePrefixRank = 1;
    int matchPos = 0;
    qsizetype valueLen = 0;
  };

  auto matches = std::vector<ScoredMatch>{};
  matches.reserve(items.size());

  for (size_t i = 0; i < items.size(); ++i)
  {
    const auto& item = items[i];
    QString fallbackHaystack;
    const QString& haystack =
      !item.searchKey.isEmpty() ? item.searchKey : (fallbackHaystack = effectiveSearchText(item));
    bool allMatched = true;
    int earliestPos = static_cast<int>(haystack.size());

    for (const auto& token : tokens)
    {
      const auto pos = haystack.indexOf(token, 0, Qt::CaseInsensitive);
      if (pos < 0)
      {
        allMatched = false;
        break;
      }
      earliestPos = std::min(earliestPos, static_cast<int>(pos));
    }

    if (!allMatched)
    {
      continue;
    }

    const auto base = basenameOf(item.value);
    const auto isBasePrefix = base.startsWith(firstToken, Qt::CaseInsensitive);
    const auto valuePos = item.value.indexOf(firstToken, 0, Qt::CaseInsensitive);

    matches.push_back(ScoredMatch{
      .index = static_cast<int>(i),
      .basenamePrefixRank = isBasePrefix ? 0 : 1,
      .matchPos = valuePos >= 0 ? static_cast<int>(valuePos) : earliestPos + 1000,
      .valueLen = item.value.size(),
    });
  }

  std::ranges::stable_sort(matches, [](const auto& a, const auto& b) {
    if (a.basenamePrefixRank != b.basenamePrefixRank)
    {
      return a.basenamePrefixRank < b.basenamePrefixRank;
    }
    if (a.matchPos != b.matchPos)
    {
      return a.matchPos < b.matchPos;
    }
    if (a.valueLen != b.valueLen)
    {
      return a.valueLen < b.valueLen;
    }
    return a.index < b.index;
  });

  auto result = std::vector<int>{};
  result.reserve(matches.size());
  for (const auto& m : matches)
  {
    result.push_back(m.index);
  }
  return result;
}

SearchablePickerModel::SearchablePickerModel(const Mode mode, QObject* parent)
  : QAbstractListModel{parent}
  , m_mode{mode}
{
}

void SearchablePickerModel::setItems(std::shared_ptr<const std::vector<PickerItem>> items)
{
  m_items = std::move(items);
  rebuildRows();
}

void SearchablePickerModel::setFilter(const QString& query)
{
  if (m_query == query)
  {
    return;
  }
  m_query = query;
  rebuildRows();
}

void SearchablePickerModel::setCheckedValues(const QStringList& values)
{
  m_checkedValues = QSet<QString>{values.begin(), values.end()};
  if (!m_rows.empty())
  {
    emit dataChanged(
      index(0, 0), index(static_cast<int>(m_rows.size()) - 1, 0), {Qt::CheckStateRole});
  }
}

QStringList SearchablePickerModel::checkedValues() const
{
  auto list = QStringList{m_checkedValues.begin(), m_checkedValues.end()};
  list.sort(Qt::CaseInsensitive);
  return list;
}

const PickerItem* SearchablePickerModel::itemAtRow(const int row) const
{
  if (
    !m_items || row < 0 || static_cast<size_t>(row) >= m_rows.size()
    || m_rows[static_cast<size_t>(row)].isSection)
  {
    return nullptr;
  }
  const auto idx = m_rows[static_cast<size_t>(row)].itemIndex;
  if (idx < 0 || static_cast<size_t>(idx) >= m_items->size())
  {
    return nullptr;
  }
  return &(*m_items)[static_cast<size_t>(idx)];
}

bool SearchablePickerModel::isSectionRow(const int row) const
{
  return row >= 0 && static_cast<size_t>(row) < m_rows.size()
         && m_rows[static_cast<size_t>(row)].isSection;
}

int SearchablePickerModel::firstSelectableRow() const
{
  for (size_t i = 0; i < m_rows.size(); ++i)
  {
    if (!m_rows[i].isSection)
    {
      if (const auto* item = itemAtRow(static_cast<int>(i)); item && item->enabled)
      {
        return static_cast<int>(i);
      }
    }
  }
  return -1;
}

int SearchablePickerModel::nextSelectableRow(const int currentRow, const int delta) const
{
  if (m_rows.empty() || delta == 0)
  {
    return currentRow;
  }
  const auto step = delta > 0 ? 1 : -1;
  auto row = currentRow + step;
  while (row >= 0 && static_cast<size_t>(row) < m_rows.size())
  {
    if (!m_rows[static_cast<size_t>(row)].isSection)
    {
      if (const auto* item = itemAtRow(row); item && item->enabled)
      {
        return row;
      }
    }
    row += step;
  }
  return currentRow;
}

void SearchablePickerModel::toggleRow(const int row)
{
  if (m_mode != Mode::Multi)
  {
    return;
  }
  const auto* item = itemAtRow(row);
  if (!item || !item->enabled)
  {
    return;
  }
  if (m_checkedValues.contains(item->value))
  {
    m_checkedValues.remove(item->value);
  }
  else
  {
    m_checkedValues.insert(item->value);
  }
  const auto modelIdx = index(row, 0);
  emit dataChanged(modelIdx, modelIdx, {Qt::CheckStateRole});
  emit checkedValuesChanged(checkedValues());
}

int SearchablePickerModel::rowCount(const QModelIndex& parent) const
{
  return parent.isValid() ? 0 : static_cast<int>(m_rows.size());
}

QVariant SearchablePickerModel::data(const QModelIndex& index, const int role) const
{
  if (!index.isValid() || index.row() < 0 || static_cast<size_t>(index.row()) >= m_rows.size())
  {
    return {};
  }

  const auto& row = m_rows[static_cast<size_t>(index.row())];
  if (row.isSection)
  {
    if (role == Qt::DisplayRole)
    {
      return row.sectionTitle;
    }
    if (role == Qt::FontRole)
    {
      auto f = QApplication::font();
      f.setBold(true);
      return f;
    }
    if (role == Qt::ForegroundRole)
    {
      return QApplication::palette().color(QPalette::Disabled, QPalette::Text);
    }
    return {};
  }

  const auto* item = itemAtRow(index.row());
  if (!item)
  {
    return {};
  }

  if (role == Qt::DisplayRole)
  {
    return item->detail.isEmpty() ? item->value
                                  : QStringLiteral("%1  —  %2").arg(item->value, item->detail);
  }
  if (role == Qt::ToolTipRole)
  {
    return item->detail.isEmpty() ? item->value
                                  : QStringLiteral("%1\n%2").arg(item->value, item->detail);
  }
  if (role == Qt::UserRole)
  {
    return item->value;
  }
  if (role == Qt::CheckStateRole && m_mode == Mode::Multi)
  {
    return m_checkedValues.contains(item->value) ? Qt::Checked : Qt::Unchecked;
  }
  return {};
}

bool SearchablePickerModel::setData(
  const QModelIndex& index, const QVariant& value, const int role)
{
  if (m_mode != Mode::Multi || role != Qt::CheckStateRole || !index.isValid())
  {
    return false;
  }
  const auto* item = itemAtRow(index.row());
  if (!item || !item->enabled)
  {
    return false;
  }
  const auto checked = value.toInt() == Qt::Checked;
  if (checked)
  {
    m_checkedValues.insert(item->value);
  }
  else
  {
    m_checkedValues.remove(item->value);
  }
  emit dataChanged(index, index, {Qt::CheckStateRole});
  emit checkedValuesChanged(checkedValues());
  return true;
}

Qt::ItemFlags SearchablePickerModel::flags(const QModelIndex& index) const
{
  if (!index.isValid() || index.row() < 0 || static_cast<size_t>(index.row()) >= m_rows.size())
  {
    return Qt::NoItemFlags;
  }
  if (m_rows[static_cast<size_t>(index.row())].isSection)
  {
    return Qt::NoItemFlags;
  }
  const auto* item = itemAtRow(index.row());
  if (!item || !item->enabled)
  {
    return Qt::ItemIsSelectable;
  }
  auto f = Qt::ItemFlags{Qt::ItemIsEnabled | Qt::ItemIsSelectable};
  if (m_mode == Mode::Multi)
  {
    f |= Qt::ItemIsUserCheckable;
  }
  return f;
}

void SearchablePickerModel::rebuildRows()
{
  beginResetModel();
  m_rows.clear();

  if (m_items && !m_items->empty())
  {
    const auto matchedIndices = filterPickerItems(*m_items, m_query);
    const auto useSections =
      m_query.trimmed().isEmpty()
      && std::ranges::any_of(
        *m_items, [](const auto& item) { return !item.section.isEmpty(); });

    QString lastSection;
    for (const int idx : matchedIndices)
    {
      const auto& item = (*m_items)[static_cast<size_t>(idx)];
      if (useSections && !item.section.isEmpty() && item.section != lastSection)
      {
        lastSection = item.section;
        m_rows.push_back(DisplayRow{.isSection = true, .sectionTitle = lastSection, .itemIndex = -1});
      }
      m_rows.push_back(DisplayRow{.isSection = false, .sectionTitle = {}, .itemIndex = idx});
    }
  }

  endResetModel();
}

SearchablePickerPopup::SearchablePickerPopup(const Mode mode, QWidget* parent)
  : QFrame{parent, Qt::Popup | Qt::FramelessWindowHint}
  , m_mode{mode}
  , m_model{new SearchablePickerModel{mode, this}}
  , m_debounceTimer{new QTimer{this}}
{
  setFrameShape(QFrame::StyledPanel);
  setFrameShadow(QFrame::Raised);

  m_searchEdit = new QLineEdit{this};
  m_searchEdit->setObjectName("SearchablePickerPopup_Search");
  m_searchEdit->setPlaceholderText(tr("Filter..."));
  m_searchEdit->setClearButtonEnabled(true);
  m_searchEdit->installEventFilter(this);

  m_statusLabel = new QLabel{this};
  m_statusLabel->setWordWrap(true);
  m_statusLabel->setAlignment(Qt::AlignCenter);
  m_statusLabel->setVisible(false);

  m_listView = new QListView{this};
  m_listView->setObjectName("SearchablePickerPopup_List");
  m_listView->setModel(m_model);
  m_listView->setUniformItemSizes(true);
  m_listView->setSelectionMode(QAbstractItemView::SingleSelection);
  m_listView->setEditTriggers(QAbstractItemView::NoEditTriggers);
  m_listView->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
  m_listView->setMinimumHeight(180);

  m_debounceTimer->setSingleShot(true);
  m_debounceTimer->setInterval(30);
  connect(m_debounceTimer, &QTimer::timeout, this, &SearchablePickerPopup::applyFilterNow);
  connect(m_searchEdit, &QLineEdit::textChanged, this, [this]() {
    m_debounceTimer->start();
  });

  connect(m_listView, &QListView::clicked, this, [this](const QModelIndex& idx) {
    if (m_mode == Mode::Single)
    {
      activateIndex(idx);
    }
  });
  connect(m_listView, &QListView::activated, this, &SearchablePickerPopup::activateIndex);
  connect(
    m_model,
    &SearchablePickerModel::checkedValuesChanged,
    this,
    &SearchablePickerPopup::checkedValuesChanged);

  auto* layout = new QVBoxLayout{this};
  layout->setContentsMargins(
    LayoutConstants::NarrowHMargin,
    LayoutConstants::NarrowVMargin,
    LayoutConstants::NarrowHMargin,
    LayoutConstants::NarrowVMargin);
  layout->setSpacing(LayoutConstants::NarrowVMargin);
  layout->addWidget(m_searchEdit);
  layout->addWidget(m_statusLabel);
  layout->addWidget(m_listView, 1);

  if (m_mode == Mode::Multi)
  {
    m_clearButton = new QPushButton{tr("Clear"), this};
    m_clearButton->setMinimumWidth(0);
    m_doneButton = new QPushButton{tr("Done"), this};
    m_doneButton->setMinimumWidth(0);

    connect(m_clearButton, &QPushButton::clicked, this, [this]() {
      m_model->setCheckedValues({});
      emit checkedValuesChanged({});
    });
    connect(m_doneButton, &QPushButton::clicked, this, &QWidget::hide);

    auto* buttonRow = new QHBoxLayout{};
    buttonRow->setContentsMargins(0, 0, 0, 0);
    buttonRow->setSpacing(LayoutConstants::NarrowHMargin);
    buttonRow->addWidget(m_clearButton);
    buttonRow->addStretch(1);
    buttonRow->addWidget(m_doneButton);
    layout->addLayout(buttonRow);
  }
}

void SearchablePickerPopup::setItems(std::shared_ptr<const std::vector<PickerItem>> items)
{
  m_model->setItems(std::move(items));
  if (const auto firstRow = m_model->firstSelectableRow(); firstRow >= 0)
  {
    m_listView->setCurrentIndex(m_model->index(firstRow, 0));
  }
  updateStatusLabel();
}

void SearchablePickerPopup::setBusy(const bool busy, const QString& placeholder)
{
  m_busy = busy;
  m_busyPlaceholder = placeholder;
  updateStatusLabel();
}

void SearchablePickerPopup::setCheckedValues(const QStringList& values)
{
  m_model->setCheckedValues(values);
}

QStringList SearchablePickerPopup::checkedValues() const
{
  return m_model->checkedValues();
}

void SearchablePickerPopup::setSearchText(const QString& text)
{
  {
    const auto blocker = QSignalBlocker{m_searchEdit};
    m_searchEdit->setText(text);
  }
  applyFilterNow();
}

void SearchablePickerPopup::popupBelow(QWidget* anchor, const int minWidth)
{
  if (!anchor)
  {
    return;
  }

  const auto popupW = std::max(minWidth, anchor->width());
  const auto popupH = m_mode == Mode::Multi ? 320 : 260;
  resize(popupW, popupH);

  auto pos = anchor->mapToGlobal(QPoint{0, anchor->height()});
  if (const auto* screen = QGuiApplication::screenAt(pos))
  {
    const auto avail = screen->availableGeometry();
    if (pos.y() + popupH > avail.bottom())
    {
      pos.setY(std::max(avail.top(), anchor->mapToGlobal(QPoint{0, 0}).y() - popupH));
    }
    if (pos.x() + popupW > avail.right())
    {
      pos.setX(std::max(avail.left(), avail.right() - popupW));
    }
  }

  move(pos);
  show();
  raise();
  m_searchEdit->setFocus(Qt::PopupFocusReason);
  m_searchEdit->selectAll();
}

QLineEdit* SearchablePickerPopup::searchEdit() const
{
  return m_searchEdit;
}

QListView* SearchablePickerPopup::listView() const
{
  return m_listView;
}

SearchablePickerModel* SearchablePickerPopup::model() const
{
  return m_model;
}

bool SearchablePickerPopup::eventFilter(QObject* watched, QEvent* event)
{
  if (watched == m_searchEdit && event && event->type() == QEvent::KeyPress)
  {
    const auto* keyEvent = static_cast<QKeyEvent*>(event);
    switch (keyEvent->key())
    {
    case Qt::Key_Down:
    case Qt::Key_Up: {
      const auto delta = keyEvent->key() == Qt::Key_Down ? 1 : -1;
      const auto current =
        m_listView->currentIndex().isValid() ? m_listView->currentIndex().row() : -1;
      const auto next =
        current < 0 ? m_model->firstSelectableRow() : m_model->nextSelectableRow(current, delta);
      if (next >= 0)
      {
        const auto nextIdx = m_model->index(next, 0);
        m_listView->setCurrentIndex(nextIdx);
        m_listView->scrollTo(nextIdx);
      }
      return true;
    }
    case Qt::Key_Return:
    case Qt::Key_Enter: {
      auto idx = m_listView->currentIndex();
      if (!idx.isValid())
      {
        if (const auto first = m_model->firstSelectableRow(); first >= 0)
        {
          idx = m_model->index(first, 0);
        }
      }
      if (idx.isValid())
      {
        activateIndex(idx);
      }
      return true;
    }
    case Qt::Key_Escape:
      hide();
      return true;
    default:
      break;
    }
  }
  return QFrame::eventFilter(watched, event);
}

void SearchablePickerPopup::hideEvent(QHideEvent* event)
{
  QFrame::hideEvent(event);
  emit popupClosed();
}

void SearchablePickerPopup::applyFilterNow()
{
  m_debounceTimer->stop();
  m_model->setFilter(m_searchEdit->text());
  if (const auto firstRow = m_model->firstSelectableRow(); firstRow >= 0)
  {
    m_listView->setCurrentIndex(m_model->index(firstRow, 0));
  }
  updateStatusLabel();
}

void SearchablePickerPopup::updateStatusLabel()
{
  if (m_busy && m_model->rowCount() == 0)
  {
    m_statusLabel->setText(
      m_busyPlaceholder.isEmpty() ? tr("Indexing assets...") : m_busyPlaceholder);
    m_statusLabel->setVisible(true);
  }
  else if (m_model->rowCount() == 0)
  {
    m_statusLabel->setText(tr("No matches"));
    m_statusLabel->setVisible(true);
  }
  else
  {
    m_statusLabel->setVisible(false);
  }
}

void SearchablePickerPopup::activateIndex(const QModelIndex& index)
{
  if (!index.isValid() || m_model->isSectionRow(index.row()))
  {
    return;
  }
  if (m_mode == Mode::Multi)
  {
    m_model->toggleRow(index.row());
    return;
  }
  if (const auto* item = m_model->itemAtRow(index.row()); item && item->enabled)
  {
    const auto chosenValue = item->value;
    setProperty("_tb_choosingItem", true);
    hide();
    setProperty("_tb_choosingItem", false);
    emit itemChosen(chosenValue);
  }
}

SearchablePickerCombo::SearchablePickerCombo(QWidget* parent)
  : QWidget{parent}
{
  m_lineEdit = new QLineEdit{this};
  m_lineEdit->installEventFilter(this);

  m_dropButton = new QToolButton{this};
  m_dropButton->setText(QString::fromUtf8("\u25BE"));
  m_dropButton->setToolTip(tr("Browse choices (F4)"));
  m_dropButton->setFixedWidth(22);
  m_dropButton->setFocusPolicy(Qt::NoFocus);

  m_popup = new SearchablePickerPopup{SearchablePickerPopup::Mode::Single, this};

  auto* layout = new QHBoxLayout{this};
  layout->setContentsMargins(0, 0, 0, 0);
  layout->setSpacing(0);
  layout->addWidget(m_lineEdit, 1);
  layout->addWidget(m_dropButton, 0);
  setFocusProxy(m_lineEdit);

  connect(m_dropButton, &QToolButton::clicked, this, &SearchablePickerCombo::openPopup);
  connect(m_lineEdit, &QLineEdit::textChanged, this, &SearchablePickerCombo::textChanged);
  connect(m_lineEdit, &QLineEdit::returnPressed, this, [this]() {
    if (!isPopupOpen())
    {
      emit valueCommitted(m_lineEdit->text());
    }
  });
  connect(m_lineEdit, &QLineEdit::editingFinished, this, [this]() {
    if (!isPopupOpen() && !m_openingPopup)
    {
      emit valueCommitted(m_lineEdit->text());
    }
  });
  connect(m_popup, &SearchablePickerPopup::itemChosen, this, [this](const QString& value) {
    m_lineEdit->setText(value);
    emit valueCommitted(value);
  });
  connect(m_popup, &SearchablePickerPopup::popupClosed, this, [this]() {
    if (m_popup->property("_tb_choosingItem").toBool())
    {
      return;
    }
    if (isVisible() && window() && window()->isActiveWindow())
    {
      m_lineEdit->setFocus();
    }
    else
    {
      emit valueCommitted(m_lineEdit->text());
    }
  });
}

QString SearchablePickerCombo::text() const
{
  return m_lineEdit->text();
}

void SearchablePickerCombo::setText(const QString& text)
{
  m_lineEdit->setText(text);
}

void SearchablePickerCombo::setPlaceholderText(const QString& text)
{
  m_lineEdit->setPlaceholderText(text);
}

void SearchablePickerCombo::setItems(std::shared_ptr<const std::vector<PickerItem>> items)
{
  m_popup->setItems(std::move(items));
}

void SearchablePickerCombo::setBusy(const bool busy, const QString& placeholder)
{
  m_popup->setBusy(busy, placeholder);
}

bool SearchablePickerCombo::isPopupOpen() const
{
  return m_popup && m_popup->isVisible();
}

void SearchablePickerCombo::openPopup()
{
  m_openingPopup = true;
  m_popup->setSearchText(QString{});
  m_popup->popupBelow(this, std::max(300, width()));
  m_openingPopup = false;
}

QLineEdit* SearchablePickerCombo::lineEdit() const
{
  return m_lineEdit;
}

SearchablePickerPopup* SearchablePickerCombo::popup() const
{
  return m_popup;
}

bool SearchablePickerCombo::eventFilter(QObject* watched, QEvent* event)
{
  if (watched == m_lineEdit && event && event->type() == QEvent::KeyPress)
  {
    const auto* keyEvent = static_cast<QKeyEvent*>(event);
    const auto isF4 = keyEvent->key() == Qt::Key_F4;
    const auto isAltDown =
      keyEvent->key() == Qt::Key_Down && keyEvent->modifiers().testFlag(Qt::AltModifier);
    const auto isCtrlSpace =
      keyEvent->key() == Qt::Key_Space && keyEvent->modifiers().testFlag(Qt::ControlModifier);
    if (isF4 || isAltDown || isCtrlSpace)
    {
      openPopup();
      return true;
    }
  }
  return QWidget::eventFilter(watched, event);
}

} // namespace tb::ui
