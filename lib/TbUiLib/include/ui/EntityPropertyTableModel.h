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

#include <QAbstractTableModel>
#include <QStyledItemDelegate>

#include "mdl/EntityAssetIndex.h"
#include "mdl/EntityBlueprint.h"
#include "ui/SearchablePicker.h"

#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace tb::ui
{

struct EntityPropertyRow
{
  enum class Origin
  {
    OwnProperty,
    DefOnly,
    Inherited,
  };

  Origin origin = Origin::OwnProperty;
  std::string key;
  mdl::BlueprintValueType type = mdl::BlueprintValueType::String;
  std::string rawType;
  std::string defaultValue;
  std::string description;
  std::string sourceLabel;
  size_t sourceIndex = 0;

  bool operator==(const EntityPropertyRow&) const = default;
};

class EntityPropertyTableModel : public QAbstractTableModel
{
  Q_OBJECT
public:
  enum Column
  {
    ColumnKey = 0,
    ColumnType = 1,
    ColumnDefault = 2,
    ColumnDescription = 3,
    ColumnSource = 4,
    ColumnCount = 5,
  };

private:
  std::vector<EntityPropertyRow> m_rows;

public:
  explicit EntityPropertyTableModel(QObject* parent = nullptr);

  void setRows(std::vector<EntityPropertyRow> rows);
  const EntityPropertyRow* rowAt(int row) const;
  const std::vector<EntityPropertyRow>& rows() const;

  int rowCount(const QModelIndex& parent = QModelIndex{}) const override;
  int columnCount(const QModelIndex& parent = QModelIndex{}) const override;
  QVariant data(const QModelIndex& index, int role = Qt::DisplayRole) const override;
  QVariant headerData(
    int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override;
  Qt::ItemFlags flags(const QModelIndex& index) const override;
  bool setData(const QModelIndex& index, const QVariant& value, int role) override;

signals:
  void rowEdited(int row, int column, const QString& newValue);
};

class EntityPropertyDelegate : public QStyledItemDelegate
{
  Q_OBJECT
private:
  const EntityPropertyTableModel* m_model = nullptr;
  std::shared_ptr<const mdl::EntityAssetIndex> m_assetIndex;
  std::unordered_map<mdl::EntityAssetKind, std::shared_ptr<const std::vector<PickerItem>>>
    m_pickerCache;
  bool m_indexing = false;

public:
  explicit EntityPropertyDelegate(
    const EntityPropertyTableModel* model, QObject* parent = nullptr);

  void setAssetIndex(std::shared_ptr<const mdl::EntityAssetIndex> index);
  void setIndexing(bool indexing);

  QWidget* createEditor(
    QWidget* parent,
    const QStyleOptionViewItem& option,
    const QModelIndex& index) const override;
  void setEditorData(QWidget* editor, const QModelIndex& index) const override;
  void setModelData(
    QWidget* editor, QAbstractItemModel* model, const QModelIndex& index) const override;
  bool eventFilter(QObject* object, QEvent* event) override;

private:
  std::shared_ptr<const std::vector<PickerItem>> itemsForAssetKind(
    mdl::EntityAssetKind kind) const;
};

} // namespace tb::ui
