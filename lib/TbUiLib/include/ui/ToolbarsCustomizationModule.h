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

#include "ui/ToolSidebarConfig.h"
#include "ui/UiCustomizationModule.h"

#include <optional>
#include <utility>

class QCheckBox;
class QPushButton;
class QTreeWidget;

namespace tb::ui
{

class ToolbarsCustomizationModule : public UiCustomizationModule
{
  Q_OBJECT
private:
  ToolSidebarLayoutConfig m_layout;
  bool m_locked = false;
  bool m_initialized = false;
  bool m_updatingControls = false;

  QCheckBox* m_lockCheckBox = nullptr;
  QTreeWidget* m_islandTree = nullptr;
  QPushButton* m_moveUpButton = nullptr;
  QPushButton* m_moveDownButton = nullptr;
  QPushButton* m_movePrevIslandButton = nullptr;
  QPushButton* m_moveNextIslandButton = nullptr;
  QPushButton* m_splitNewIslandButton = nullptr;
  QPushButton* m_resetIslandsButton = nullptr;

public:
  explicit ToolbarsCustomizationModule(QWidget* parent = nullptr);

  QString moduleId() const override;
  QString title() const override;
  void updateControls() override;
  void resetToDefaults() override;

  const ToolSidebarLayoutConfig& layoutConfig() const { return m_layout; }
  QCheckBox* lockCheckBox() const { return m_lockCheckBox; }
  QTreeWidget* islandTree() const { return m_islandTree; }
  QPushButton* moveUpButton() const { return m_moveUpButton; }
  QPushButton* moveDownButton() const { return m_moveDownButton; }
  QPushButton* movePrevIslandButton() const { return m_movePrevIslandButton; }
  QPushButton* moveNextIslandButton() const { return m_moveNextIslandButton; }
  QPushButton* splitNewIslandButton() const { return m_splitNewIslandButton; }
  QPushButton* resetIslandsButton() const { return m_resetIslandsButton; }

private:
  struct SelectedEntry
  {
    QString id;
    size_t islandIndex = 0u;
    size_t entryIndex = 0u;
  };

  void createGui();
  void rebuildIslandTree(const QString& selectEntryId = {});
  std::optional<SelectedEntry> selectedEntry() const;
  void updateButtonStates();
  void persistLayout();

  void onLockToggled(bool locked);
  void onMoveUp();
  void onMoveDown();
  void onMovePrevIsland();
  void onMoveNextIsland();
  void onSplitNewIsland();
  void onResetIslands();
};

} // namespace tb::ui
