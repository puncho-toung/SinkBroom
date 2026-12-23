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

#include "ui/SaveHotspotDialog.h"

#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QVBoxLayout>

#include "mdl/HotspotSheet.h"
#include "ui/HotspotEditorRegistry.h"
#include "ui/QPathUtils.h"
#include "ui/ViewConstants.h"

#include "kd/string_format.h"
#include "kd/string_utils.h"

#include <set>
#include <system_error>

namespace tb::ui
{

SaveHotspotDialog::SaveHotspotDialog(
  const mdl::HotspotLibrary& library,
  const mdl::SaveHotspotOptions& initialOptions,
  const QWidget* ignoreOpenWindow,
  QWidget* parent)
  : QDialog{parent}
  , m_library{library}
  , m_ignoreOpenWindow{ignoreOpenWindow}
{
  setWindowTitle(tr("Save Hotspot Sheet"));
  setMinimumWidth(420);
  createGui(initialOptions);
  updateValidation();
}

void SaveHotspotDialog::createGui(const mdl::SaveHotspotOptions& initialOptions)
{
  m_nameEdit = new QLineEdit{QString::fromStdString(initialOptions.name)};
  m_nameEdit->setPlaceholderText(tr("Sheet name"));

  const auto rootOpt = m_library.writeRoot();
  const auto rootDir = rootOpt ? m_library.writeRootFor(*rootOpt) : std::filesystem::path{};
  m_rootLabel = new QLabel{
    rootDir.empty() ? tr("(No hotspot folder configured)") : pathAsQString(rootDir)};
  m_rootLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
  m_rootLabel->setWordWrap(true);

  m_categoryCombo = new QComboBox{};
  m_categoryCombo->setEditable(true);
  m_categoryCombo->addItem("");
  auto categories = std::set<std::string>{};
  if (!rootDir.empty())
  {
    for (const auto& dir : m_library.directories())
    {
      auto ec = std::error_code{};
      const auto rel = std::filesystem::relative(dir, rootDir, ec);
      if (!ec && !rel.empty() && rel != ".")
      {
        const auto u8 = rel.generic_u8string();
        categories.insert(std::string{u8.begin(), u8.end()});
      }
    }
  }
  for (const auto& cat : categories)
  {
    m_categoryCombo->addItem(QString::fromStdString(cat));
  }
  if (!initialOptions.category.empty())
  {
    const auto u8 = initialOptions.category.generic_u8string();
    m_categoryCombo->setCurrentText(QString::fromStdString(std::string{u8.begin(), u8.end()}));
  }

  auto tagsJoined = QString{};
  for (size_t i = 0; i < initialOptions.tags.size(); ++i)
  {
    if (i > 0)
    {
      tagsJoined += "; ";
    }
    tagsJoined += QString::fromStdString(initialOptions.tags[i]);
  }
  m_tagsEdit = new QLineEdit{tagsJoined};
  m_tagsEdit->setPlaceholderText(tr("Optional tags separated by ';'"));

  m_descriptionEdit = new QPlainTextEdit{};
  m_descriptionEdit->setMaximumHeight(72);
  m_descriptionEdit->setPlainText(QString::fromStdString(initialOptions.description));
  m_descriptionCounter = new QLabel{};

  const bool lightSurface = palette().color(QPalette::Window).lightness() >= 128;
  m_errorLabel = new QLabel{};
  m_errorLabel->setWordWrap(true);
  m_errorLabel->setStyleSheet(
    lightSurface ? QStringLiteral("color: #9B1C26;") : QStringLiteral("color: #d9534f;"));

  auto* form = new QFormLayout{};
  form->addRow(tr("Name"), m_nameEdit);
  form->addRow(tr("Folder"), m_rootLabel);
  form->addRow(tr("Category"), m_categoryCombo);
  form->addRow(tr("Tags"), m_tagsEdit);
  form->addRow(tr("Description"), m_descriptionEdit);
  form->addRow("", m_descriptionCounter);

  m_buttons = new QDialogButtonBox{QDialogButtonBox::Save | QDialogButtonBox::Cancel};
  connect(m_buttons, &QDialogButtonBox::accepted, this, &SaveHotspotDialog::accept);
  connect(m_buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

  connect(m_nameEdit, &QLineEdit::textChanged, this, &SaveHotspotDialog::updateValidation);
  connect(
    m_categoryCombo,
    &QComboBox::currentTextChanged,
    this,
    &SaveHotspotDialog::updateValidation);
  connect(
    m_descriptionEdit,
    &QPlainTextEdit::textChanged,
    this,
    &SaveHotspotDialog::updateValidation);

  auto* layout = new QVBoxLayout{};
  layout->setContentsMargins(
    LayoutConstants::WideHMargin,
    LayoutConstants::WideVMargin,
    LayoutConstants::WideHMargin,
    LayoutConstants::WideVMargin);
  layout->setSpacing(LayoutConstants::MediumVMargin);
  layout->addLayout(form);
  layout->addWidget(m_errorLabel);
  layout->addWidget(m_buttons);
  setLayout(layout);
}

mdl::SaveHotspotOptions SaveHotspotDialog::options() const
{
  auto opts = mdl::SaveHotspotOptions{};
  opts.name = m_nameEdit->text().trimmed().toStdString();
  const auto catText = m_categoryCombo->currentText().trimmed();
  if (!catText.isEmpty())
  {
    opts.category = pathFromQString(catText);
  }
  for (const auto& raw : kdl::str_split(m_tagsEdit->text().toStdString(), ";"))
  {
    auto trimmed = kdl::str_trim(raw);
    if (!trimmed.empty())
    {
      opts.tags.push_back(std::move(trimmed));
    }
  }
  opts.description =
    mdl::foldHotspotDescription(m_descriptionEdit->toPlainText().toStdString());
  return opts;
}

void SaveHotspotDialog::updateValidation()
{
  const auto desc = m_descriptionEdit->toPlainText();
  const auto descLen = static_cast<size_t>(desc.size());
  m_descriptionCounter->setText(
    tr("%1 / %2 characters").arg(descLen).arg(mdl::HotspotDescriptionMaxLength));

  const auto opts = options();
  const auto pathRes = mdl::hotspotFilePath(m_library, opts);
  auto errorMsg = QString{};
  if (pathRes.is_error())
  {
    errorMsg = QString::fromStdString(std::get<Error>(pathRes.error()).msg);
  }
  else if (HotspotEditorRegistry::instance().isSheetOpen(
             pathRes.value(), m_ignoreOpenWindow))
  {
    errorMsg = tr("This hotspot sheet is currently open in another TextureDoc window.");
  }

  m_errorLabel->setText(errorMsg);
  m_errorLabel->setVisible(!errorMsg.isEmpty());
  if (auto* saveBtn = m_buttons->button(QDialogButtonBox::Save))
  {
    saveBtn->setEnabled(errorMsg.isEmpty());
  }
}

void SaveHotspotDialog::accept()
{
  const auto opts = options();
  const auto pathRes = mdl::hotspotFilePath(m_library, opts);
  if (pathRes.is_error())
  {
    updateValidation();
    return;
  }

  if (HotspotEditorRegistry::instance().isSheetOpen(pathRes.value(), m_ignoreOpenWindow))
  {
    updateValidation();
    return;
  }

  auto ec = std::error_code{};
  if (std::filesystem::exists(pathRes.value(), ec) && !ec)
  {
    const auto answer = QMessageBox::question(
      this,
      tr("Overwrite Hotspot Sheet"),
      tr("'%1' already exists. Overwrite it?").arg(pathAsQString(pathRes.value())),
      QMessageBox::Yes | QMessageBox::No,
      QMessageBox::No);
    if (answer != QMessageBox::Yes)
    {
      return;
    }
  }

  QDialog::accept();
}

} // namespace tb::ui
