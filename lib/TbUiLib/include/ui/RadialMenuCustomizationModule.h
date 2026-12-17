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

#include "ui/RadialMenuConfig.h"
#include "ui/UiCustomizationModule.h"

#include <vector>

class QComboBox;
class QGridLayout;
class QListWidget;
class QPushButton;
class QSpinBox;
class QWidget;

namespace tb::ui
{

class RadialMenuCustomizationModule : public UiCustomizationModule
{
  Q_OBJECT
private:
  RadialMenuConfigData m_config;
  std::vector<QString> m_wedgeShadow;
  bool m_initialized = false;
  bool m_updatingControls = false;

  QSpinBox* m_wedgeCountSpinBox = nullptr;
  QWidget* m_wedgesContainer = nullptr;
  QGridLayout* m_wedgesGrid = nullptr;
  std::vector<QComboBox*> m_wedgeCombos;

  QListWidget* m_availableQuickAccessList = nullptr;
  QListWidget* m_activeQuickAccessList = nullptr;
  QPushButton* m_addQuickAccessButton = nullptr;
  QPushButton* m_removeQuickAccessButton = nullptr;
  QPushButton* m_moveQuickAccessUpButton = nullptr;
  QPushButton* m_moveQuickAccessDownButton = nullptr;

public:
  explicit RadialMenuCustomizationModule(QWidget* parent = nullptr);

  QString moduleId() const override;
  QString title() const override;
  void updateControls() override;
  void resetToDefaults() override;

  const RadialMenuConfigData& config() const { return m_config; }
  QSpinBox* wedgeCountSpinBox() const { return m_wedgeCountSpinBox; }
  const std::vector<QComboBox*>& wedgeComboBoxes() const { return m_wedgeCombos; }
  QListWidget* availableQuickAccessList() const { return m_availableQuickAccessList; }
  QListWidget* activeQuickAccessList() const { return m_activeQuickAccessList; }
  QPushButton* addQuickAccessButton() const { return m_addQuickAccessButton; }
  QPushButton* removeQuickAccessButton() const { return m_removeQuickAccessButton; }
  QPushButton* moveQuickAccessUpButton() const { return m_moveQuickAccessUpButton; }
  QPushButton* moveQuickAccessDownButton() const { return m_moveQuickAccessDownButton; }

private:
  void createGui();
  void syncWedgeShadow();
  void rebuildWedgeRows();
  void rebuildQuickAccessLists();
  void updateQuickAccessButtonStates();
  void persistConfig();

  void onWedgeCountChanged(int count);
  void onWedgeCategoryChanged(size_t index, const QString& categoryId);
  void onMoveWedge(size_t index, int delta);
  void onAddQuickAccess();
  void onRemoveQuickAccess();
  void onMoveQuickAccess(int delta);
};

} // namespace tb::ui
