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
#include <QCheckBox>
#include <QColor>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSignalBlocker>
#include <QTableView>
#include <QVBoxLayout>

#include "ui/EntityValueEditor.h"

#include "ui/ColorButton.h"
#include "ui/QColorUtils.h"
#include "ui/QStyleUtils.h"
#include "ui/SearchablePicker.h"
#include "ui/ViewConstants.h"

#include "kd/string_compare.h"
#include "kd/string_format.h"
#include "kd/string_utils.h"

#include <algorithm>
#include <unordered_set>
#include <utility>

namespace tb::ui
{
namespace
{

mdl::BlueprintValueType parseValueType(const QString& text)
{
  const auto lower = text.trimmed().toLower();
  if (lower == "integer")
  {
    return mdl::BlueprintValueType::Integer;
  }
  if (lower == "float")
  {
    return mdl::BlueprintValueType::Float;
  }
  if (lower == "boolean")
  {
    return mdl::BlueprintValueType::Boolean;
  }
  if (lower == "choices")
  {
    return mdl::BlueprintValueType::Choices;
  }
  if (lower == "flags")
  {
    return mdl::BlueprintValueType::Flags;
  }
  if (lower == "target_source")
  {
    return mdl::BlueprintValueType::TargetSource;
  }
  if (lower == "target_destination")
  {
    return mdl::BlueprintValueType::TargetDestination;
  }
  if (lower == "color1")
  {
    return mdl::BlueprintValueType::Color1;
  }
  if (lower == "color255")
  {
    return mdl::BlueprintValueType::Color255;
  }
  if (lower == "origin")
  {
    return mdl::BlueprintValueType::Origin;
  }
  return mdl::BlueprintValueType::String;
}

QDoubleSpinBox* createBoundSpin(QWidget* parent)
{
  auto* spin = new QDoubleSpinBox{parent};
  spin->setRange(-16384.0, 16384.0);
  spin->setDecimals(0);
  spin->setSingleStep(4.0);
  spin->setMinimumWidth(52);
  return spin;
}

} // namespace

EntityValueEditor::EntityValueEditor(QWidget* parent)
  : QWidget{parent}
{
  setObjectName("EntityValueEditor");
  setMinimumWidth(360);

  auto* headerGrid = new QGridLayout{};
  headerGrid->setContentsMargins(0, 0, 0, 0);
  headerGrid->setHorizontalSpacing(LayoutConstants::NarrowHMargin);
  headerGrid->setVerticalSpacing(LayoutConstants::NarrowVMargin);

  m_kindCombo = new QComboBox{this};
  m_kindCombo->setObjectName("EntityValueEditor_KindCombo");
  m_kindCombo->addItem(tr("PointClass"), static_cast<int>(mdl::BlueprintClassKind::Point));
  m_kindCombo->addItem(tr("SolidClass"), static_cast<int>(mdl::BlueprintClassKind::Solid));
  m_kindCombo->addItem(tr("BaseClass"), static_cast<int>(mdl::BlueprintClassKind::Base));

  m_nameEdit = new QLineEdit{this};
  m_nameEdit->setObjectName("EntityValueEditor_NameEdit");
  m_nameEdit->setPlaceholderText(tr("entity_classname"));

  m_baseEdit = new QLineEdit{this};
  m_baseEdit->setObjectName("EntityValueEditor_BaseEdit");
  m_baseEdit->setPlaceholderText(tr("Targetname, Angles, ..."));

  m_descriptionEdit = new QLineEdit{this};
  m_descriptionEdit->setObjectName("EntityValueEditor_DescriptionEdit");
  m_descriptionEdit->setPlaceholderText(tr("Short entity description"));

  m_hasColorCheck = new QCheckBox{tr("Color"), this};
  m_colorButton = new ColorButton{this};
  m_colorButton->setObjectName("EntityValueEditor_ColorButton");

  auto* colorRow = new QHBoxLayout{};
  colorRow->setContentsMargins(0, 0, 0, 0);
  colorRow->setSpacing(LayoutConstants::NarrowHMargin);
  colorRow->addWidget(m_hasColorCheck);
  colorRow->addWidget(m_colorButton);
  colorRow->addStretch(1);

  m_hasSizeCheck = new QCheckBox{tr("Size"), this};
  auto* sizeMinRow = new QHBoxLayout{};
  sizeMinRow->setContentsMargins(0, 0, 0, 0);
  sizeMinRow->setSpacing(LayoutConstants::NarrowHMargin);
  sizeMinRow->addWidget(new QLabel{tr("Min"), this});
  auto* sizeMaxRow = new QHBoxLayout{};
  sizeMaxRow->setContentsMargins(0, 0, 0, 0);
  sizeMaxRow->setSpacing(LayoutConstants::NarrowHMargin);
  sizeMaxRow->addWidget(new QLabel{tr("Max"), this});
  for (size_t i = 0; i < 3; ++i)
  {
    m_sizeMinSpins[i] = createBoundSpin(this);
    m_sizeMaxSpins[i] = createBoundSpin(this);
    sizeMinRow->addWidget(m_sizeMinSpins[i], 1);
    sizeMaxRow->addWidget(m_sizeMaxSpins[i], 1);
  }
  auto* sizeCol = new QVBoxLayout{};
  sizeCol->setContentsMargins(0, 0, 0, 0);
  sizeCol->setSpacing(2);
  sizeCol->addLayout(sizeMinRow);
  sizeCol->addLayout(sizeMaxRow);

  m_modelPicker = new SearchablePickerCombo{this};
  m_modelPicker->setObjectName("EntityValueEditor_ModelPicker");
  m_modelPicker->setPlaceholderText(tr("Model decl or file path..."));

  int r = 0;
  headerGrid->addWidget(new QLabel{tr("Name"), this}, r, 0);
  auto* nameKindRow = new QHBoxLayout{};
  nameKindRow->setContentsMargins(0, 0, 0, 0);
  nameKindRow->setSpacing(LayoutConstants::NarrowHMargin);
  nameKindRow->addWidget(m_nameEdit, 1);
  nameKindRow->addWidget(m_kindCombo, 0);
  headerGrid->addLayout(nameKindRow, r++, 1);

  headerGrid->addWidget(new QLabel{tr("Base"), this}, r, 0);
  headerGrid->addWidget(m_baseEdit, r++, 1);

  headerGrid->addWidget(new QLabel{tr("Description"), this}, r, 0);
  headerGrid->addWidget(m_descriptionEdit, r++, 1);

  headerGrid->addWidget(new QLabel{tr("Model"), this}, r, 0);
  headerGrid->addWidget(m_modelPicker, r++, 1);

  headerGrid->addWidget(new QLabel{tr("Appearance"), this}, r, 0);
  headerGrid->addLayout(colorRow, r++, 1);

  headerGrid->addWidget(m_hasSizeCheck, r, 0, Qt::AlignTop);
  headerGrid->addLayout(sizeCol, r++, 1);
  headerGrid->setColumnStretch(1, 1);

  // Capabilities row
  m_capabilitiesButton = new QPushButton{tr("Capabilities..."), this};
  m_capabilitiesButton->setObjectName("EntityValueEditor_CapabilitiesButton");
  m_capabilitiesButton->setMinimumWidth(0);

  m_capabilitiesPopup =
    new SearchablePickerPopup{SearchablePickerPopup::Mode::Multi, this};
  m_capabilitiesPopup->setObjectName("EntityValueEditor_CapabilitiesPopup");

  m_chipsContainer = new QWidget{this};
  m_chipsLayout = new QHBoxLayout{m_chipsContainer};
  m_chipsLayout->setContentsMargins(0, 0, 0, 0);
  m_chipsLayout->setSpacing(LayoutConstants::NarrowHMargin);
  m_chipsLayout->addStretch(1);

  auto* capRow = new QHBoxLayout{};
  capRow->setContentsMargins(0, 0, 0, 0);
  capRow->setSpacing(LayoutConstants::NarrowHMargin);
  capRow->addWidget(m_capabilitiesButton, 0);
  capRow->addWidget(m_chipsContainer, 1);

  // Properties table
  m_tableModel = new EntityPropertyTableModel{this};
  m_tableDelegate = new EntityPropertyDelegate{m_tableModel, this};
  m_tableView = new QTableView{this};
  m_tableView->setObjectName("EntityValueEditor_PropertyTable");
  m_tableView->setModel(m_tableModel);
  m_tableView->setItemDelegate(m_tableDelegate);
  m_tableView->setSelectionBehavior(QAbstractItemView::SelectRows);
  m_tableView->setSelectionMode(QAbstractItemView::SingleSelection);
  m_tableView->verticalHeader()->setVisible(false);
  m_tableView->verticalHeader()->setDefaultSectionSize(
    m_tableView->fontMetrics().height() + 8);
  m_tableView->horizontalHeader()->setSectionResizeMode(
    EntityPropertyTableModel::ColumnKey, QHeaderView::Interactive);
  m_tableView->horizontalHeader()->setSectionResizeMode(
    EntityPropertyTableModel::ColumnType, QHeaderView::ResizeToContents);
  m_tableView->horizontalHeader()->setSectionResizeMode(
    EntityPropertyTableModel::ColumnDefault, QHeaderView::Stretch);
  m_tableView->horizontalHeader()->setSectionResizeMode(
    EntityPropertyTableModel::ColumnDescription, QHeaderView::Interactive);
  m_tableView->horizontalHeader()->setSectionResizeMode(
    EntityPropertyTableModel::ColumnSource, QHeaderView::ResizeToContents);
  m_tableView->setColumnWidth(EntityPropertyTableModel::ColumnKey, 130);
  m_tableView->setColumnWidth(EntityPropertyTableModel::ColumnDescription, 140);

  m_addPropButton = new QPushButton{tr("+ Add Property"), this};
  m_addPropButton->setObjectName("EntityValueEditor_AddPropertyButton");
  m_addPropButton->setMinimumWidth(0);

  m_removePropButton = new QPushButton{tr("Remove"), this};
  m_removePropButton->setObjectName("EntityValueEditor_RemovePropertyButton");
  m_removePropButton->setMinimumWidth(0);

  m_overridePropButton = new QPushButton{tr("Override Inherited"), this};
  m_overridePropButton->setObjectName("EntityValueEditor_OverridePropertyButton");
  m_overridePropButton->setMinimumWidth(0);

  auto* propToolbar = new QHBoxLayout{};
  propToolbar->setContentsMargins(0, 0, 0, 0);
  propToolbar->setSpacing(LayoutConstants::NarrowHMargin);
  propToolbar->addWidget(m_addPropButton);
  propToolbar->addWidget(m_removePropButton);
  propToolbar->addWidget(m_overridePropButton);
  propToolbar->addStretch(1);

  auto* layout = new QVBoxLayout{this};
  layout->setContentsMargins(
    LayoutConstants::NarrowHMargin,
    LayoutConstants::NarrowVMargin,
    LayoutConstants::NarrowHMargin,
    LayoutConstants::NarrowVMargin);
  layout->setSpacing(LayoutConstants::NarrowVMargin);
  layout->addLayout(headerGrid);
  layout->addLayout(capRow);
  layout->addWidget(m_tableView, 1);
  layout->addLayout(propToolbar);

  // Header connections
  connect(
    m_kindCombo,
    QOverload<int>::of(&QComboBox::activated),
    this,
    [this](int) { emitCurrentHeaderEdits(); });
  connect(m_nameEdit, &QLineEdit::editingFinished, this, [this]() {
    emitCurrentHeaderEdits();
  });
  connect(m_baseEdit, &QLineEdit::editingFinished, this, [this]() {
    emitCurrentHeaderEdits();
  });
  connect(m_descriptionEdit, &QLineEdit::editingFinished, this, [this]() {
    emitCurrentHeaderEdits();
  });
  connect(m_hasColorCheck, &QCheckBox::toggled, this, [this](const bool checked) {
    m_colorButton->setEnabled(checked);
    emitCurrentHeaderEdits();
  });
  connect(
    m_colorButton, &ColorButton::colorChangedByUser, this, [this](const QColor& color) {
      m_currentColor = color;
      emitCurrentHeaderEdits();
    });
  connect(m_hasSizeCheck, &QCheckBox::toggled, this, [this](const bool checked) {
    for (auto* s : m_sizeMinSpins)
    {
      s->setEnabled(checked);
    }
    for (auto* s : m_sizeMaxSpins)
    {
      s->setEnabled(checked);
    }
    emitCurrentHeaderEdits();
  });
  for (size_t i = 0; i < 3; ++i)
  {
    connect(m_sizeMinSpins[i], &QDoubleSpinBox::editingFinished, this, [this]() {
      emitCurrentHeaderEdits();
    });
    connect(m_sizeMaxSpins[i], &QDoubleSpinBox::editingFinished, this, [this]() {
      emitCurrentHeaderEdits();
    });
  }
  connect(
    m_modelPicker,
    &SearchablePickerCombo::valueCommitted,
    this,
    [this](const QString&) { emitCurrentHeaderEdits(); });

  // Capabilities popup
  connect(m_capabilitiesButton, &QPushButton::clicked, this, [this]() {
    rebuildCapabilityPopupItems();
    auto checked = QStringList{};
    for (const auto& id : m_blueprint.capabilities)
    {
      checked.push_back(QString::fromStdString(id));
    }
    m_capabilitiesPopup->setCheckedValues(checked);
    m_capabilitiesPopup->popupBelow(m_capabilitiesButton, 340);
  });
  connect(
    m_capabilitiesPopup,
    &SearchablePickerPopup::checkedValuesChanged,
    this,
    [this](const QStringList& checked) {
      if (m_updating)
      {
        return;
      }
      auto prevSet = std::unordered_set<std::string>(
        m_blueprint.capabilities.begin(), m_blueprint.capabilities.end());
      auto nextSet = std::unordered_set<std::string>{};
      for (const auto& id : checked)
      {
        nextSet.insert(id.toStdString());
      }
      for (const auto& id : nextSet)
      {
        if (!prevSet.contains(id))
        {
          emit capabilityToggled(QString::fromStdString(id), true);
        }
      }
      for (const auto& id : prevSet)
      {
        if (!nextSet.contains(id))
        {
          emit capabilityToggled(QString::fromStdString(id), false);
        }
      }
    });

  // Property table connections
  connect(
    m_tableModel,
    &EntityPropertyTableModel::rowEdited,
    this,
    &EntityValueEditor::handleRowEdited);
  connect(
    m_tableView->selectionModel(),
    &QItemSelectionModel::selectionChanged,
    this,
    [this]() { updatePropertyButtons(); });
  connect(m_addPropButton, &QPushButton::clicked, this, &EntityValueEditor::addNewProperty);
  connect(
    m_removePropButton,
    &QPushButton::clicked,
    this,
    &EntityValueEditor::removeSelectedProperty);
  connect(
    m_overridePropButton,
    &QPushButton::clicked,
    this,
    &EntityValueEditor::overrideSelectedProperty);

  updatePropertyButtons();
}

void EntityValueEditor::setBlueprint(
  const mdl::EntityBlueprint& blueprint,
  const std::vector<mdl::BlueprintProperty>& inheritedProperties)
{
  m_updating = true;
  m_blueprint = blueprint;
  m_inheritedProperties = inheritedProperties;

  {
    const auto b1 = QSignalBlocker{m_kindCombo};
    const auto idx = m_kindCombo->findData(static_cast<int>(blueprint.kind));
    m_kindCombo->setCurrentIndex(idx >= 0 ? idx : 0);
  }
  {
    const auto b2 = QSignalBlocker{m_nameEdit};
    m_nameEdit->setText(QString::fromStdString(blueprint.name));
  }
  {
    const auto b3 = QSignalBlocker{m_baseEdit};
    m_baseEdit->setText(QString::fromStdString(kdl::str_join(blueprint.bases, ", ")));
  }
  {
    const auto b4 = QSignalBlocker{m_descriptionEdit};
    m_descriptionEdit->setText(QString::fromStdString(blueprint.description));
  }
  {
    const auto b5 = QSignalBlocker{m_hasColorCheck};
    const auto b6 = QSignalBlocker{m_colorButton};
    m_hasColorCheck->setChecked(blueprint.color.has_value());
    m_colorButton->setEnabled(blueprint.color.has_value());
    if (blueprint.color)
    {
      m_currentColor = toQColor(*blueprint.color);
    }
    else
    {
      m_currentColor = QColor{180, 140, 80};
    }
    m_colorButton->setColor(m_currentColor);
  }
  {
    const auto b7 = QSignalBlocker{m_hasSizeCheck};
    m_hasSizeCheck->setChecked(blueprint.size.has_value());
    const auto bounds = blueprint.size.value_or(vm::bbox3d{{-16, -16, 0}, {16, 16, 64}});
    for (size_t i = 0; i < 3; ++i)
    {
      const auto bMin = QSignalBlocker{m_sizeMinSpins[i]};
      const auto bMax = QSignalBlocker{m_sizeMaxSpins[i]};
      m_sizeMinSpins[i]->setEnabled(blueprint.size.has_value());
      m_sizeMaxSpins[i]->setEnabled(blueprint.size.has_value());
      m_sizeMinSpins[i]->setValue(bounds.min[i]);
      m_sizeMaxSpins[i]->setValue(bounds.max[i]);
    }
  }
  {
    const auto b8 = QSignalBlocker{m_modelPicker->lineEdit()};
    auto modelVal = std::string{};
    if (const auto* prop = mdl::findProperty(blueprint, "model"); prop && prop->defaultValue)
    {
      modelVal = *prop->defaultValue;
    }
    else if (const auto defVal = mdl::findDefOnlyValue(blueprint, "model"))
    {
      modelVal = *defVal;
    }
    m_modelPicker->setText(QString::fromStdString(modelVal));
    if (blueprint.modelExpression && !blueprint.modelExpression->empty())
    {
      const auto expr = QString::fromStdString(*blueprint.modelExpression);
      m_modelPicker->setPlaceholderText(tr("FGD model expression: %1").arg(expr));
      m_modelPicker->setToolTip(tr("FGD model expression: %1").arg(expr));
    }
    else
    {
      m_modelPicker->setPlaceholderText(tr("Model decl or file path..."));
      m_modelPicker->setToolTip(QString{});
    }
  }

  m_displayedHasColor = blueprint.color.has_value();
  m_displayedColor = m_currentColor;
  if (blueprint.size.has_value())
  {
    m_displayedSize = vm::bbox3d{
      vm::vec3d{
        std::min(m_sizeMinSpins[0]->value(), m_sizeMaxSpins[0]->value()),
        std::min(m_sizeMinSpins[1]->value(), m_sizeMaxSpins[1]->value()),
        std::min(m_sizeMinSpins[2]->value(), m_sizeMaxSpins[2]->value()),
      },
      vm::vec3d{
        std::max(m_sizeMinSpins[0]->value(), m_sizeMaxSpins[0]->value()),
        std::max(m_sizeMinSpins[1]->value(), m_sizeMaxSpins[1]->value()),
        std::max(m_sizeMinSpins[2]->value(), m_sizeMaxSpins[2]->value()),
      }};
  }
  else
  {
    m_displayedSize = std::nullopt;
  }
  m_displayedModelText = m_modelPicker->text().trimmed().toStdString();

  rebuildCapabilityChips();
  if (m_capabilitiesPopup && m_capabilitiesPopup->isVisible())
  {
    auto checked = QStringList{};
    checked.reserve(static_cast<qsizetype>(m_blueprint.capabilities.size()));
    for (const auto& id : m_blueprint.capabilities)
    {
      checked.push_back(QString::fromStdString(id));
    }
    const auto blocker = QSignalBlocker{m_capabilitiesPopup};
    m_capabilitiesPopup->setCheckedValues(checked);
  }
  rebuildTableRows();
  updatePropertyButtons();
  m_updating = false;
}

void EntityValueEditor::setCapabilityCatalog(const mdl::EntityCapabilityCatalog* catalog)
{
  m_catalog = catalog;
  rebuildCapabilityPopupItems();
  rebuildCapabilityChips();
}

void EntityValueEditor::setAssetIndex(std::shared_ptr<const mdl::EntityAssetIndex> index)
{
  m_tableDelegate->setAssetIndex(index);

  auto modelItems = std::make_shared<std::vector<PickerItem>>();
  if (index)
  {
    const auto& entries = index->entries(mdl::EntityAssetKind::Model);
    modelItems->reserve(entries.size());
    for (const auto& entry : entries)
    {
      modelItems->push_back(PickerItem{
        .value = QString::fromStdString(entry.name),
        .detail = QString::fromStdString(entry.detail.empty() ? entry.source : entry.detail),
        .section = {},
        .searchKey = QString::fromStdString(entry.name + " " + entry.detail),
        .enabled = true,
      });
    }
  }
  m_modelPicker->setItems(std::move(modelItems));
}

void EntityValueEditor::setAssetIndexing(const bool indexing)
{
  m_tableDelegate->setIndexing(indexing);
  m_modelPicker->setBusy(indexing, tr("Indexing models..."));
}

void EntityValueEditor::closePopups()
{
  if (m_capabilitiesPopup && m_capabilitiesPopup->isVisible())
  {
    m_capabilitiesPopup->hide();
  }
  if (m_modelPicker && m_modelPicker->popup() && m_modelPicker->popup()->isVisible())
  {
    m_modelPicker->popup()->hide();
  }
  for (auto* popup : findChildren<SearchablePickerPopup*>())
  {
    if (popup && popup->isVisible())
    {
      popup->hide();
    }
  }
}

void EntityValueEditor::commitPendingEdits()
{
  if (m_updating)
  {
    return;
  }

  closePopups();

  if (m_tableView && m_tableView->viewport())
  {
    if (auto* focused = QApplication::focusWidget();
        focused && m_tableView->viewport()->isAncestorOf(focused))
    {
      focused->clearFocus();
    }
  }

  for (auto* spin : m_sizeMinSpins)
  {
    if (spin)
    {
      spin->interpretText();
    }
  }
  for (auto* spin : m_sizeMaxSpins)
  {
    if (spin)
    {
      spin->interpretText();
    }
  }

  emitCurrentHeaderEdits();
}

QTableView* EntityValueEditor::propertyTableView() const
{
  return m_tableView;
}

EntityPropertyTableModel* EntityValueEditor::propertyTableModel() const
{
  return m_tableModel;
}

QLineEdit* EntityValueEditor::nameEdit() const
{
  return m_nameEdit;
}

QPushButton* EntityValueEditor::capabilitiesButton() const
{
  return m_capabilitiesButton;
}

void EntityValueEditor::emitCurrentHeaderEdits()
{
  if (m_updating)
  {
    return;
  }

  auto next = m_blueprint;
  next.kind = static_cast<mdl::BlueprintClassKind>(m_kindCombo->currentData().toInt());
  next.name = m_nameEdit->text().trimmed().toStdString();

  next.bases.clear();
  for (const auto& part : kdl::str_split(m_baseEdit->text().toStdString(), ","))
  {
    const auto trimmed = kdl::str_trim(part);
    if (!trimmed.empty())
    {
      next.bases.push_back(trimmed);
    }
  }

  next.description = m_descriptionEdit->text().toStdString();

  if (m_hasColorCheck->isChecked())
  {
    if (!m_displayedHasColor || m_currentColor != m_displayedColor)
    {
      next.color = fromQColor(m_currentColor);
    }
  }
  else
  {
    next.color = std::nullopt;
  }

  std::optional<vm::bbox3d> currentSize;
  if (m_hasSizeCheck->isChecked())
  {
    const auto lo = vm::vec3d{
      std::min(m_sizeMinSpins[0]->value(), m_sizeMaxSpins[0]->value()),
      std::min(m_sizeMinSpins[1]->value(), m_sizeMaxSpins[1]->value()),
      std::min(m_sizeMinSpins[2]->value(), m_sizeMaxSpins[2]->value()),
    };
    const auto hi = vm::vec3d{
      std::max(m_sizeMinSpins[0]->value(), m_sizeMaxSpins[0]->value()),
      std::max(m_sizeMinSpins[1]->value(), m_sizeMaxSpins[1]->value()),
      std::max(m_sizeMinSpins[2]->value(), m_sizeMaxSpins[2]->value()),
    };
    currentSize = vm::bbox3d{lo, hi};
  }
  if (currentSize != m_displayedSize)
  {
    next.size = currentSize;
  }

  const auto modelText = m_modelPicker->text().trimmed().toStdString();
  if (modelText != m_displayedModelText)
  {
    if (!modelText.empty())
    {
      if (auto* modelProp = mdl::findProperty(next, "model"))
      {
        modelProp->defaultValue = modelText;
      }
      else
      {
        next.properties.push_back(mdl::BlueprintProperty{
          .key = "model",
          .type = mdl::BlueprintValueType::String,
          .description = "Model decl or mesh path",
          .defaultValue = modelText,
        });
      }
      std::erase_if(next.defOnlyKeyValues, [](const auto& kv) {
        return kdl::ci::str_is_equal(kv.first, "model");
      });
    }
    else
    {
      if (auto* modelProp = mdl::findProperty(next, "model"))
      {
        modelProp->defaultValue = std::nullopt;
      }
      std::erase_if(next.defOnlyKeyValues, [](const auto& kv) {
        return kdl::ci::str_is_equal(kv.first, "model");
      });
    }
  }

  if (next != m_blueprint)
  {
    m_blueprint = next;
    m_displayedHasColor = m_hasColorCheck->isChecked();
    m_displayedColor = m_currentColor;
    m_displayedSize = currentSize;
    m_displayedModelText = modelText;
    emit blueprintEdited(next);
  }
}

void EntityValueEditor::rebuildCapabilityChips()
{
  if (
    m_chipsInitialized && m_displayedCapabilities == m_blueprint.capabilities
    && m_displayedCatalog == m_catalog)
  {
    return;
  }
  m_chipsInitialized = true;
  m_displayedCapabilities = m_blueprint.capabilities;
  m_displayedCatalog = m_catalog;

  while (m_chipsLayout->count() > 0)
  {
    auto* item = m_chipsLayout->takeAt(0);
    if (auto* w = item->widget())
    {
      w->deleteLater();
    }
    delete item;
  }

  for (const auto& capId : m_blueprint.capabilities)
  {
    auto label = QString::fromStdString(capId);
    if (m_catalog)
    {
      if (const auto* cap = m_catalog->find(capId); cap && !cap->label.empty())
      {
        label = QString::fromStdString(cap->label);
      }
    }
    auto* chip = new QPushButton{label + QString::fromUtf8(" \u00D7"), m_chipsContainer};
    chip->setMinimumWidth(0);
    chip->setToolTip(tr("Click to remove capability '%1'").arg(QString::fromStdString(capId)));
    setSmallStyle(chip);
    const auto qId = QString::fromStdString(capId);
    connect(chip, &QPushButton::clicked, this, [this, qId]() {
      emit capabilityToggled(qId, false);
    });
    m_chipsLayout->addWidget(chip);
  }
  m_chipsLayout->addStretch(1);
}

void EntityValueEditor::rebuildCapabilityPopupItems()
{
  auto items = std::make_shared<std::vector<PickerItem>>();
  if (m_catalog)
  {
    for (const auto& cap : m_catalog->capabilities())
    {
      items->push_back(PickerItem{
        .value = QString::fromStdString(cap.id),
        .detail = QString::fromStdString(cap.label.empty() ? cap.description : cap.label),
        .section = QString::fromStdString(cap.group),
        .searchKey = QString::fromStdString(
          cap.id + " " + cap.label + " " + cap.group + " " + cap.description),
        .enabled = m_catalog->applies(cap, m_blueprint),
      });
    }
  }
  m_capabilitiesPopup->setItems(std::move(items));
}

void EntityValueEditor::rebuildTableRows()
{
  auto rows = std::vector<EntityPropertyRow>{};
  auto ownKeys = std::unordered_set<std::string>{};

  for (size_t i = 0; i < m_blueprint.properties.size(); ++i)
  {
    const auto& prop = m_blueprint.properties[i];
    ownKeys.insert(kdl::str_to_lower(prop.key));
    rows.push_back(EntityPropertyRow{
      .origin = EntityPropertyRow::Origin::OwnProperty,
      .key = prop.key,
      .type = prop.type,
      .rawType = prop.rawType,
      .defaultValue = prop.defaultValue.value_or(""),
      .description = prop.description,
      .sourceLabel = prop.owner.empty() ? "Own" : prop.owner,
      .sourceIndex = i,
    });
  }

  for (size_t i = 0; i < m_blueprint.defOnlyKeyValues.size(); ++i)
  {
    const auto& [k, v] = m_blueprint.defOnlyKeyValues[i];
    ownKeys.insert(kdl::str_to_lower(k));
    rows.push_back(EntityPropertyRow{
      .origin = EntityPropertyRow::Origin::DefOnly,
      .key = k,
      .type = mdl::BlueprintValueType::String,
      .rawType = {},
      .defaultValue = v,
      .description = {},
      .sourceLabel = ".def",
      .sourceIndex = i,
    });
  }

  for (size_t i = 0; i < m_inheritedProperties.size(); ++i)
  {
    const auto& prop = m_inheritedProperties[i];
    if (ownKeys.contains(kdl::str_to_lower(prop.key)))
    {
      continue;
    }
    rows.push_back(EntityPropertyRow{
      .origin = EntityPropertyRow::Origin::Inherited,
      .key = prop.key,
      .type = prop.type,
      .rawType = prop.rawType,
      .defaultValue = prop.defaultValue.value_or(""),
      .description = prop.description,
      .sourceLabel = "Inherited",
      .sourceIndex = i,
    });
  }

  m_tableModel->setRows(std::move(rows));
}

void EntityValueEditor::updatePropertyButtons()
{
  const auto idx = m_tableView->currentIndex();
  const auto* row = idx.isValid() ? m_tableModel->rowAt(idx.row()) : nullptr;
  m_removePropButton->setEnabled(
    row != nullptr && row->origin != EntityPropertyRow::Origin::Inherited);
  m_overridePropButton->setEnabled(
    row != nullptr && row->origin == EntityPropertyRow::Origin::Inherited);
}

void EntityValueEditor::handleRowEdited(
  const int rowIndex, const int column, const QString& newValue)
{
  const auto* row = m_tableModel->rowAt(rowIndex);
  if (!row || row->origin == EntityPropertyRow::Origin::Inherited)
  {
    return;
  }

  auto next = m_blueprint;
  const auto strVal = newValue.toStdString();

  if (row->origin == EntityPropertyRow::Origin::OwnProperty)
  {
    if (row->sourceIndex >= next.properties.size())
    {
      return;
    }
    auto& prop = next.properties[row->sourceIndex];
    switch (column)
    {
    case EntityPropertyTableModel::ColumnKey:
      if (!kdl::str_trim(strVal).empty())
      {
        prop.key = kdl::str_trim(strVal);
      }
      break;
    case EntityPropertyTableModel::ColumnType:
      prop.type = parseValueType(newValue);
      prop.rawType.clear();
      break;
    case EntityPropertyTableModel::ColumnDefault:
      if (strVal.empty())
      {
        prop.defaultValue = std::nullopt;
      }
      else
      {
        prop.defaultValue = strVal;
      }
      break;
    case EntityPropertyTableModel::ColumnDescription:
      prop.description = strVal;
      break;
    default:
      break;
    }
  }
  else if (row->origin == EntityPropertyRow::Origin::DefOnly)
  {
    if (row->sourceIndex >= next.defOnlyKeyValues.size())
    {
      return;
    }
    auto& kv = next.defOnlyKeyValues[row->sourceIndex];
    if (column == EntityPropertyTableModel::ColumnKey && !kdl::str_trim(strVal).empty())
    {
      kv.first = kdl::str_trim(strVal);
    }
    else if (column == EntityPropertyTableModel::ColumnDefault)
    {
      kv.second = strVal;
    }
  }

  if (next != m_blueprint)
  {
    m_blueprint = next;
    emit blueprintEdited(next);
  }
}

void EntityValueEditor::addNewProperty()
{
  auto next = m_blueprint;
  auto keyName = std::string{"custom_key"};
  int suffix = 1;
  while (mdl::findProperty(next, keyName) != nullptr)
  {
    keyName = "custom_key_" + std::to_string(++suffix);
  }

  next.properties.push_back(mdl::BlueprintProperty{
    .key = keyName,
    .type = mdl::BlueprintValueType::String,
    .description = {},
    .defaultValue = std::string{},
  });
  m_blueprint = next;
  emit blueprintEdited(next);
}

void EntityValueEditor::removeSelectedProperty()
{
  const auto idx = m_tableView->currentIndex();
  const auto* row = idx.isValid() ? m_tableModel->rowAt(idx.row()) : nullptr;
  if (!row || row->origin == EntityPropertyRow::Origin::Inherited)
  {
    return;
  }

  auto next = m_blueprint;
  if (
    row->origin == EntityPropertyRow::Origin::OwnProperty
    && row->sourceIndex < next.properties.size())
  {
    next.properties.erase(
      next.properties.begin() + static_cast<std::ptrdiff_t>(row->sourceIndex));
  }
  else if (
    row->origin == EntityPropertyRow::Origin::DefOnly
    && row->sourceIndex < next.defOnlyKeyValues.size())
  {
    next.defOnlyKeyValues.erase(
      next.defOnlyKeyValues.begin() + static_cast<std::ptrdiff_t>(row->sourceIndex));
  }

  m_blueprint = next;
  emit blueprintEdited(next);
}

void EntityValueEditor::overrideSelectedProperty()
{
  const auto idx = m_tableView->currentIndex();
  const auto* row = idx.isValid() ? m_tableModel->rowAt(idx.row()) : nullptr;
  if (!row || row->origin != EntityPropertyRow::Origin::Inherited)
  {
    return;
  }
  if (row->sourceIndex >= m_inheritedProperties.size())
  {
    return;
  }

  auto next = m_blueprint;
  auto overridden = m_inheritedProperties[row->sourceIndex];
  overridden.owner.clear();
  next.properties.push_back(std::move(overridden));
  m_blueprint = next;
  emit blueprintEdited(next);
}

} // namespace tb::ui
