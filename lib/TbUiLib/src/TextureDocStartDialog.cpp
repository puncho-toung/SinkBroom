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

#include "ui/TextureDocStartDialog.h"

#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QRadioButton>
#include <QSlider>
#include <QStackedWidget>
#include <QVBoxLayout>

#include "gl/Material.h"
#include "mdl/HotspotLibrary.h"
#include "mdl/Map.h"
#include "ui/AppController.h"
#include "ui/MapDocument.h"
#include "ui/MaterialBrowser.h"
#include "ui/MaterialBrowserScope.h"
#include "ui/QPathUtils.h"
#include "ui/ViewConstants.h"

#include "kd/string_compare.h"

namespace tb::ui
{

TextureDocStartDialog::TextureDocStartDialog(
  AppController& appController, MapDocument& document, QWidget* parent)
  : QDialog{parent}
  , m_appController{appController}
  , m_document{document}
{
  setWindowTitle(tr("TextureDoc"));
  resize(760, 560);
  createGui();
  populateExistingSheets();
  updateOkState();
}

void TextureDocStartDialog::createGui()
{
  m_createRadio = new QRadioButton{tr("Create new hotspot sheet")};
  m_editRadio = new QRadioButton{tr("Edit existing hotspot sheet")};
  m_materialAssemblerRadio = new QRadioButton{tr("Material Assembler")};
  m_materialAssemblerRadio->setObjectName("TextureDocStartDialog_MaterialAssemblerRadio");
  m_createRadio->setChecked(true);

  auto* topRadioLayout = new QHBoxLayout{};
  topRadioLayout->addWidget(m_createRadio);
  topRadioLayout->addWidget(m_editRadio);
  topRadioLayout->addWidget(m_materialAssemblerRadio);
  topRadioLayout->addStretch();

  // --- Create New page ---
  auto* createPage = new QWidget{};
  auto* createLayout = new QVBoxLayout{createPage};
  createLayout->setContentsMargins(0, 0, 0, 0);

  auto* sliderRow = new QHBoxLayout{};
  auto* singleLabel = new QLabel{tr("Single-source material")};
  auto* multiLabel = new QLabel{tr("Multi-source stitch")};
  m_sourceModeSlider = new QSlider{Qt::Horizontal};
  m_sourceModeSlider->setRange(0, 1);
  m_sourceModeSlider->setFixedWidth(54);
  m_sourceModeSlider->setValue(0);
  m_sourceModeSlider->setToolTip(tr(
    "Single-source: define regions on one base material.\n"
    "Multi-source: open a companion material browser and stitch multiple textures top-to-bottom."));
  sliderRow->addWidget(singleLabel);
  sliderRow->addWidget(m_sourceModeSlider);
  sliderRow->addWidget(multiLabel);
  sliderRow->addStretch();
  createLayout->addLayout(sliderRow);

  m_createSubStack = new QStackedWidget{};

  // Single-source: copy of Face Inspector's material browser
  auto* singlePage = new QWidget{};
  auto* singleLayout = new QVBoxLayout{singlePage};
  singleLayout->setContentsMargins(0, 0, 0, 0);
  m_materialBrowser =
    new MaterialBrowser{m_appController, m_document, MaterialBrowserScope::Regular};
  if (const auto* cur = m_materialBrowser->selectedMaterial())
  {
    m_selectedMaterial = cur->name();
  }
  else
  {
    m_selectedMaterial = m_document.map().currentMaterialName();
  }
  connect(
    m_materialBrowser,
    &MaterialBrowser::materialSelected,
    this,
    [this](const gl::Material* mat) {
      m_selectedMaterial = mat ? mat->name() : std::string{};
      updateOkState();
    });
  connect(
    m_materialBrowser,
    &MaterialBrowser::materialActivated,
    this,
    [this](const gl::Material* mat) {
      m_selectedMaterial = mat ? mat->name() : std::string{};
      updateOkState();
      if (m_buttons->button(QDialogButtonBox::Ok)->isEnabled())
      {
        accept();
      }
    });
  singleLayout->addWidget(m_materialBrowser, 1);
  m_createSubStack->addWidget(singlePage);

  // Multi-source: choose initial layout; opens companion browser beside TextureDoc
  auto* multiPage = new QWidget{};
  auto* multiLayout = new QVBoxLayout{multiPage};
  auto* multiInfo = new QLabel{tr(
    "Multi-source mode opens a companion Material Browser beside TextureDoc.\n"
    "Double-click, drag onto the canvas, or click '+ Add Selected' to add materials\n"
    "to 64-texel snapped regions automatically.")};
  multiInfo->setWordWrap(true);
  m_multiLayoutCombo = new QComboBox{};
  m_multiLayoutCombo->addItem(
    tr("2048 x 2048 (Default)"), static_cast<int>(mdl::HotspotLayoutPreset::L2048x2048));
  m_multiLayoutCombo->addItem(
    tr("2048 x 1024"), static_cast<int>(mdl::HotspotLayoutPreset::L2048x1024));
  m_multiLayoutCombo->addItem(
    tr("1024 x 2048"), static_cast<int>(mdl::HotspotLayoutPreset::L1024x2048));
  m_multiLayoutCombo->addItem(
    tr("4096 x 4096"), static_cast<int>(mdl::HotspotLayoutPreset::L4096x4096));
  m_multiLayoutCombo->addItem(
    tr("4096 x 2048"), static_cast<int>(mdl::HotspotLayoutPreset::L4096x2048));
  m_multiLayoutCombo->addItem(
    tr("2048 x 4096"), static_cast<int>(mdl::HotspotLayoutPreset::L2048x4096));

  auto* multiForm = new QFormLayout{};
  multiForm->addRow(tr("Sheet Layout"), m_multiLayoutCombo);
  multiLayout->addWidget(multiInfo);
  multiLayout->addLayout(multiForm);
  multiLayout->addStretch();
  m_createSubStack->addWidget(multiPage);

  createLayout->addWidget(m_createSubStack, 1);

  // --- Edit Existing page ---
  auto* editPage = new QWidget{};
  auto* editLayout = new QVBoxLayout{editPage};
  editLayout->setContentsMargins(0, 0, 0, 0);
  m_sheetFilter = new QLineEdit{};
  m_sheetFilter->setPlaceholderText(tr("Filter saved hotspot sheets by name, tag, or material..."));
  m_sheetFilter->setClearButtonEnabled(true);
  m_sheetList = new QListWidget{};
  connect(
    m_sheetFilter,
    &QLineEdit::textChanged,
    this,
    &TextureDocStartDialog::populateExistingSheets);
  connect(
    m_sheetList,
    &QListWidget::currentRowChanged,
    this,
    [this](int) { updateOkState(); });
  connect(
    m_sheetList,
    &QListWidget::itemDoubleClicked,
    this,
    [this](QListWidgetItem*) {
      if (m_buttons->button(QDialogButtonBox::Ok)->isEnabled())
      {
        accept();
      }
    });
  editLayout->addWidget(m_sheetFilter);
  editLayout->addWidget(m_sheetList, 1);

  // --- Material Assembler page ---
  auto* maPage = new QWidget{};
  auto* maLayout = new QVBoxLayout{maPage};
  auto* maInfo = new QLabel{tr(
    "Assemble new PBR (Base Color, Normal, RMAO/RMAOD, Emissive) or Legacy Specular "
    "Doom 3 / RBDOOM-3-BFG materials.\n\n"
    "• Drag & drop images directly into the editor viewport or Material Assembler\n"
    "• Pack Roughness (R), Metallic (G), AO (B), and optional Height/Displacement (A)\n"
    "• Apply per-component destructive filters and preview on a lit Sphere or Flat Quad\n"
    "• Save auto-named baked PNGs + .mtr and immediately reload materials in TrenchBroom")};
  maInfo->setWordWrap(true);
  maLayout->addWidget(maInfo);
  maLayout->addStretch(1);

  m_modeStack = new QStackedWidget{};
  m_modeStack->addWidget(createPage);
  m_modeStack->addWidget(editPage);
  m_modeStack->addWidget(maPage);

  m_buttons = new QDialogButtonBox{QDialogButtonBox::Ok | QDialogButtonBox::Cancel};
  m_buttons->button(QDialogButtonBox::Ok)->setText(tr("Open in TextureDoc"));
  connect(m_buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
  connect(m_buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

  connect(m_createRadio, &QRadioButton::toggled, this, [this](const bool checked) {
    if (checked)
    {
      m_modeStack->setCurrentIndex(0);
      updateOkState();
    }
  });
  connect(m_editRadio, &QRadioButton::toggled, this, [this](const bool checked) {
    if (checked)
    {
      m_modeStack->setCurrentIndex(1);
      populateExistingSheets();
      updateOkState();
    }
  });
  connect(
    m_materialAssemblerRadio, &QRadioButton::toggled, this, [this](const bool checked) {
      if (checked)
      {
        m_modeStack->setCurrentIndex(2);
        updateOkState();
      }
    });
  connect(m_sourceModeSlider, &QSlider::valueChanged, this, [this](const int val) {
    m_createSubStack->setCurrentIndex(val);
    updateOkState();
  });

  auto* mainLayout = new QVBoxLayout{};
  mainLayout->setContentsMargins(
    LayoutConstants::WideHMargin,
    LayoutConstants::WideVMargin,
    LayoutConstants::WideHMargin,
    LayoutConstants::WideVMargin);
  mainLayout->setSpacing(LayoutConstants::MediumVMargin);
  mainLayout->addLayout(topRadioLayout);
  mainLayout->addWidget(m_modeStack, 1);
  mainLayout->addWidget(m_buttons);
  setLayout(mainLayout);
}

void TextureDocStartDialog::populateExistingSheets()
{
  m_sheetList->clear();
  const auto filter = m_sheetFilter->text().trimmed().toStdString();
  auto& lib = m_document.map().hotspotLibrary();
  lib.processPendingResults();

  for (const auto& entry : lib.entries())
  {
    if (!entry->isValid())
    {
      continue;
    }
    const auto mats = mdl::allSheetMaterials(entry->sheet);
    auto searchable = entry->sheet.name + " " + entry->relativePathString;
    for (const auto& t : entry->sheet.tags)
    {
      searchable += " tag:" + t;
    }
    for (const auto& m : mats)
    {
      searchable += " " + m;
    }

    if (!filter.empty() && !kdl::ci::str_contains(searchable, filter))
    {
      continue;
    }

    const auto label = QString{"%1  (%2, %3 regions, %4x%5)"}
                         .arg(QString::fromStdString(entry->sheet.name))
                         .arg(QString::fromStdString(entry->relativePathString))
                         .arg(entry->sheet.islands.size())
                         .arg(entry->sheet.imageWidth)
                         .arg(entry->sheet.imageHeight);
    auto* item = new QListWidgetItem{label};
    item->setData(Qt::UserRole, pathAsQString(entry->absolutePath));
    m_sheetList->addItem(item);
  }

  if (m_sheetList->count() > 0 && !m_sheetList->currentItem())
  {
    m_sheetList->setCurrentRow(0);
  }
}

void TextureDocStartDialog::updateOkState()
{
  bool canOpen = false;
  if (m_createRadio->isChecked())
  {
    if (m_sourceModeSlider->value() == 0)
    {
      canOpen = !m_selectedMaterial.empty();
    }
    else
    {
      canOpen = true;
    }
  }
  else if (m_materialAssemblerRadio && m_materialAssemblerRadio->isChecked())
  {
    canOpen = true;
  }
  else
  {
    canOpen = m_sheetList->currentItem() != nullptr;
  }

  if (auto* okBtn = m_buttons->button(QDialogButtonBox::Ok))
  {
    okBtn->setEnabled(canOpen);
  }
}

TextureDocStartChoice TextureDocStartDialog::choice() const
{
  auto c = TextureDocStartChoice{};
  if (m_createRadio->isChecked())
  {
    if (m_sourceModeSlider->value() == 0)
    {
      c.action = TextureDocStartAction::CreateSingleSource;
      c.baseMaterialName = m_selectedMaterial;
    }
    else
    {
      c.action = TextureDocStartAction::CreateMultiSource;
      c.layoutPreset =
        static_cast<mdl::HotspotLayoutPreset>(m_multiLayoutCombo->currentData().toInt());
    }
  }
  else if (m_materialAssemblerRadio && m_materialAssemblerRadio->isChecked())
  {
    c.action = TextureDocStartAction::OpenMaterialAssembler;
  }
  else
  {
    c.action = TextureDocStartAction::EditExisting;
    if (const auto* item = m_sheetList->currentItem())
    {
      c.existingSheetPath = pathFromQString(item->data(Qt::UserRole).toString());
    }
  }
  return c;
}

} // namespace tb::ui
