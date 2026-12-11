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

#include "img/Image.h"
#include "mdl/MaterialAssembler.h"

#include <array>
#include <filesystem>
#include <optional>

class QDialogButtonBox;
class QRadioButton;

namespace tb::ui
{

/**
 * Modal prompt asking "Which PBR component?" whenever an image is dragged/dropped
 * into the viewport, MapWindow, or Material Assembler (D-MA-7).
 *
 * Strictly NEVER guesses or pre-selects a component from the filename suffix:
 * starts with no option selected and OK disabled until the user explicitly chooses one.
 */
class MaterialComponentDialog : public QDialog
{
  Q_OBJECT
public:
  MaterialComponentDialog(
    const std::filesystem::path& filePath,
    const img::Image* previewImage = nullptr,
    QWidget* parent = nullptr);

  std::optional<mdl::MaterialComponentSlot> selectedSlot() const;
  void setSelectedSlotForTesting(mdl::MaterialComponentSlot slot);

  static std::optional<mdl::MaterialComponentSlot> chooseComponent(
    const std::filesystem::path& filePath,
    const img::Image* previewImage = nullptr,
    QWidget* parent = nullptr);

private:
  void updateOkState();

  std::array<QRadioButton*, mdl::MaterialComponentSlotCount> m_radios{};
  QDialogButtonBox* m_buttons = nullptr;
};

} // namespace tb::ui
