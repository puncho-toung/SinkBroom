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

#include "mdl/HotspotLibrary.h"

#include <optional>
#include <string>
#include <vector>

class QComboBox;
class QDialogButtonBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;

namespace tb::ui
{

/**
 * Save dialog for `.hotspot` sheets (mirrors SavePrefabDialog's metadata fields: Name,
 * Folder/Category, Tags, Description with 300-char counter, overwrite warning, and open-
 * sheet guard against HotspotEditorRegistry).
 */
class SaveHotspotDialog : public QDialog
{
  Q_OBJECT
private:
  const mdl::HotspotLibrary& m_library;
  const QWidget* m_ignoreOpenWindow = nullptr;

  QLineEdit* m_nameEdit = nullptr;
  QLabel* m_rootLabel = nullptr;
  QComboBox* m_categoryCombo = nullptr;
  QLineEdit* m_tagsEdit = nullptr;
  QPlainTextEdit* m_descriptionEdit = nullptr;
  QLabel* m_descriptionCounter = nullptr;
  QLabel* m_errorLabel = nullptr;
  QDialogButtonBox* m_buttons = nullptr;

public:
  SaveHotspotDialog(
    const mdl::HotspotLibrary& library,
    const mdl::SaveHotspotOptions& initialOptions,
    const QWidget* ignoreOpenWindow = nullptr,
    QWidget* parent = nullptr);

  mdl::SaveHotspotOptions options() const;

private:
  void createGui(const mdl::SaveHotspotOptions& initialOptions);
  void updateValidation();
  void accept() override;
};

} // namespace tb::ui
