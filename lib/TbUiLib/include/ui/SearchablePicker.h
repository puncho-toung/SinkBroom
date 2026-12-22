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

#include <QAbstractListModel>
#include <QFrame>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QWidget>

#include <memory>
#include <vector>

class QLabel;
class QLineEdit;
class QListView;
class QPushButton;
class QTimer;
class QToolButton;

namespace tb::ui
{

struct PickerItem
{
  QString value;
  QString detail;
  QString section;
  QString searchKey;
  bool enabled = true;
};

/**
 * Filters and ranks PickerItem indices using all-tokens case-insensitive matching.
 * Ranking preference: basename prefix match > earlier match position > shorter value.
 */
std::vector<int> filterPickerItems(
  const std::vector<PickerItem>& items, const QString& query);

class SearchablePickerModel : public QAbstractListModel
{
  Q_OBJECT
public:
  enum class Mode
  {
    Single,
    Multi,
  };

private:
  struct DisplayRow
  {
    bool isSection = false;
    QString sectionTitle;
    int itemIndex = -1;
  };

  Mode m_mode = Mode::Single;
  std::shared_ptr<const std::vector<PickerItem>> m_items;
  QString m_query;
  QSet<QString> m_checkedValues;
  std::vector<DisplayRow> m_rows;

public:
  explicit SearchablePickerModel(Mode mode = Mode::Single, QObject* parent = nullptr);

  void setItems(std::shared_ptr<const std::vector<PickerItem>> items);
  void setFilter(const QString& query);
  void setCheckedValues(const QStringList& values);
  QStringList checkedValues() const;

  const PickerItem* itemAtRow(int row) const;
  bool isSectionRow(int row) const;
  int firstSelectableRow() const;
  int nextSelectableRow(int currentRow, int delta) const;
  void toggleRow(int row);

  int rowCount(const QModelIndex& parent = QModelIndex{}) const override;
  QVariant data(const QModelIndex& index, int role = Qt::DisplayRole) const override;
  bool setData(const QModelIndex& index, const QVariant& value, int role) override;
  Qt::ItemFlags flags(const QModelIndex& index) const override;

signals:
  void checkedValuesChanged(const QStringList& values);

private:
  void rebuildRows();
};

class SearchablePickerPopup : public QFrame
{
  Q_OBJECT
public:
  using Mode = SearchablePickerModel::Mode;

private:
  Mode m_mode = Mode::Single;
  QLineEdit* m_searchEdit = nullptr;
  QLabel* m_statusLabel = nullptr;
  QListView* m_listView = nullptr;
  SearchablePickerModel* m_model = nullptr;
  QTimer* m_debounceTimer = nullptr;
  QPushButton* m_clearButton = nullptr;
  QPushButton* m_doneButton = nullptr;
  bool m_busy = false;
  QString m_busyPlaceholder;

public:
  explicit SearchablePickerPopup(Mode mode = Mode::Single, QWidget* parent = nullptr);

  void setItems(std::shared_ptr<const std::vector<PickerItem>> items);
  void setBusy(bool busy, const QString& placeholder = {});
  void setCheckedValues(const QStringList& values);
  QStringList checkedValues() const;
  void setSearchText(const QString& text);
  void popupBelow(QWidget* anchor, int minWidth = 280);

  QLineEdit* searchEdit() const;
  QListView* listView() const;
  SearchablePickerModel* model() const;

signals:
  void itemChosen(const QString& value);
  void checkedValuesChanged(const QStringList& values);
  void popupClosed();

protected:
  bool eventFilter(QObject* watched, QEvent* event) override;
  void hideEvent(QHideEvent* event) override;

private:
  void applyFilterNow();
  void updateStatusLabel();
  void activateIndex(const QModelIndex& index);
};

class SearchablePickerCombo : public QWidget
{
  Q_OBJECT
private:
  QLineEdit* m_lineEdit = nullptr;
  QToolButton* m_dropButton = nullptr;
  SearchablePickerPopup* m_popup = nullptr;
  bool m_openingPopup = false;

public:
  explicit SearchablePickerCombo(QWidget* parent = nullptr);

  QString text() const;
  void setText(const QString& text);
  void setPlaceholderText(const QString& text);
  void setItems(std::shared_ptr<const std::vector<PickerItem>> items);
  void setBusy(bool busy, const QString& placeholder = {});
  bool isPopupOpen() const;
  void openPopup();

  QLineEdit* lineEdit() const;
  SearchablePickerPopup* popup() const;

signals:
  void textChanged(const QString& text);
  void valueCommitted(const QString& value);

protected:
  bool eventFilter(QObject* watched, QEvent* event) override;
};

} // namespace tb::ui
