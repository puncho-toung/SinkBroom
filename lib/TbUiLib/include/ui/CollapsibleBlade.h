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

#include <QAbstractButton>
#include <QPointer>
#include <QString>
#include <QWidget>

class QEnterEvent;
class QEvent;
class QLabel;
class QPaintEvent;
class QSplitter;
class QStackedLayout;
class QToolButton;

namespace tb::ui
{

enum class BladeEdge
{
  Left,
  Right,
};

/**
 * Slim vertical "UI blade" strip shown when a side pane is minimized.
 * Its width matches the text font height (+ minimal padding), renders the pane title
 * rotated vertically, and displays a simple centered expand triangle indicating
 * that clicking anywhere on the blade expands the pane.
 */
class VerticalBladeStrip : public QAbstractButton
{
  Q_OBJECT
private:
  QString m_title;
  BladeEdge m_edge = BladeEdge::Left;
  bool m_hovered = false;

public:
  explicit VerticalBladeStrip(
    const QString& title, QWidget* parent = nullptr, BladeEdge edge = BladeEdge::Left);

  const QString& title() const;
  void setTitle(const QString& title);

  BladeEdge edge() const;
  void setEdge(BladeEdge edge);

  int bladeWidth() const;

  QSize sizeHint() const override;
  QSize minimumSizeHint() const override;

protected:
  void enterEvent(QEnterEvent* event) override;
  void leaveEvent(QEvent* event) override;
  void changeEvent(QEvent* event) override;
  void paintEvent(QPaintEvent* event) override;
};

/**
 * Reusable side-pane wrapper that switches via QStackedLayout between:
 *  - Page 0: compact header bar (title + collapse arrow button) above content widget
 *  - Page 1: VerticalBladeStrip for the configured Left or Right edge
 *
 * Optionally attaches to a QSplitter to transfer width to/from a neighbor pane and
 * persist collapsed state in QSettings under a key separate from saveWidgetState().
 */
class CollapsibleBladePane : public QWidget
{
  Q_OBJECT
private:
  QString m_title;
  BladeEdge m_edge = BladeEdge::Left;
  int m_expandedMinWidth = 0;
  bool m_collapsed = false;
  bool m_collapsible = true;

  QStackedLayout* m_stack = nullptr;
  QWidget* m_expandedWidget = nullptr;
  QWidget* m_headerWidget = nullptr;
  QLabel* m_titleLabel = nullptr;
  QToolButton* m_collapseButton = nullptr;
  QWidget* m_content = nullptr;
  VerticalBladeStrip* m_blade = nullptr;

  QPointer<QSplitter> m_splitter;
  int m_paneIndex = -1;
  int m_neighborIndex = -1;
  int m_defaultExpandedWidth = 0;
  int m_savedExpandedWidth = 0;
  QString m_settingsKey;

public:
  CollapsibleBladePane(
    const QString& title,
    QWidget* content,
    BladeEdge edge,
    int expandedMinWidth,
    QWidget* parent = nullptr);

  bool isCollapsed() const;
  void setCollapsed(bool collapsed);

  bool isCollapsible() const;
  void setCollapsible(bool collapsible);

  BladeEdge edge() const;
  VerticalBladeStrip* bladeStrip() const;
  QToolButton* collapseButton() const;
  QWidget* contentWidget() const;
  int expandedMinWidth() const;
  int collapsedWidth() const;

  void attachToSplitter(
    QSplitter* splitter,
    int paneIndex,
    int neighborIndex,
    int defaultExpandedWidth,
    const QString& settingsKey = {});
  void restoreCollapsedState();
  void saveCollapsedState() const;

signals:
  void collapsedChanged(bool collapsed);

protected:
  void changeEvent(QEvent* event) override;

private:
  void setCollapsedInternal(bool collapsed, bool recordCurrentWidth);
  void applyCollapsedGeometry();
};

} // namespace tb::ui
