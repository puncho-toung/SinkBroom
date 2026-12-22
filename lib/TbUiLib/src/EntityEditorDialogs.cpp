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

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QStringList>
#include <QVBoxLayout>

#include "ui/EntityEditorDialogs.h"

#include "ui/EntityEditorController.h"
#include "ui/EntityEditorWindow.h"
#include "ui/QPathUtils.h"
#include "ui/QStyleUtils.h"
#include "ui/SearchablePicker.h"
#include "ui/ViewConstants.h"

#include <memory>

namespace tb::ui
{
namespace
{

bool hasInvalidFilenameChars(const QString& name)
{
  static const auto invalidChars = QStringLiteral("<>:\"|?*");
  for (const auto ch : name)
  {
    if (invalidChars.contains(ch) || ch.unicode() < 32)
    {
      return true;
    }
  }
  return false;
}

} // namespace

NewCollectionDialog::NewCollectionDialog(
  const std::vector<mdl::DiscoveredCollection>& existingCollections,
  const std::filesystem::path& defaultSourcePath,
  const mdl::NewCollectionMode defaultMode,
  QWidget* parent)
  : QDialog{parent}
{
  setWindowTitle(tr("New Entity Collection (.fgd)"));
  setMinimumWidth(380);

  m_nameEdit = new QLineEdit{QStringLiteral("custom_entities.fgd"), this};
  m_modeCombo = new QComboBox{this};
  m_modeCombo->addItem(
    tr("Overlay (@include base collection)"),
    static_cast<int>(mdl::NewCollectionMode::Overlay));
  m_modeCombo->addItem(
    tr("Standalone Fork (copy all classes)"),
    static_cast<int>(mdl::NewCollectionMode::StandaloneFork));
  m_modeCombo->addItem(
    tr("Empty (.fgd file)"), static_cast<int>(mdl::NewCollectionMode::Empty));
  const auto modeIdx = m_modeCombo->findData(static_cast<int>(defaultMode));
  m_modeCombo->setCurrentIndex(modeIdx >= 0 ? modeIdx : 0);

  m_sourceCombo = new QComboBox{this};
  int defaultIdx = 0;
  for (size_t i = 0; i < existingCollections.size(); ++i)
  {
    const auto& col = existingCollections[i];
    m_sourceCombo->addItem(
      QString::fromStdString(col.displayName), pathAsGenericQString(col.path));
    if (col.path == defaultSourcePath)
    {
      defaultIdx = static_cast<int>(i);
    }
  }
  if (m_sourceCombo->count() > 0)
  {
    m_sourceCombo->setCurrentIndex(defaultIdx);
  }

  m_errorLabel = new QLabel{this};
  m_errorLabel->setWordWrap(true);
  setErrorStyle(m_errorLabel);

  m_buttons =
    new QDialogButtonBox{QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this};

  auto* form = new QFormLayout{};
  form->addRow(tr("File name"), m_nameEdit);
  form->addRow(tr("Mode"), m_modeCombo);
  form->addRow(tr("Source"), m_sourceCombo);

  auto* layout = new QVBoxLayout{this};
  layout->addLayout(form);
  layout->addWidget(m_errorLabel);
  layout->addWidget(m_buttons);

  connect(m_nameEdit, &QLineEdit::textChanged, this, &NewCollectionDialog::updateValidation);
  connect(
    m_modeCombo,
    QOverload<int>::of(&QComboBox::currentIndexChanged),
    this,
    &NewCollectionDialog::updateValidation);
  connect(m_buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
  connect(m_buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

  updateValidation();
}

NewCollectionResult NewCollectionDialog::result() const
{
  auto name = m_nameEdit->text().trimmed();
  if (!name.endsWith(QStringLiteral(".fgd"), Qt::CaseInsensitive))
  {
    name += QStringLiteral(".fgd");
  }
  return NewCollectionResult{
    .fileName = name,
    .mode = static_cast<mdl::NewCollectionMode>(m_modeCombo->currentData().toInt()),
    .sourceCollectionPath = pathFromQString(m_sourceCombo->currentData().toString()),
  };
}

void NewCollectionDialog::updateValidation()
{
  const auto mode =
    static_cast<mdl::NewCollectionMode>(m_modeCombo->currentData().toInt());
  m_sourceCombo->setEnabled(
    mode != mdl::NewCollectionMode::Empty && m_sourceCombo->count() > 0);

  const auto name = m_nameEdit->text().trimmed();
  QString err;
  if (name.isEmpty())
  {
    err = tr("Enter a file name.");
  }
  else if (name.contains('/') || name.contains('\\') || name.contains(".."))
  {
    err = tr("File name must not contain path separators.");
  }
  else if (hasInvalidFilenameChars(name))
  {
    err = tr("File name contains invalid characters (< > : \" | ? *).");
  }
  else if (mode != mdl::NewCollectionMode::Empty && m_sourceCombo->count() == 0)
  {
    err = tr("No source collection is available for this mode.");
  }

  m_errorLabel->setText(err);
  m_errorLabel->setVisible(!err.isEmpty());
  if (auto* okBtn = m_buttons->button(QDialogButtonBox::Ok))
  {
    okBtn->setEnabled(err.isEmpty());
  }
}

NewEntityDialog::NewEntityDialog(
  const std::vector<std::string>& availableBases, QWidget* parent)
  : QDialog{parent}
{
  setWindowTitle(tr("New Entity Class"));
  setMinimumWidth(380);

  auto existingNames = QStringList{};
  existingNames.reserve(static_cast<qsizetype>(availableBases.size()));
  for (const auto& base : availableBases)
  {
    existingNames.push_back(QString::fromStdString(base).toLower());
  }
  setProperty("existingClassNames", existingNames);

  m_nameEdit = new QLineEdit{QStringLiteral("monster_custom"), this};
  m_kindCombo = new QComboBox{this};
  m_kindCombo->addItem(tr("PointClass"), static_cast<int>(mdl::BlueprintClassKind::Point));
  m_kindCombo->addItem(tr("SolidClass"), static_cast<int>(mdl::BlueprintClassKind::Solid));
  m_kindCombo->addItem(tr("BaseClass"), static_cast<int>(mdl::BlueprintClassKind::Base));

  m_basePicker = new SearchablePickerCombo{this};
  m_basePicker->setPlaceholderText(tr("Optional base class..."));
  auto items = std::make_shared<std::vector<PickerItem>>();
  items->reserve(availableBases.size());
  for (const auto& base : availableBases)
  {
    items->push_back(PickerItem{
      .value = QString::fromStdString(base),
      .detail = {},
      .section = {},
      .searchKey = QString::fromStdString(base),
      .enabled = true,
    });
  }
  m_basePicker->setItems(std::move(items));

  m_errorLabel = new QLabel{this};
  m_errorLabel->setWordWrap(true);
  setErrorStyle(m_errorLabel);

  m_buttons =
    new QDialogButtonBox{QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this};

  auto* form = new QFormLayout{};
  form->addRow(tr("Class name"), m_nameEdit);
  form->addRow(tr("Kind"), m_kindCombo);
  form->addRow(tr("Base class"), m_basePicker);

  auto* layout = new QVBoxLayout{this};
  layout->addLayout(form);
  layout->addWidget(m_errorLabel);
  layout->addWidget(m_buttons);

  connect(m_nameEdit, &QLineEdit::textChanged, this, &NewEntityDialog::updateValidation);
  connect(m_buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
  connect(m_buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

  updateValidation();
}

NewEntityResult NewEntityDialog::result() const
{
  return NewEntityResult{
    .name = m_nameEdit->text().trimmed().toStdString(),
    .kind = static_cast<mdl::BlueprintClassKind>(m_kindCombo->currentData().toInt()),
    .baseClass = m_basePicker->text().trimmed().toStdString(),
  };
}

void NewEntityDialog::updateValidation()
{
  const auto trimmedQ = m_nameEdit->text().trimmed();
  const auto errOpt = mdl::validateEntityName(trimmedQ.toStdString());
  auto err = errOpt ? QString::fromStdString(*errOpt) : QString{};
  if (err.isEmpty())
  {
    const auto existingNames = property("existingClassNames").toStringList();
    if (existingNames.contains(trimmedQ.toLower()))
    {
      err = tr("An entity with this name already exists.");
    }
  }
  m_errorLabel->setText(err);
  m_errorLabel->setVisible(!err.isEmpty());
  if (auto* okBtn = m_buttons->button(QDialogButtonBox::Ok))
  {
    okBtn->setEnabled(err.isEmpty());
  }
}

CloneEntityDialog::CloneEntityDialog(
  const std::string& sourceEntityName,
  const std::vector<mdl::DiscoveredCollection>& userCollections,
  QWidget* parent)
  : QDialog{parent}
{
  setWindowTitle(tr("Clone Entity Class"));
  setMinimumWidth(400);

  auto existingNames = QStringList{};
  existingNames.push_back(QString::fromStdString(sourceEntityName).toLower());
  if (const auto* win = qobject_cast<EntityEditorWindow*>(parent);
      win && win->controller())
  {
    for (const auto& name : win->controller()->availableClassNames())
    {
      existingNames.push_back(QString::fromStdString(name).toLower());
    }
  }
  setProperty("existingClassNames", existingNames);

  m_nameEdit =
    new QLineEdit{QString::fromStdString(sourceEntityName + "_custom"), this};

  m_targetCollectionCombo = new QComboBox{this};
  for (const auto& col : userCollections)
  {
    if (!col.readOnly)
    {
      m_targetCollectionCombo->addItem(
        QString::fromStdString(col.displayName), pathAsGenericQString(col.path));
    }
  }
  m_targetCollectionCombo->addItem(tr("(Keep current collection / choose on Save)"), QString{});

  m_copyDefCheck = new QCheckBox{tr("Merge engine .def fields and defaults"), this};
  m_copyDefCheck->setChecked(true);

  m_errorLabel = new QLabel{this};
  m_errorLabel->setWordWrap(true);
  setErrorStyle(m_errorLabel);

  m_buttons =
    new QDialogButtonBox{QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this};

  auto* form = new QFormLayout{};
  form->addRow(tr("Source"), new QLabel{QString::fromStdString(sourceEntityName), this});
  form->addRow(tr("New name"), m_nameEdit);
  form->addRow(tr("Target collection"), m_targetCollectionCombo);
  form->addRow(QString{}, m_copyDefCheck);

  auto* layout = new QVBoxLayout{this};
  layout->addLayout(form);
  layout->addWidget(m_errorLabel);
  layout->addWidget(m_buttons);

  connect(m_nameEdit, &QLineEdit::textChanged, this, &CloneEntityDialog::updateValidation);
  connect(m_buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
  connect(m_buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

  updateValidation();
}

CloneEntityResult CloneEntityDialog::result() const
{
  return CloneEntityResult{
    .newName = m_nameEdit->text().trimmed().toStdString(),
    .targetCollectionPath =
      pathFromQString(m_targetCollectionCombo->currentData().toString()),
    .copyDefFields = m_copyDefCheck->isChecked(),
  };
}

void CloneEntityDialog::updateValidation()
{
  const auto trimmedQ = m_nameEdit->text().trimmed();
  const auto errOpt = mdl::validateEntityName(trimmedQ.toStdString());
  auto err = errOpt ? QString::fromStdString(*errOpt) : QString{};
  if (err.isEmpty())
  {
    const auto existingNames = property("existingClassNames").toStringList();
    if (existingNames.contains(trimmedQ.toLower()))
    {
      err = tr("An entity with this name already exists.");
    }
  }
  m_errorLabel->setText(err);
  m_errorLabel->setVisible(!err.isEmpty());
  if (auto* okBtn = m_buttons->button(QDialogButtonBox::Ok))
  {
    okBtn->setEnabled(err.isEmpty());
  }
}

SaveToUserCollectionDialog::SaveToUserCollectionDialog(
  const std::filesystem::path& readOnlyCollectionPath,
  const std::vector<mdl::DiscoveredCollection>& userCollections,
  QWidget* parent)
  : QDialog{parent}
{
  setWindowTitle(tr("Save to User Collection"));
  setMinimumWidth(420);

  auto* infoLabel = new QLabel{
    tr("'%1' is read-only. Choose a writable User collection to save this entity into:")
      .arg(pathAsQString(readOnlyCollectionPath.filename())),
    this};
  infoLabel->setWordWrap(true);

  m_choiceCombo = new QComboBox{this};
  for (const auto& col : userCollections)
  {
    if (!col.readOnly)
    {
      m_choiceCombo->addItem(
        QString::fromStdString(col.displayName), pathAsGenericQString(col.path));
    }
  }
  m_choiceCombo->addItem(tr("+ Create new User collection..."), QStringLiteral("__new__"));

  m_newNameEdit = new QLineEdit{QStringLiteral("custom_entities.fgd"), this};
  m_newModeCombo = new QComboBox{this};
  m_newModeCombo->addItem(
    tr("Overlay (@include read-only collection)"),
    static_cast<int>(mdl::NewCollectionMode::Overlay));
  m_newModeCombo->addItem(
    tr("Standalone Fork"), static_cast<int>(mdl::NewCollectionMode::StandaloneFork));

  m_errorLabel = new QLabel{this};
  m_errorLabel->setWordWrap(true);
  setErrorStyle(m_errorLabel);

  m_buttons =
    new QDialogButtonBox{QDialogButtonBox::Save | QDialogButtonBox::Cancel, this};

  auto* form = new QFormLayout{};
  form->addRow(tr("Target"), m_choiceCombo);
  form->addRow(tr("New file name"), m_newNameEdit);
  form->addRow(tr("New mode"), m_newModeCombo);

  auto* layout = new QVBoxLayout{this};
  layout->addWidget(infoLabel);
  layout->addLayout(form);
  layout->addWidget(m_errorLabel);
  layout->addWidget(m_buttons);

  connect(
    m_choiceCombo,
    QOverload<int>::of(&QComboBox::currentIndexChanged),
    this,
    &SaveToUserCollectionDialog::updateValidation);
  connect(
    m_newNameEdit,
    &QLineEdit::textChanged,
    this,
    &SaveToUserCollectionDialog::updateValidation);
  connect(m_buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
  connect(m_buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

  updateValidation();
}

SaveToUserCollectionResult SaveToUserCollectionDialog::result() const
{
  const auto choiceData = m_choiceCombo->currentData().toString();
  const auto isNew = choiceData == QStringLiteral("__new__");
  auto newName = m_newNameEdit->text().trimmed();
  if (isNew && !newName.endsWith(QStringLiteral(".fgd"), Qt::CaseInsensitive))
  {
    newName += QStringLiteral(".fgd");
  }
  return SaveToUserCollectionResult{
    .createNew = isNew,
    .existingCollectionPath = isNew ? std::filesystem::path{} : pathFromQString(choiceData),
    .newCollectionFileName = newName,
    .newCollectionMode =
      static_cast<mdl::NewCollectionMode>(m_newModeCombo->currentData().toInt()),
  };
}

void SaveToUserCollectionDialog::updateValidation()
{
  const auto isNew = m_choiceCombo->currentData().toString() == QStringLiteral("__new__");
  m_newNameEdit->setEnabled(isNew);
  m_newModeCombo->setEnabled(isNew);

  QString err;
  if (isNew)
  {
    const auto name = m_newNameEdit->text().trimmed();
    if (name.isEmpty())
    {
      err = tr("Enter a file name for the new User collection.");
    }
    else if (name.contains('/') || name.contains('\\') || name.contains(".."))
    {
      err = tr("File name must not contain path separators.");
    }
    else if (hasInvalidFilenameChars(name))
    {
      err = tr("File name contains invalid characters (< > : \" | ? *).");
    }
  }

  m_errorLabel->setText(err);
  m_errorLabel->setVisible(!err.isEmpty());
  if (auto* saveBtn = m_buttons->button(QDialogButtonBox::Save))
  {
    saveBtn->setEnabled(err.isEmpty());
  }
}

} // namespace tb::ui
