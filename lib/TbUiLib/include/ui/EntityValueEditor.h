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

#include <QColor>
#include <QWidget>

#include "mdl/EntityAssetIndex.h"
#include "mdl/EntityBlueprint.h"
#include "mdl/EntityCapabilityCatalog.h"
#include "ui/EntityPropertyTableModel.h"

#include <array>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QHBoxLayout;
class QLineEdit;
class QPushButton;
class QTableView;

namespace tb::ui
{
class ColorButton;
class SearchablePickerCombo;
class SearchablePickerPopup;

class EntityValueEditor : public QWidget
{
  Q_OBJECT
private:
  mdl::EntityBlueprint m_blueprint;
  std::vector<mdl::BlueprintProperty> m_inheritedProperties;
  const mdl::EntityCapabilityCatalog* m_catalog = nullptr;
  bool m_updating = false;

  QComboBox* m_kindCombo = nullptr;
  QLineEdit* m_nameEdit = nullptr;
  QLineEdit* m_baseEdit = nullptr;
  QLineEdit* m_descriptionEdit = nullptr;
  QCheckBox* m_hasColorCheck = nullptr;
  ColorButton* m_colorButton = nullptr;
  QColor m_currentColor{180, 140, 80};
  bool m_displayedHasColor = false;
  QColor m_displayedColor{180, 140, 80};
  QCheckBox* m_hasSizeCheck = nullptr;
  std::array<QDoubleSpinBox*, 3> m_sizeMinSpins = {};
  std::array<QDoubleSpinBox*, 3> m_sizeMaxSpins = {};
  std::optional<vm::bbox3d> m_displayedSize;
  SearchablePickerCombo* m_modelPicker = nullptr;
  std::string m_displayedModelText;

  QPushButton* m_capabilitiesButton = nullptr;
  SearchablePickerPopup* m_capabilitiesPopup = nullptr;
  QWidget* m_chipsContainer = nullptr;
  QHBoxLayout* m_chipsLayout = nullptr;
  std::vector<std::string> m_displayedCapabilities;
  const mdl::EntityCapabilityCatalog* m_displayedCatalog = nullptr;
  bool m_chipsInitialized = false;

  EntityPropertyTableModel* m_tableModel = nullptr;
  EntityPropertyDelegate* m_tableDelegate = nullptr;
  QTableView* m_tableView = nullptr;
  QPushButton* m_addPropButton = nullptr;
  QPushButton* m_removePropButton = nullptr;
  QPushButton* m_overridePropButton = nullptr;

public:
  explicit EntityValueEditor(QWidget* parent = nullptr);

  void setBlueprint(
    const mdl::EntityBlueprint& blueprint,
    const std::vector<mdl::BlueprintProperty>& inheritedProperties);
  void setCapabilityCatalog(const mdl::EntityCapabilityCatalog* catalog);
  void setAssetIndex(std::shared_ptr<const mdl::EntityAssetIndex> index);
  void setAssetIndexing(bool indexing);
  void commitPendingEdits();
  void closePopups();

  QTableView* propertyTableView() const;
  EntityPropertyTableModel* propertyTableModel() const;
  QLineEdit* nameEdit() const;
  QPushButton* capabilitiesButton() const;

signals:
  void blueprintEdited(const tb::mdl::EntityBlueprint& nextBlueprint);
  void capabilityToggled(const QString& capabilityId, bool enabled);

private:
  void emitCurrentHeaderEdits();
  void rebuildCapabilityChips();
  void rebuildCapabilityPopupItems();
  void rebuildTableRows();
  void updatePropertyButtons();
  void handleRowEdited(int row, int column, const QString& newValue);
  void addNewProperty();
  void removeSelectedProperty();
  void overrideSelectedProperty();
};

} // namespace tb::ui
