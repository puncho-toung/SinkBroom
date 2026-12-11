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

#include "mdl/HotspotSheet.h"

#include <filesystem>
#include <string>

class QComboBox;
class QDialogButtonBox;
class QLineEdit;
class QListWidget;
class QRadioButton;
class QSlider;
class QStackedWidget;

namespace tb::ui
{
class AppController;
class MapDocument;
class MaterialBrowser;

enum class TextureDocStartAction
{
  CreateSingleSource,
  CreateMultiSource,
  EditExisting,
  OpenMaterialAssembler,
};

struct TextureDocStartChoice
{
  TextureDocStartAction action = TextureDocStartAction::CreateSingleSource;
  std::string baseMaterialName;
  mdl::HotspotLayoutPreset layoutPreset = mdl::HotspotLayoutPreset::L2048x2048;
  std::filesystem::path existingSheetPath;
};

/**
 * Startup dialog opened when launching TextureDoc from the vertical side toolbar:
 * Create new (with Single-source / Multi-source slider and Face-inspector-style material
 * browser) or Edit existing (searchable saved `.hotspot` list).
 */
class TextureDocStartDialog : public QDialog
{
  Q_OBJECT
private:
  AppController& m_appController;
  MapDocument& m_document;

  QRadioButton* m_createRadio = nullptr;
  QRadioButton* m_editRadio = nullptr;
  QRadioButton* m_materialAssemblerRadio = nullptr;
  QStackedWidget* m_modeStack = nullptr;

  // Create New page
  QSlider* m_sourceModeSlider = nullptr;
  QStackedWidget* m_createSubStack = nullptr;
  MaterialBrowser* m_materialBrowser = nullptr;
  QComboBox* m_multiLayoutCombo = nullptr;
  std::string m_selectedMaterial;

  // Edit Existing page
  QLineEdit* m_sheetFilter = nullptr;
  QListWidget* m_sheetList = nullptr;

  QDialogButtonBox* m_buttons = nullptr;

public:
  TextureDocStartDialog(
    AppController& appController, MapDocument& document, QWidget* parent = nullptr);

  TextureDocStartChoice choice() const;

private:
  void createGui();
  void populateExistingSheets();
  void updateOkState();
};

} // namespace tb::ui
