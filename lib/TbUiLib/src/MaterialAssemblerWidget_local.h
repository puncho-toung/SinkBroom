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

#include <QPointer>
#include <QString>
#include <QUndoCommand>

#include "ui/MaterialAssemblerWidget.h"

#include "ui/MaterialAssemblerPreviewWidget.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <utility>

namespace tb::ui::material_assembler_detail
{

inline constexpr size_t slotIdx(const mdl::MaterialComponentSlot slot)
{
  return static_cast<size_t>(slot);
}

inline constexpr size_t rmaoIdx(const mdl::RmaoChannel ch)
{
  return static_cast<size_t>(ch);
}

inline uint32_t dirtyFlagForSlot(const mdl::MaterialComponentSlot slot)
{
  switch (slot)
  {
    case mdl::MaterialComponentSlot::BaseColor:
      return MaterialAssemblerPreviewWidget::DirtyBaseColor;
    case mdl::MaterialComponentSlot::Normal:
      return MaterialAssemblerPreviewWidget::DirtyNormal;
    case mdl::MaterialComponentSlot::RmaoPacked:
    case mdl::MaterialComponentSlot::Roughness:
    case mdl::MaterialComponentSlot::Metallic:
    case mdl::MaterialComponentSlot::AmbientOcclusion:
    case mdl::MaterialComponentSlot::Displacement:
      return MaterialAssemblerPreviewWidget::DirtyRmao;
    case mdl::MaterialComponentSlot::Emissive:
      return MaterialAssemblerPreviewWidget::DirtyEmissive;
    case mdl::MaterialComponentSlot::LegacySpecular:
      return MaterialAssemblerPreviewWidget::DirtyLegacySpec;
  }
  return MaterialAssemblerPreviewWidget::DirtyAll;
}

class FilterParamsUndoCommand : public QUndoCommand
{
private:
  QPointer<MaterialAssemblerWidget> m_widget;
  int m_mergeId;
  uint64_t m_epoch;
  std::array<img::ImageFilterParams, mdl::MaterialComponentSlotCount> m_beforeFilters;
  std::array<img::ChannelAdjustParams, mdl::RmaoChannelCount> m_beforeChannels;
  std::array<img::ImageFilterParams, mdl::MaterialComponentSlotCount> m_afterFilters;
  std::array<img::ChannelAdjustParams, mdl::RmaoChannelCount> m_afterChannels;
  bool m_firstRedo = true;

public:
  FilterParamsUndoCommand(
    MaterialAssemblerWidget* widget,
    const QString& text,
    const int mergeId,
    const uint64_t epoch,
    std::array<img::ImageFilterParams, mdl::MaterialComponentSlotCount> beforeFilters,
    std::array<img::ChannelAdjustParams, mdl::RmaoChannelCount> beforeChannels,
    std::array<img::ImageFilterParams, mdl::MaterialComponentSlotCount> afterFilters,
    std::array<img::ChannelAdjustParams, mdl::RmaoChannelCount> afterChannels)
    : QUndoCommand{text}
    , m_widget{widget}
    , m_mergeId{mergeId}
    , m_epoch{epoch}
    , m_beforeFilters{std::move(beforeFilters)}
    , m_beforeChannels{std::move(beforeChannels)}
    , m_afterFilters{std::move(afterFilters)}
    , m_afterChannels{std::move(afterChannels)}
  {
  }

  int id() const override { return m_mergeId; }

  bool mergeWith(const QUndoCommand* other) override
  {
    if (m_mergeId < 0 || other->id() != m_mergeId)
    {
      return false;
    }
    const auto* rhs = static_cast<const FilterParamsUndoCommand*>(other);
    if (rhs->m_epoch != m_epoch)
    {
      return false;
    }
    m_afterFilters = rhs->m_afterFilters;
    m_afterChannels = rhs->m_afterChannels;
    return true;
  }

  void undo() override
  {
    if (!m_widget)
    {
      return;
    }
    m_widget->restoreFilterSnapshot(m_beforeFilters, m_beforeChannels);
  }

  void redo() override
  {
    if (m_firstRedo)
    {
      m_firstRedo = false;
      return;
    }
    if (!m_widget)
    {
      return;
    }
    m_widget->restoreFilterSnapshot(m_afterFilters, m_afterChannels);
  }
};

} // namespace tb::ui::material_assembler_detail
