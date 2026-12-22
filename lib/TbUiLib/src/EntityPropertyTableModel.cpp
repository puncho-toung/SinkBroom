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
#include <QComboBox>
#include <QEvent>
#include <QFont>
#include <QPalette>
#include <QPointer>

#include "ui/EntityPropertyTableModel.h"

#include <array>
#include <utility>

namespace tb::ui
{
namespace
{

constexpr std::array<mdl::BlueprintValueType, 11> EditableValueTypes = {
  mdl::BlueprintValueType::String,
  mdl::BlueprintValueType::Integer,
  mdl::BlueprintValueType::Float,
  mdl::BlueprintValueType::Boolean,
  mdl::BlueprintValueType::Choices,
  mdl::BlueprintValueType::Flags,
  mdl::BlueprintValueType::TargetSource,
  mdl::BlueprintValueType::TargetDestination,
  mdl::BlueprintValueType::Color1,
  mdl::BlueprintValueType::Color255,
  mdl::BlueprintValueType::Origin,
};

QString typeDisplayString(const EntityPropertyRow& row)
{
  if (row.origin == EntityPropertyRow::Origin::DefOnly)
  {
    return QStringLiteral("def-only");
  }
  if (row.type == mdl::BlueprintValueType::Raw && !row.rawType.empty())
  {
    return QString::fromStdString(row.rawType);
  }
  const auto sv = mdl::blueprintValueTypeToString(row.type);
  return QString::fromUtf8(sv.data(), static_cast<qsizetype>(sv.size()));
}

} // namespace

EntityPropertyTableModel::EntityPropertyTableModel(QObject* parent)
  : QAbstractTableModel{parent}
{
}

void EntityPropertyTableModel::setRows(std::vector<EntityPropertyRow> rows)
{
  if (rows == m_rows)
  {
    return;
  }

  // If row count and key/origin structure match, update in place without resetting the
  // model so active cell editors stay undisturbed during live regeneration.
  const auto sameStructure =
    rows.size() == m_rows.size()
    && std::ranges::equal(rows, m_rows, [](const auto& a, const auto& b) {
         return a.origin == b.origin && a.key == b.key;
       });

  if (sameStructure)
  {
    m_rows = std::move(rows);
    if (!m_rows.empty())
    {
      emit dataChanged(
        index(0, 0), index(static_cast<int>(m_rows.size()) - 1, ColumnCount - 1));
    }
    return;
  }

  beginResetModel();
  m_rows = std::move(rows);
  endResetModel();
}

const EntityPropertyRow* EntityPropertyTableModel::rowAt(const int row) const
{
  if (row < 0 || static_cast<size_t>(row) >= m_rows.size())
  {
    return nullptr;
  }
  return &m_rows[static_cast<size_t>(row)];
}

const std::vector<EntityPropertyRow>& EntityPropertyTableModel::rows() const
{
  return m_rows;
}

int EntityPropertyTableModel::rowCount(const QModelIndex& parent) const
{
  return parent.isValid() ? 0 : static_cast<int>(m_rows.size());
}

int EntityPropertyTableModel::columnCount(const QModelIndex& parent) const
{
  return parent.isValid() ? 0 : ColumnCount;
}

QVariant EntityPropertyTableModel::data(const QModelIndex& index, const int role) const
{
  const auto* row = rowAt(index.row());
  if (!row)
  {
    return {};
  }

  if (role == Qt::DisplayRole || role == Qt::EditRole)
  {
    switch (index.column())
    {
    case ColumnKey:
      return QString::fromStdString(row->key);
    case ColumnType:
      return typeDisplayString(*row);
    case ColumnDefault:
      return QString::fromStdString(row->defaultValue);
    case ColumnDescription:
      return QString::fromStdString(row->description);
    case ColumnSource:
      return QString::fromStdString(row->sourceLabel);
    default:
      return {};
    }
  }

  if (role == Qt::ToolTipRole)
  {
    if (!row->description.empty())
    {
      return QString::fromStdString(row->description);
    }
    return QString::fromStdString(row->key);
  }

  if (role == Qt::ForegroundRole && row->origin == EntityPropertyRow::Origin::Inherited)
  {
    return QApplication::palette().color(QPalette::Disabled, QPalette::Text);
  }

  if (role == Qt::FontRole && row->origin == EntityPropertyRow::Origin::Inherited)
  {
    auto f = QApplication::font();
    f.setItalic(true);
    return f;
  }

  return {};
}

QVariant EntityPropertyTableModel::headerData(
  const int section, const Qt::Orientation orientation, const int role) const
{
  if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
  {
    return {};
  }
  switch (section)
  {
  case ColumnKey:
    return tr("Key");
  case ColumnType:
    return tr("Type");
  case ColumnDefault:
    return tr("Default");
  case ColumnDescription:
    return tr("Description");
  case ColumnSource:
    return tr("Source");
  default:
    return {};
  }
}

Qt::ItemFlags EntityPropertyTableModel::flags(const QModelIndex& index) const
{
  const auto* row = rowAt(index.row());
  if (!row)
  {
    return Qt::NoItemFlags;
  }

  auto f = Qt::ItemFlags{Qt::ItemIsEnabled | Qt::ItemIsSelectable};
  if (row->origin == EntityPropertyRow::Origin::Inherited)
  {
    return f;
  }

  if (row->origin == EntityPropertyRow::Origin::DefOnly)
  {
    if (index.column() == ColumnKey || index.column() == ColumnDefault)
    {
      f |= Qt::ItemIsEditable;
    }
    return f;
  }

  if (index.column() != ColumnSource)
  {
    f |= Qt::ItemIsEditable;
  }
  return f;
}

bool EntityPropertyTableModel::setData(
  const QModelIndex& index, const QVariant& value, const int role)
{
  if (role != Qt::EditRole || !index.isValid())
  {
    return false;
  }
  const auto* row = rowAt(index.row());
  if (!row || row->origin == EntityPropertyRow::Origin::Inherited)
  {
    return false;
  }
  emit rowEdited(index.row(), index.column(), value.toString());
  return true;
}

EntityPropertyDelegate::EntityPropertyDelegate(
  const EntityPropertyTableModel* model, QObject* parent)
  : QStyledItemDelegate{parent}
  , m_model{model}
{
}

void EntityPropertyDelegate::setAssetIndex(
  std::shared_ptr<const mdl::EntityAssetIndex> index)
{
  m_assetIndex = std::move(index);
  m_pickerCache.clear();
}

void EntityPropertyDelegate::setIndexing(const bool indexing)
{
  m_indexing = indexing;
}

QWidget* EntityPropertyDelegate::createEditor(
  QWidget* parent, const QStyleOptionViewItem& option, const QModelIndex& index) const
{
  const auto* row = m_model ? m_model->rowAt(index.row()) : nullptr;
  if (!row)
  {
    return QStyledItemDelegate::createEditor(parent, option, index);
  }

  if (
    index.column() == EntityPropertyTableModel::ColumnType
    && row->origin == EntityPropertyRow::Origin::OwnProperty)
  {
    auto* combo = new QComboBox{parent};
    for (const auto t : EditableValueTypes)
    {
      const auto sv = mdl::blueprintValueTypeToString(t);
      combo->addItem(QString::fromUtf8(sv.data(), static_cast<qsizetype>(sv.size())));
    }
    return combo;
  }

  if (index.column() == EntityPropertyTableModel::ColumnDefault)
  {
    const auto assetKind = mdl::assetKindForKey(row->key);
    if (assetKind != mdl::EntityAssetKind::None)
    {
      auto* picker = new SearchablePickerCombo{parent};
      picker->setItems(itemsForAssetKind(assetKind));
      picker->setBusy(m_indexing, tr("Indexing game assets..."));
      auto committed = std::make_shared<bool>(false);
      auto safePicker = QPointer<SearchablePickerCombo>{picker};
      connect(
        picker,
        &SearchablePickerCombo::valueCommitted,
        this,
        [this, safePicker, committed](const QString&) {
          if (*committed || !safePicker)
          {
            return;
          }
          *committed = true;
          auto* self = const_cast<EntityPropertyDelegate*>(this);
          emit self->commitData(safePicker.data());
          emit self->closeEditor(safePicker.data());
        });
      return picker;
    }
  }

  return QStyledItemDelegate::createEditor(parent, option, index);
}

void EntityPropertyDelegate::setEditorData(
  QWidget* editor, const QModelIndex& index) const
{
  if (auto* combo = qobject_cast<QComboBox*>(editor))
  {
    const auto text = index.data(Qt::EditRole).toString();
    const auto found = combo->findText(text, Qt::MatchFixedString);
    combo->setCurrentIndex(found >= 0 ? found : 0);
    return;
  }
  if (auto* picker = qobject_cast<SearchablePickerCombo*>(editor))
  {
    picker->setText(index.data(Qt::EditRole).toString());
    return;
  }
  QStyledItemDelegate::setEditorData(editor, index);
}

void EntityPropertyDelegate::setModelData(
  QWidget* editor, QAbstractItemModel* model, const QModelIndex& index) const
{
  if (auto* combo = qobject_cast<QComboBox*>(editor))
  {
    model->setData(index, combo->currentText(), Qt::EditRole);
    return;
  }
  if (auto* picker = qobject_cast<SearchablePickerCombo*>(editor))
  {
    model->setData(index, picker->text(), Qt::EditRole);
    return;
  }
  QStyledItemDelegate::setModelData(editor, model, index);
}

bool EntityPropertyDelegate::eventFilter(QObject* object, QEvent* event)
{
  if (event && event->type() == QEvent::FocusOut)
  {
    if (const auto* picker = qobject_cast<SearchablePickerCombo*>(object))
    {
      if (picker->isPopupOpen())
      {
        return false;
      }
    }
    if (const auto* widget = qobject_cast<QWidget*>(object))
    {
      if (const auto* picker = qobject_cast<SearchablePickerCombo*>(widget->parentWidget());
          picker && picker->isPopupOpen())
      {
        return false;
      }
    }
  }
  return QStyledItemDelegate::eventFilter(object, event);
}

std::shared_ptr<const std::vector<PickerItem>> EntityPropertyDelegate::itemsForAssetKind(
  const mdl::EntityAssetKind kind) const
{
  auto& cache = const_cast<EntityPropertyDelegate*>(this)->m_pickerCache;
  if (const auto it = cache.find(kind); it != cache.end())
  {
    return it->second;
  }

  auto items = std::make_shared<std::vector<PickerItem>>();
  if (m_assetIndex)
  {
    const auto& entries = m_assetIndex->entries(kind);
    items->reserve(entries.size());
    for (const auto& entry : entries)
    {
      items->push_back(PickerItem{
        .value = QString::fromStdString(entry.name),
        .detail = QString::fromStdString(entry.detail.empty() ? entry.source : entry.detail),
        .section = {},
        .searchKey = QString::fromStdString(entry.name + " " + entry.detail + " " + entry.source),
        .enabled = true,
      });
    }
  }

  cache.emplace(kind, items);
  return items;
}

} // namespace tb::ui
