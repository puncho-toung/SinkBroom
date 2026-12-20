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

#include <QFont>
#include <QIcon>
#include <QPoint>
#include <QPointer>
#include <QRectF>
#include <QString>
#include <QWidget>

#include <cstdint>
#include <functional>
#include <vector>

class QEventLoop;
class QMenu;
class QTimer;
class QWheelEvent;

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
  bool hasActiveTool = false;
  std::function<void()> callback;
  std::vector<RadialMenuAction> items;
};

/**
 * Maya-inspired frameless radial popup menu widget.
 *
 * Displays related tool/pipeline sectors in a translucent ring around the click point.
 * When quick-access items are supplied, reserves a 120° South channel at 6 o'clock for
 * an integrated vertical Quick Access action list and distributes the radial wedges
 * evenly across the remaining 240° upper/side arc.
 */
class RadialMenuWidget : public QWidget
{
  Q_OBJECT
public:
  static constexpr double InnerRadius = 38.0;
  static constexpr double OuterRadius = 146.0;
  static constexpr int Padding = 12;
  static constexpr double QuickAccessRowHeight = 26.0;
  static constexpr double QuickAccessSeparatorHeight = 8.0;
  static constexpr double QuickAccessPanelGap = 8.0;
  static constexpr double QuickAccessPanelPaddingY = 6.0;
  static constexpr size_t MaxVisibleQuickAccessRows = 10u;

private:
  std::vector<RadialMenuSector> m_sectors;
  std::vector<RadialMenuAction> m_quickAccessItems;
  std::vector<QString> m_elidedQuickAccessLabels;
  QFont m_labelFont;
  QFont m_centerFont;
  QFont m_qaFont;
  double m_quickAccessWidth = 0.0;
  double m_quickAccessScrollY = 0.0;
  int m_hoveredSector = -1;
  int m_hoveredQuickAccess = -1;
  int m_activeSubmenuSector = -1;
  QPointer<QMenu> m_activeSubmenu;
  uint64_t m_submenuGeneration = 0u;
  QTimer* m_hoverSubmenuTimer = nullptr;
  QEventLoop* m_eventLoop = nullptr;
  std::function<void()> m_pendingCallback;
  bool m_closing = false;
  bool m_closeSubmenuPending = false;
  bool m_openedShifted = false;
  bool m_pointerMovedSinceShow = false;
  QPoint m_openGlobalPos;

public:
  explicit RadialMenuWidget(
    std::vector<RadialMenuSector> sectors, QWidget* parent = nullptr);
  RadialMenuWidget(
    std::vector<RadialMenuSector> sectors,
    std::vector<RadialMenuAction> quickAccessItems,
    QWidget* parent = nullptr);
  ~RadialMenuWidget() override;

  const std::vector<RadialMenuSector>& sectors() const { return m_sectors; }
  const std::vector<RadialMenuAction>& quickAccessItems() const
  {
    return m_quickAccessItems;
  }
  int hoveredSector() const { return m_hoveredSector; }
  int hoveredQuickAccessIndex() const { return m_hoveredQuickAccess; }
  double quickAccessScrollOffset() const { return m_quickAccessScrollY; }
  QMenu* activeSubmenu() const;
  int activeSubmenuSector() const { return m_activeSubmenuSector; }

  QPointF wheelCenter() const;

  /**
   * Returns the bounding rectangle of the 6 o'clock Quick Access panel in widget-local
   * coordinates, or a null QRectF when no quick-access items are configured.
   */
  QRectF quickAccessRect() const;

  /**
   * Returns the quick-access item index at widget-local point `pos`, or -1 if outside
   * the panel or on a separator.
   */
  int quickAccessRowAt(const QPointF& pos) const;

  /**
   * Returns the sector index at widget-local point `pos`, or -1 if in the center
   * cancel zone, the 6 o'clock gap, or outside the wheel.
   */
  int sectorAt(const QPointF& pos) const;

  /**
   * Computes the top-left position to center the radial wheel at `globalCenter`
   * while clamping inside `availableGeometry`.
   */
  static QPoint clampedTopLeftForCenter(
    const QPoint& globalCenter, const QSize& widgetSize, const QRect& availableGeometry);

  /**
   * Computes the top-left position so that `wheelCenterOffset` inside `widgetSize`
   * lands at `globalCenter` while clamping the entire widget inside `availableGeometry`.
   */
  static QPoint clampedTopLeftForWheelCenter(
    const QPoint& globalCenter,
    const QPointF& wheelCenterOffset,
    const QSize& widgetSize,
    const QRect& availableGeometry);

  /**
   * Executes the radial menu modally with `wheelCenter()` on `globalCenter`, and invokes
   * the chosen callback after closing cleanly.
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
   * Triggers a quick-access item programmatically (used for tests).
   */
  bool triggerQuickAccessForTesting(int index);

  /**
   * Opens the submenu for the given sector programmatically (used for tests).
   */
  void openSubmenuForTesting(int sectorIndex);

protected:
  bool eventFilter(QObject* watched, QEvent* event) override;
  void paintEvent(QPaintEvent* event) override;
  void mouseMoveEvent(QMouseEvent* event) override;
  void mousePressEvent(QMouseEvent* event) override;
  void wheelEvent(QWheelEvent* event) override;
  void keyPressEvent(QKeyEvent* event) override;
  void hideEvent(QHideEvent* event) override;

private:
  struct SectorAngles
  {
    double startScreenRad = 0.0;
    double stepRad = 0.0;
    double midScreenRad = 0.0;
  };

  SectorAngles sectorAngles(size_t index) const;
  double quickAccessContentHeight() const;
  double quickAccessPanelHeight() const;
  double quickAccessMaxScroll() const;
  bool scrollQuickAccessBy(double deltaY);
  bool isPointInActiveSubmenuTree(const QPoint& globalPos) const;
  QPoint submenuAnchorGlobalPos(int sectorIndex) const;
  void openSubmenuForSector(int sectorIndex);
  void closeActiveSubmenu();
  void scheduleCloseActiveSubmenu();
  void populateQMenu(QMenu& menu, const std::vector<RadialMenuAction>& actions);
  void finishDismiss();
};

} // namespace tb::ui
