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

#include <QIcon>
#include <QPointer>
#include <QString>
#include <QWidget>

#include <cstdint>
#include <functional>
#include <vector>

class QEventLoop;
class QMenu;
class QTimer;

namespace tb::ui
{

struct RadialMenuAction
{
  QString label;
  QIcon icon;
  bool enabled = true;
  bool checked = false;
  bool isSeparator = false;
  std::function<void()> callback;
  std::vector<RadialMenuAction> submenu;

  static RadialMenuAction separator()
  {
    auto a = RadialMenuAction{};
    a.isSeparator = true;
    return a;
  }
};

struct RadialMenuSector
{
  QString label;
  QIcon icon;
  bool enabled = true;
  std::function<void()> callback;
  std::vector<RadialMenuAction> items;
};

/**
 * Maya-inspired frameless radial popup menu widget.
 *
 * Displays related tool/pipeline sectors in a translucent ring around the click point.
 * Hovering or clicking a sector with child items opens an anchored dropdown menu right
 * beside that sector; clicking a direct-action sector runs its callback immediately.
 */
class RadialMenuWidget : public QWidget
{
  Q_OBJECT
public:
  static constexpr double InnerRadius = 38.0;
  static constexpr double OuterRadius = 146.0;
  static constexpr int Padding = 12;

private:
  std::vector<RadialMenuSector> m_sectors;
  int m_hoveredSector = -1;
  int m_activeSubmenuSector = -1;
  QPointer<QMenu> m_activeSubmenu;
  uint64_t m_submenuGeneration = 0u;
  QTimer* m_hoverSubmenuTimer = nullptr;
  QEventLoop* m_eventLoop = nullptr;
  std::function<void()> m_pendingCallback;
  bool m_closing = false;

public:
  explicit RadialMenuWidget(
    std::vector<RadialMenuSector> sectors, QWidget* parent = nullptr);
  ~RadialMenuWidget() override;

  const std::vector<RadialMenuSector>& sectors() const { return m_sectors; }
  int hoveredSector() const { return m_hoveredSector; }
  QMenu* activeSubmenu() const { return m_activeSubmenu.data(); }
  int activeSubmenuSector() const { return m_activeSubmenuSector; }

  /**
   * Returns the sector index at widget-local point `pos`, or -1 if in the center
   * cancel zone or outside the wheel.
   */
  int sectorAt(const QPointF& pos) const;

  /**
   * Computes the top-left position to center the radial wheel at `globalCenter`
   * while clamping inside `availableGeometry`.
   */
  static QPoint clampedTopLeftForCenter(
    const QPoint& globalCenter, const QSize& widgetSize, const QRect& availableGeometry);

  /**
   * Executes the radial menu modally centered on `globalCenter`, and invokes the chosen
   * callback after closing cleanly.
   */
  void exec(const QPoint& globalCenter);

  /**
   * Dismisses the radial menu and any open submenu cleanly.
   */
  void dismiss();

  /**
   * Triggers a sector programmatically (used for tests and keyboard shortcuts).
   */
  bool triggerSectorForTesting(int index);

  /**
   * Opens the submenu for the given sector programmatically (used for tests).
   */
  void openSubmenuForTesting(int sectorIndex);

protected:
  bool eventFilter(QObject* watched, QEvent* event) override;
  void paintEvent(QPaintEvent* event) override;
  void mouseMoveEvent(QMouseEvent* event) override;
  void mousePressEvent(QMouseEvent* event) override;
  void keyPressEvent(QKeyEvent* event) override;
  void hideEvent(QHideEvent* event) override;

private:
  QPointF wheelCenter() const;
  bool isPointInActiveSubmenuTree(const QPoint& globalPos) const;
  QPoint submenuAnchorGlobalPos(int sectorIndex) const;
  void openSubmenuForSector(int sectorIndex);
  void closeActiveSubmenu();
  void scheduleCloseActiveSubmenu();
  void populateQMenu(QMenu& menu, const std::vector<RadialMenuAction>& actions);
  void finishDismiss();
};

} // namespace tb::ui
