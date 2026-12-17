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

#include "ui/SidebarManager.h"

#include <QAction>
#include <QDockWidget>
#include <QGuiApplication>
#include <QMainWindow>
#include <QPointer>
#include <QScreen>

#include "ui/ImageUtils.h"
#include "ui/SidebarPanel.h"

#include "kd/contracts.h"

#include <algorithm>

namespace tb::ui
{

SidebarManager::SidebarManager(QMainWindow& mainWindow)
  : QObject{&mainWindow}
  , m_mainWindow{mainWindow}
{
}

SidebarManager::~SidebarManager() = default;

QDockWidget* SidebarManager::registerPanel(std::unique_ptr<SidebarPanel> panel)
{
  contract_pre(panel != nullptr);

  const auto panelId = panel->panelId();
  contract_pre(!panelId.isEmpty());
  contract_pre(std::ranges::none_of(
    m_entries, [&](const auto& entry) { return entry.panelId == panelId; }));

  auto* dock = new SidebarDock{panel->title(), &m_mainWindow};
  dock->setObjectName(QString{"MapWindow_Sidebar_"} + panelId);
  dock->setFeatures(
    QDockWidget::DockWidgetClosable | QDockWidget::DockWidgetMovable
    | QDockWidget::DockWidgetFloatable);
  // every panel may go to every edge: grouped dragging moves a whole tab group, which
  // only works well when the docks in it are allowed in the same areas
  dock->setAllowedAreas(Qt::AllDockWidgetAreas);

  auto* toggleAction = dock->toggleViewAction();
  // the tool sidebar draws the icon; menus never show icons
  if (const auto iconPath = panel->iconPath(); !iconPath.empty())
  {
    toggleAction->setIcon(loadSVGIcon(iconPath));
  }

  // Qt checks the toggle action on show and hide events only, but a dock tabbed behind
  // another is just moved out of sight: its action would stay checked, and a click would
  // close the dock. Following visibilityChanged instead, the action is checked while the
  // dock can be seen, so a click on the unchecked action of a dock behind a tab shows it;
  // setChecked does not trigger the action, so this never shows or closes a dock itself.
  connect(dock, &QDockWidget::visibilityChanged, toggleAction, &QAction::setChecked);

  // the toggle action shows a closed dock but does not bring one that is tabbed behind
  // another to the front, so the menu entry and the tool sidebar button raise it
  connect(toggleAction, &QAction::triggered, dock, [dock](const bool on) {
    if (on)
    {
      dock->raise();
    }
  });

  auto* panelPtr = panel.get();
  const auto shownByDefault = panel->shownByDefault();
  const auto defaultArea = panel->defaultArea();
  dock->setWidget(panel.release());

  m_mainWindow.addDockWidget(defaultArea, dock);
  if (!shownByDefault)
  {
    dock->hide();
  }

  // Qt moves a dock that is tabbed behind another out of the window instead of hiding
  // it, so its panel would still lay itself out and be painted on every change. The
  // panel is hidden while its dock is out of sight (below), and it keeps its size in the
  // layout while its dock stays open behind a tab: a tab group is as large as the
  // largest minimum of its tabs, so otherwise the group could shrink below the minimum
  // of a tab behind and would grow again when that tab is raised. When the dock itself
  // is closed/hidden, stop retaining hidden size so closed docks never inflate the main
  // window layout.
  auto sizePolicy = panelPtr->sizePolicy();
  sizePolicy.setRetainSizeWhenHidden(!dock->isHidden());
  panelPtr->setSizePolicy(sizePolicy);

  // connected after hiding so that registering never reports a panel as shown; a panel
  // shown by default is reported once its window shows the dock; the panel is the
  // context, so the connection goes away with it; a panel is shown before it is told,
  // so that it sees itself visible
  connect(
    dock,
    &QDockWidget::visibilityChanged,
    panelPtr,
    [dockPtr = QPointer<QDockWidget>{dock}, panelPtr](const bool visible) {
      auto policy = panelPtr->sizePolicy();
      const bool retain = visible || (dockPtr && !dockPtr->isHidden());
      if (policy.retainSizeWhenHidden() != retain)
      {
        policy.setRetainSizeWhenHidden(retain);
        panelPtr->setSizePolicy(policy);
        panelPtr->updateGeometry();
        if (dockPtr)
        {
          dockPtr->updateGeometry();
        }
      }
      if (visible)
      {
        panelPtr->show();
        panelPtr->panelShown();
      }
      else
      {
        panelPtr->hide();
      }
    });

  m_entries.push_back({panelId, dock, panelPtr});
  return dock;
}

SidebarPanel* SidebarManager::panel(const QString& panelId) const
{
  const auto it = std::ranges::find_if(
    m_entries, [&](const auto& entry) { return entry.panelId == panelId; });
  return it != m_entries.end() ? it->panel.data() : nullptr;
}

QAction* SidebarManager::toggleAction(const QString& panelId) const
{
  auto* dock = findDock(panelId);
  return dock ? dock->toggleViewAction() : nullptr;
}

void SidebarManager::showPanel(const QString& panelId)
{
  if (auto* dock = findDock(panelId))
  {
    dock->show();
    dock->raise();
  }
}

std::vector<SidebarPanel*> SidebarManager::panels() const
{
  auto result = std::vector<SidebarPanel*>{};
  for (const auto& entry : m_entries)
  {
    if (entry.panel)
    {
      result.push_back(entry.panel.data());
    }
  }
  return result;
}

std::vector<QDockWidget*> SidebarManager::docks() const
{
  auto result = std::vector<QDockWidget*>{};
  for (const auto& entry : m_entries)
  {
    if (entry.dock)
    {
      result.push_back(entry.dock.data());
    }
  }
  return result;
}

void SidebarManager::redockOffScreenDocks()
{
  const auto screens = QGuiApplication::screens();
  for (auto* dock : docks())
  {
    if (dock->isFloating())
    {
      const auto frame = dock->frameGeometry();
      const auto onScreen = std::ranges::any_of(screens, [&](const auto* screen) {
        return screen->availableGeometry().intersects(frame);
      });
      if (!onScreen)
      {
        dock->setFloating(false);
      }
    }
  }
}

void SidebarManager::syncHiddenSizePolicies()
{
  for (const auto& entry : m_entries)
  {
    if (!entry.dock || !entry.panel)
    {
      continue;
    }
    const bool retain = !entry.dock->isHidden();
    auto policy = entry.panel->sizePolicy();
    if (policy.retainSizeWhenHidden() != retain)
    {
      policy.setRetainSizeWhenHidden(retain);
      entry.panel->setSizePolicy(policy);
      entry.panel->updateGeometry();
      entry.dock->updateGeometry();
    }
    if (entry.dock->isHidden())
    {
      entry.panel->hide();
    }
  }
}

QDockWidget* SidebarManager::findDock(const QString& panelId) const
{
  const auto it = std::ranges::find_if(
    m_entries, [&](const auto& entry) { return entry.panelId == panelId; });
  return it != m_entries.end() ? it->dock.data() : nullptr;
}

} // namespace tb::ui
