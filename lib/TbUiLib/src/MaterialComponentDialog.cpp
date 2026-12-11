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

#include "ui/MaterialComponentDialog.h"

#include <QButtonGroup>
#include <QDialogButtonBox>
#include <QHBoxLayout>
#include <QImage>
#include <QLabel>
#include <QPixmap>
#include <QPushButton>
#include <QRadioButton>
#include <QVBoxLayout>

#include "ui/QPathUtils.h"
#include "ui/ViewConstants.h"

namespace tb::ui
{

MaterialComponentDialog::MaterialComponentDialog(
  const std::filesystem::path& filePath,
  const img::Image* previewImage,
  QWidget* parent)
  : QDialog{parent}
{
  setWindowTitle(tr("Which PBR Component?"));
  setModal(true);
  setMinimumWidth(420);

  auto* headerLayout = new QHBoxLayout{};
  if (
    previewImage && previewImage->width > 0 && previewImage->height > 0
    && previewImage->pixels.size() >= previewImage->width * previewImage->height * 4)
  {
    auto qimg = QImage{
      previewImage->pixels.data(),
      static_cast<int>(previewImage->width),
      static_cast<int>(previewImage->height),
      static_cast<int>(previewImage->width * 4),
      QImage::Format_RGBA8888};
    auto* thumb = new QLabel{this};
    thumb->setFixedSize(72, 72);
    thumb->setAlignment(Qt::AlignCenter);
    thumb->setPixmap(QPixmap::fromImage(qimg).scaled(
      72, 72, Qt::KeepAspectRatio, Qt::SmoothTransformation));
    headerLayout->addWidget(thumb);
  }

  auto* infoCol = new QVBoxLayout{};
  auto* promptLabel = new QLabel{tr("Assign this image to a PBR material component:"), this};
  promptLabel->setWordWrap(true);
  auto* fileLabel = new QLabel{pathAsQString(filePath.filename()), this};
  fileLabel->setStyleSheet("QLabel { font-weight: bold; }");
  fileLabel->setToolTip(pathAsQString(filePath));
  infoCol->addWidget(promptLabel);
  infoCol->addWidget(fileLabel);
  infoCol->addStretch(1);
  headerLayout->addLayout(infoCol, 1);

  auto* group = new QButtonGroup{this};
  group->setExclusive(true);

  auto* radiosLayout = new QVBoxLayout{};
  radiosLayout->setSpacing(4);

  for (size_t i = 0; i < mdl::MaterialComponentSlotCount; ++i)
  {
    const auto slot = static_cast<mdl::MaterialComponentSlot>(i);
    const auto label = mdl::materialComponentSlotLabel(slot);
    auto* radio = new QRadioButton{
      QString::fromUtf8(label.data(), static_cast<qsizetype>(label.size())), this};
    // D-MA-7: NEVER pre-select or guess from filename suffix
    radio->setChecked(false);
    group->addButton(radio, static_cast<int>(i));
    m_radios[i] = radio;
    radiosLayout->addWidget(radio);
    connect(radio, &QRadioButton::toggled, this, [this](bool) { updateOkState(); });
  }

  m_buttons = new QDialogButtonBox{QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this};
  connect(m_buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
  connect(m_buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

  auto* mainLayout = new QVBoxLayout{};
  mainLayout->setContentsMargins(
    LayoutConstants::WideHMargin,
    LayoutConstants::WideVMargin,
    LayoutConstants::WideHMargin,
    LayoutConstants::WideVMargin);
  mainLayout->setSpacing(LayoutConstants::MediumVMargin);
  mainLayout->addLayout(headerLayout);
  mainLayout->addLayout(radiosLayout);
  mainLayout->addWidget(m_buttons);
  setLayout(mainLayout);

  updateOkState();
}

std::optional<mdl::MaterialComponentSlot> MaterialComponentDialog::selectedSlot() const
{
  for (size_t i = 0; i < mdl::MaterialComponentSlotCount; ++i)
  {
    if (m_radios[i] && m_radios[i]->isChecked())
    {
      return static_cast<mdl::MaterialComponentSlot>(i);
    }
  }
  return std::nullopt;
}

void MaterialComponentDialog::setSelectedSlotForTesting(
  const mdl::MaterialComponentSlot slot)
{
  const auto idx = static_cast<size_t>(slot);
  if (idx < mdl::MaterialComponentSlotCount && m_radios[idx])
  {
    m_radios[idx]->setChecked(true);
    updateOkState();
  }
}

void MaterialComponentDialog::updateOkState()
{
  if (auto* okBtn = m_buttons->button(QDialogButtonBox::Ok))
  {
    okBtn->setEnabled(selectedSlot().has_value());
  }
}

std::optional<mdl::MaterialComponentSlot> MaterialComponentDialog::chooseComponent(
  const std::filesystem::path& filePath,
  const img::Image* previewImage,
  QWidget* parent)
{
  auto dlg = MaterialComponentDialog{filePath, previewImage, parent};
  if (dlg.exec() == QDialog::Accepted)
  {
    return dlg.selectedSlot();
  }
  return std::nullopt;
}

} // namespace tb::ui
