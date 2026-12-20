/*
 Copyright (C) 2010 Kristian Duske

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
#include <QDockWidget>
#include <QSize>
#include <QSizePolicy>
#include <QString>
#include <QWidget>

#include "ui/MapWindow.h"

#include "ui/Console.h"
#include "ui/EntityInspector.h"
#include "ui/FaceInspector.h"
#include "ui/IssueBrowser.h"
#include "ui/MapInspector.h"
#include "ui/SidebarManager.h"
#include "ui/SidebarPanel.h"

#include "kd/contracts.h"

#include <algorithm>
#include <vector>

namespace tb::ui
{

class ViewportAlignSpacer : public QWidget
{
private:
  int m_width = 0;

public:
  explicit ViewportAlignSpacer(QWidget* parent = nullptr)
    : QWidget{parent}
  {
    setObjectName("MapWindow_TopToolbarViewportSpacer");
    setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Preferred);
    setFocusPolicy(Qt::NoFocus);
    setAttribute(Qt::WA_TransparentForMouseEvents);
  }

  int spacerWidth() const { return m_width; }

  void setSpacerWidth(const int width)
  {
    const int clamped = std::max(0, width);
    if (clamped == m_width)
    {
      return;
    }
    m_width = clamped;
    updateGeometry();
  }

  QSize minimumSizeHint() const override { return QSize{0, 0}; }

  QSize sizeHint() const override { return QSize{m_width, 0}; }
};

namespace map_window_detail
{

inline void showModelessDialog(QDialog* dialog)
{
  // https://doc.qt.io/qt-5/qdialog.html#code-examples
  dialog->show();
  dialog->raise();
  dialog->activateWindow();
}

/**
 * The version of the dock layout that saveWindowState writes next to the window state. A
 * saved state of an older version lacks docks that restoreWindowState then arranges once:
 * 1 = the Map, Entity and Face inspectors are docks; 2 = the Console and Issues panels
 * are docks.
 */
inline constexpr auto DockLayoutVersion = 2;

/**
 * The suffix of the dock layout version's settings key, beside the window's State.
 */
inline constexpr auto DockLayoutVersionKey = "DockLayoutVersion";

/**
 * The inspector panels in the order of their tabs.
 */
inline std::vector<QString> inspectorPanelIds()
{
  return {
    QString::fromLatin1(MapInspector::PanelId),
    QString::fromLatin1(EntityInspector::PanelId),
    QString::fromLatin1(FaceInspector::PanelId),
  };
}

/**
 * The panels of the old info panel in the order of their tabs.
 */
inline std::vector<QString> infoPanelIds()
{
  return {
    QString::fromLatin1(Console::PanelId),
    QString::fromLatin1(IssueBrowser::PanelId),
  };
}

inline QDockWidget* findSidebarDock(const SidebarManager& sidebarManager, const QString& panelId)
{
  // a dock is the parent of the panel it shows
  auto* panel = sidebarManager.panel(panelId);
  return panel ? qobject_cast<QDockWidget*>(panel->parentWidget()) : nullptr;
}

inline QDockWidget* sidebarDock(const SidebarManager& sidebarManager, const QString& panelId)
{
  auto* dock = findSidebarDock(sidebarManager, panelId);
  contract_assert(dock != nullptr);
  return dock;
}

} // namespace map_window_detail

} // namespace tb::ui
