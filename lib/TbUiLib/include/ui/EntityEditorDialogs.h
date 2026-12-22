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

#include <QDialog>
#include <QString>

#include "mdl/EntityBlueprint.h"
#include "mdl/EntityEditorPaths.h"
#include "mdl/EntityFgdWriter.h"

#include <filesystem>
#include <vector>

class QCheckBox;
class QComboBox;
class QDialogButtonBox;
class QLabel;
class QLineEdit;

namespace tb::ui
{
class SearchablePickerCombo;

struct NewCollectionResult
{
  QString fileName;
  mdl::NewCollectionMode mode = mdl::NewCollectionMode::Overlay;
  std::filesystem::path sourceCollectionPath;
};

class NewCollectionDialog : public QDialog
{
  Q_OBJECT
private:
  QLineEdit* m_nameEdit = nullptr;
  QComboBox* m_modeCombo = nullptr;
  QComboBox* m_sourceCombo = nullptr;
  QLabel* m_errorLabel = nullptr;
  QDialogButtonBox* m_buttons = nullptr;

public:
  NewCollectionDialog(
    const std::vector<mdl::DiscoveredCollection>& existingCollections,
    const std::filesystem::path& defaultSourcePath,
    mdl::NewCollectionMode defaultMode = mdl::NewCollectionMode::Overlay,
    QWidget* parent = nullptr);

  NewCollectionResult result() const;

private:
  void updateValidation();
};

struct NewEntityResult
{
  std::string name;
  mdl::BlueprintClassKind kind = mdl::BlueprintClassKind::Point;
  std::string baseClass;
};

class NewEntityDialog : public QDialog
{
  Q_OBJECT
private:
  QLineEdit* m_nameEdit = nullptr;
  QComboBox* m_kindCombo = nullptr;
  SearchablePickerCombo* m_basePicker = nullptr;
  QLabel* m_errorLabel = nullptr;
  QDialogButtonBox* m_buttons = nullptr;

public:
  explicit NewEntityDialog(
    const std::vector<std::string>& availableBases, QWidget* parent = nullptr);

  NewEntityResult result() const;

private:
  void updateValidation();
};

struct CloneEntityResult
{
  std::string newName;
  std::filesystem::path targetCollectionPath;
  bool copyDefFields = true;
};

class CloneEntityDialog : public QDialog
{
  Q_OBJECT
private:
  QLineEdit* m_nameEdit = nullptr;
  QComboBox* m_targetCollectionCombo = nullptr;
  QCheckBox* m_copyDefCheck = nullptr;
  QLabel* m_errorLabel = nullptr;
  QDialogButtonBox* m_buttons = nullptr;

public:
  CloneEntityDialog(
    const std::string& sourceEntityName,
    const std::vector<mdl::DiscoveredCollection>& userCollections,
    QWidget* parent = nullptr);

  CloneEntityResult result() const;

private:
  void updateValidation();
};

struct SaveToUserCollectionResult
{
  bool createNew = false;
  std::filesystem::path existingCollectionPath;
  QString newCollectionFileName;
  mdl::NewCollectionMode newCollectionMode = mdl::NewCollectionMode::Overlay;
};

class SaveToUserCollectionDialog : public QDialog
{
  Q_OBJECT
private:
  QComboBox* m_choiceCombo = nullptr;
  QLineEdit* m_newNameEdit = nullptr;
  QComboBox* m_newModeCombo = nullptr;
  QLabel* m_errorLabel = nullptr;
  QDialogButtonBox* m_buttons = nullptr;

public:
  SaveToUserCollectionDialog(
    const std::filesystem::path& readOnlyCollectionPath,
    const std::vector<mdl::DiscoveredCollection>& userCollections,
    QWidget* parent = nullptr);

  SaveToUserCollectionResult result() const;

private:
  void updateValidation();
};

} // namespace tb::ui
