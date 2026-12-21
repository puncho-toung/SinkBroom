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

#include "ui/ToolSidebar.h"

#include <QAction>
#include <QApplication>
#include <QColor>
#include <QContextMenuEvent>
#include <QDrag>
#include <QDragEnterEvent>
#include <QDragLeaveEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QEnterEvent>
#include <QEvent>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLayout>
#include <QMenu>
#include <QMimeData>
#include <QMouseEvent>
#include <QPainter>
#include <QPalette>
#include <QPen>
#include <QRectF>
#include <QSettings>
#include <QSizePolicy>
#include <QString>
#include <QToolButton>
#include <QWidget>

#include "base/PreferenceManager.h"
#include "prefs/Preferences.h"
#include "ui/ImageUtils.h"
#include "ui/WidgetState.h"

#include "kd/contracts.h"
#include "kd/invoke.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <optional>
#include <utility>
#include <vector>

namespace tb::ui
{
namespace
{

constexpr auto ToolSidebarDragMimeType = "application/x-trenchbroom-toolsidebar-entry";
constexpr int IslandGapHeight = 10;
constexpr int BottomDropMarginMinHeight = 12;

QColor blendColors(const QColor& a, const QColor& b, const double t)
{
  const auto clamped = std::clamp(t, 0.0, 1.0);
  const auto inv = 1.0 - clamped;
  return QColor{
    static_cast<int>(std::lround(a.red() * inv + b.red() * clamped)),
    static_cast<int>(std::lround(a.green() * inv + b.green() * clamped)),
    static_cast<int>(std::lround(a.blue() * inv + b.blue() * clamped)),
    static_cast<int>(std::lround(a.alpha() * inv + b.alpha() * clamped)),
  };
}

QString entryKey(const QAction& action)
{
  // no entry text has a literal ampersand, so every one marks a mnemonic
  return action.text().remove('&');
}

QString extractDragEntryId(const QMimeData* mimeData)
{
  const auto mimeType = QString::fromLatin1(ToolSidebarDragMimeType);
  if (!mimeData || !mimeData->hasFormat(mimeType))
  {
    return {};
  }
  return QString::fromUtf8(mimeData->data(mimeType));
}

class CompactLockButton : public QToolButton
{
public:
  explicit CompactLockButton(QWidget* parent = nullptr)
    : QToolButton{parent}
  {
    setFixedSize(20, 20);
    setIconSize(QSize{12, 12});
    setAutoRaise(true);
    setFocusPolicy(Qt::NoFocus);
    setToolButtonStyle(Qt::ToolButtonIconOnly);
    setCursor(Qt::PointingHandCursor);
  }

  QSize sizeHint() const override { return QSize{20, 20}; }

protected:
  void enterEvent(QEnterEvent* event) override
  {
    QToolButton::enterEvent(event);
    update();
  }

  void leaveEvent(QEvent* event) override
  {
    QToolButton::leaveEvent(event);
    update();
  }

  void paintEvent(QPaintEvent* /* event */) override
  {
    auto painter = QPainter{this};
    painter.setRenderHint(QPainter::Antialiasing, true);

    const bool hovered = underMouse();
    const bool locked = isChecked();
    painter.setOpacity((locked || hovered) ? 0.9 : 0.55);

    if (hovered || isDown())
    {
      auto bg = palette().color(QPalette::Mid);
      bg.setAlpha(isDown() ? 95 : 50);
      painter.setPen(Qt::NoPen);
      painter.setBrush(bg);
      painter.drawRoundedRect(rect().adjusted(1, 1, -1, -1), 4, 4);
    }

    const auto iconSz = iconSize();
    const auto iconRect = QRect{
      (width() - iconSz.width()) / 2,
      (height() - iconSz.height()) / 2,
      iconSz.width(),
      iconSz.height(),
    };
    icon().paint(
      &painter,
      iconRect,
      Qt::AlignCenter,
      isEnabled() ? QIcon::Normal : QIcon::Disabled);
  }
};

} // namespace

ToolSidebar::ToolSidebar(QWidget* parent)
  : QToolBar{parent}
{
  // first: the settings path of the expanded state is built from the object name
  setObjectName("MapWindow_ToolSidebar");
  setWindowTitle(tr("Tool Sidebar"));
  setAllowedAreas(Qt::LeftToolBarArea);
  setOrientation(Qt::Vertical);
  // like the top toolbar: no handle, so the first button lines up under its first button
  setMovable(false);
  setFloatable(false);
  // the size of the top toolbar's icons, see MapWindow::createToolBar
  setIconSize(QSize{24, 24});
  setToolButtonStyle(Qt::ToolButtonIconOnly);
  setAcceptDrops(true);

  if (auto* barLayout = layout())
  {
    barLayout->setContentsMargins(2, 4, 2, 4);
    barLayout->setSpacing(1);
  }

  // the layout gives the spare length of the strip to a widget that expands along it,
  // which puts the lock button and expander at the bottom while the strip is expanded,
  // and keeps a subtle drop-zone margin below the last island
  auto* spacer = new QWidget{};
  spacer->setObjectName("MapWindow_ToolSidebar_Spacer");
  spacer->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
  spacer->setMinimumHeight(BottomDropMarginMinHeight);
  spacer->setFocusPolicy(Qt::NoFocus);
  spacer->setAttribute(Qt::WA_TransparentForMouseEvents);
  m_spacerAction = addWidget(spacer);

  // small, unobtrusive lock toggle immediately above the collapse/expand arrow
  m_lockAction = new QAction{this};
  m_lockAction->setCheckable(true);
  connect(
    m_lockAction, &QAction::toggled, this, [this](const bool checked) {
      setLocked(checked);
    });

  auto* lockContainer = new QWidget{};
  lockContainer->setObjectName("MapWindow_ToolSidebar_LockContainer");
  auto* lockLayout = new QHBoxLayout{lockContainer};
  lockLayout->setContentsMargins(0, 2, 0, 2);
  lockLayout->setSpacing(0);
  lockLayout->setAlignment(Qt::AlignCenter);

  auto* lockButton = new CompactLockButton{lockContainer};
  lockButton->setObjectName("MapWindow_ToolSidebar_LockButton");
  lockButton->setDefaultAction(m_lockAction);
  lockLayout->addWidget(lockButton);

  m_lockWidgetAction = addWidget(lockContainer);

  // not checkable: a checked tool button is drawn pressed, and the strip is expanded
  // most of the time
  m_expandAction = new QAction{this};
  connect(
    m_expandAction, &QAction::triggered, this, [this]() { setExpanded(!expanded()); });
  addAction(m_expandAction);

  m_notifierConnection +=
    PreferenceManager::instance().preferenceDidChangeNotifier.connect(
      this, &ToolSidebar::preferenceDidChange);

  applyLocked(pref(Preferences::ToolSidebarLocked));
  applyExpanded(QSettings{}.value(widgetSettingsPath(this, "Expanded"), true).toBool());
}

ToolSidebar::~ToolSidebar()
{
  clearButtonEventFilters();
}

QAction* ToolSidebar::expandAction() const
{
  return m_expandAction;
}

QAction* ToolSidebar::lockAction() const
{
  return m_lockAction;
}

bool ToolSidebar::expanded() const
{
  return m_expanded;
}

void ToolSidebar::setExpanded(const bool expanded)
{
  if (expanded == m_expanded)
  {
    return;
  }

  applyExpanded(expanded);

  QSettings{}.setValue(widgetSettingsPath(this, "Expanded"), expanded);
  emit expandedChanged(expanded);
}

bool ToolSidebar::locked() const
{
  return m_locked;
}

void ToolSidebar::setLocked(const bool locked)
{
  if (locked == m_locked)
  {
    return;
  }

  applyLocked(locked);

  m_updatingPreferences = true;
  const auto resetGuard = kdl::invoke_later{[this] { m_updatingPreferences = false; }};
  PreferenceManager::instance().setAndSave(Preferences::ToolSidebarLocked, locked);

  emit lockedChanged(locked);
}

void ToolSidebar::addEntry(const QString& entryId, QAction* action)
{
  contract_pre(action != nullptr);
  contract_pre(!entryId.isEmpty());

  dropDeadEntries();

  contract_pre(std::ranges::none_of(m_entries, [&](const auto& entry) {
    return entry.action == action || entry.id == entryId;
  }));

  // keep fallback registration order sorted by display text for unknown entries
  const auto iNext = std::ranges::find_if(m_entries, [&](const auto& entry) {
    return entry.action && toolSidebarEntryLess(*action, *entry.action);
  });
  m_entries.insert(iNext, RegisteredEntry{entryId, action});

  connect(action, &QObject::destroyed, this, [this, entryId]() {
    onEntryDestroyed(entryId);
  });

  if (m_batchUpdateDepth == 0)
  {
    reconcileLayoutFromPreferences();
    rebuildStrip();
  }
}

void ToolSidebar::beginBatchUpdate()
{
  ++m_batchUpdateDepth;
}

void ToolSidebar::endBatchUpdate()
{
  if (m_batchUpdateDepth > 0 && --m_batchUpdateDepth == 0)
  {
    reconcileLayoutFromPreferences();
    rebuildStrip();
  }
}

void ToolSidebar::clearEntries()
{
  clearButtonEventFilters();
  clearIslandGaps();
  for (const auto& entry : m_entries)
  {
    if (entry.action)
    {
      entry.action->disconnect(this);
      removeAction(entry.action.data());
    }
  }
  m_entries.clear();
  m_layout.islands.clear();
  m_dropTarget.reset();
  m_dragEntryId.clear();
  m_dragButton = nullptr;
  m_suppressedButton = nullptr;
}

void ToolSidebar::addEntry(QAction* action)
{
  contract_pre(action != nullptr);

  auto baseId = entryKey(*action);
  if (baseId == QStringLiteral("TextureDoc..."))
  {
    baseId = QString::fromLatin1(TextureDocSidebarEntryId);
  }
  else if (baseId.isEmpty())
  {
    baseId = QStringLiteral("Entry");
  }

  dropDeadEntries();
  auto uniqueId = baseId;
  int suffix = 2;
  while (hasEntry(uniqueId))
  {
    uniqueId = QStringLiteral("%1#%2").arg(baseId).arg(suffix++);
  }

  addEntry(uniqueId, action);
}

std::vector<QAction*> ToolSidebar::entries() const
{
  auto result = std::vector<QAction*>{};
  for (const auto& island : m_layout.islands)
  {
    for (const auto& id : island)
    {
      if (isToolSidebarEntryHidden(m_layout, id))
      {
        continue;
      }
      if (auto* action = findActionById(id))
      {
        result.push_back(action);
      }
    }
  }
  return result;
}

ToolSidebarLayoutConfig ToolSidebar::layoutConfig() const
{
  return m_layout;
}

void ToolSidebar::setLayoutConfig(const ToolSidebarLayoutConfig& config)
{
  dropDeadEntries();

  auto reconciled = reconcileToolSidebarLayout(config, registeredIds());
  if (reconciled == m_layout)
  {
    return;
  }

  m_layout = std::move(reconciled);

  const auto serialized = serializeToolSidebarLayout(m_layout);
  if (serialized != pref(Preferences::ToolSidebarLayout))
  {
    m_updatingPreferences = true;
    const auto resetGuard = kdl::invoke_later{[this] { m_updatingPreferences = false; }};
    PreferenceManager::instance().setAndSave(Preferences::ToolSidebarLayout, serialized);
  }

  rebuildStrip();
  emit layoutChanged();
}

bool ToolSidebar::performDropForTesting(const QString& entryId, const QPoint& localPos)
{
  if (m_locked || !m_expanded || entryId.isEmpty() || !hasEntry(entryId))
  {
    return false;
  }

  const auto target = computeDropTarget(localPos);
  if (!target)
  {
    return false;
  }

  applyDropTarget(entryId, *target);
  return true;
}

void ToolSidebar::paintEvent(QPaintEvent* /* event */)
{
  // A lone left toolbar always spans the full height of the window, and both the system
  // style and Fusion would paint that column as a bordered panel. The strip itself stays
  // transparent and paints only its distinct rounded island pills and active drag target.
  if (!m_expanded)
  {
    return;
  }

  auto painter = QPainter{this};
  painter.setRenderHint(QPainter::Antialiasing, true);

  const auto windowColor = palette().color(QPalette::Window);
  const auto windowText = palette().color(QPalette::WindowText);
  const auto midColor = palette().color(QPalette::Mid);
  const bool isDark = windowColor.lightness() < 128;
  const bool hasContrastingMid =
    std::abs(midColor.lightness() - windowColor.lightness()) >= 35;

  auto fillColor =
    isDark ? blendColors(windowColor, windowText, 0.06) : windowColor.darker(106);
  fillColor.setAlpha(isDark ? 200 : 140);

  auto borderColor =
    hasContrastingMid ? midColor : blendColors(windowColor, windowText, 0.26);
  borderColor.setAlpha(hasContrastingMid ? 200 : (isDark ? 195 : 165));

  const auto dividerColor = hasContrastingMid
                              ? blendColors(windowColor, midColor, 0.85)
                              : blendColors(windowColor, windowText, 0.38);

  const int pillWidth = std::max(0, width() - 4);
  if (pillWidth > 2)
  {
    painter.setBrush(fillColor);
    painter.setPen(QPen{borderColor, 1.0});

    auto prevIslandBottom = std::optional<int>{};
    auto dividerYs = std::vector<qreal>{};

    for (const auto& island : m_layout.islands)
    {
      int minTop = std::numeric_limits<int>::max();
      int maxBottom = std::numeric_limits<int>::min();
      bool hasVisibleButton = false;

      for (const auto& id : island)
      {
        auto* action = findActionById(id);
        auto* widget = action ? widgetForAction(action) : nullptr;
        if (widget && widget->isVisible() && !widget->geometry().isEmpty())
        {
          minTop = std::min(minTop, widget->geometry().top());
          maxBottom = std::max(maxBottom, widget->geometry().bottom());
          hasVisibleButton = true;
        }
      }

      if (hasVisibleButton)
      {
        const int top = std::max(1, minTop - 2);
        const int bottom = std::min(height() - 2, maxBottom + 2);
        const int rectHeight = std::max(0, bottom - top + 1);
        if (rectHeight > 2)
        {
          if (prevIslandBottom && top > *prevIslandBottom + 1)
          {
            dividerYs.push_back(static_cast<qreal>(*prevIslandBottom + top + 1) * 0.5);
          }

          const auto pillRect = QRectF{
            2.5,
            static_cast<qreal>(top) + 0.5,
            static_cast<qreal>(pillWidth) - 1.0,
            static_cast<qreal>(rectHeight) - 1.0,
          };
          painter.drawRoundedRect(pillRect, 6.0, 6.0);
          prevIslandBottom = bottom;
        }
      }
    }

    if (!dividerYs.empty() && width() > 12)
    {
      auto dividerPen = QPen{dividerColor, 2.0};
      dividerPen.setCapStyle(Qt::RoundCap);
      painter.setPen(dividerPen);
      painter.setBrush(Qt::NoBrush);
      const qreal x1 = 6.0;
      const qreal x2 = static_cast<qreal>(width()) - 6.0;
      for (const qreal y : dividerYs)
      {
        painter.drawLine(QPointF{x1, y}, QPointF{x2, y});
      }
    }
  }

  if (m_dropTarget)
  {
    const auto accent = palette().color(QPalette::Highlight);
    if (m_dropTarget->createNewIsland)
    {
      auto pillFill = accent;
      pillFill.setAlpha(75);
      auto pillBorder = accent;
      pillBorder.setAlpha(220);

      painter.setBrush(pillFill);
      painter.setPen(QPen{pillBorder, 1.0});
      const auto indicator = QRectF{
        3.5,
        static_cast<qreal>(m_dropTarget->indicatorRect.top()) + 0.5,
        static_cast<qreal>(std::max(0, width() - 7)),
        static_cast<qreal>(std::max(4, m_dropTarget->indicatorRect.height())) - 1.0,
      };
      painter.drawRoundedRect(indicator, 3.0, 3.0);
    }
    else
    {
      painter.setPen(Qt::NoPen);
      painter.setBrush(accent);
      const auto barRect = QRect{
        4,
        m_dropTarget->indicatorY - 1,
        std::max(0, width() - 8),
        2,
      };
      painter.drawRoundedRect(barRect, 1, 1);
    }
  }
}

bool ToolSidebar::eventFilter(QObject* watched, QEvent* event)
{
  auto* button = qobject_cast<QToolButton*>(watched);
  if (!button || !event)
  {
    return QToolBar::eventFilter(watched, event);
  }

  const auto entryId = findEntryIdForAction(button->defaultAction());
  if (entryId.isEmpty())
  {
    return QToolBar::eventFilter(watched, event);
  }

  if (m_suppressedButton == button)
  {
    if (event->type() == QEvent::MouseMove)
    {
      button->setDown(false);
      return true;
    }
    if (event->type() == QEvent::MouseButtonRelease)
    {
      m_suppressedButton = nullptr;
      button->setDown(false);
      return true;
    }
    if (event->type() == QEvent::MouseButtonPress)
    {
      m_suppressedButton = nullptr;
    }
  }

  if (m_locked)
  {
    return QToolBar::eventFilter(watched, event);
  }

  switch (event->type())
  {
  case QEvent::MouseButtonPress: {
    const auto* mouseEvent = static_cast<QMouseEvent*>(event);
    if (mouseEvent->button() == Qt::LeftButton)
    {
      m_dragPressPos = mouseEvent->position().toPoint();
      m_dragEntryId = entryId;
      m_dragButton = button;
    }
    break;
  }
  case QEvent::MouseButtonRelease: {
    m_dragEntryId.clear();
    m_dragButton = nullptr;
    break;
  }
  case QEvent::MouseMove: {
    const auto* mouseEvent = static_cast<QMouseEvent*>(event);
    if (
      (mouseEvent->buttons() & Qt::LeftButton) && !m_dragEntryId.isEmpty()
      && m_dragButton == button
      && (mouseEvent->position().toPoint() - m_dragPressPos).manhattanLength()
           >= QApplication::startDragDistance())
    {
      const auto dragId = m_dragEntryId;
      m_dragEntryId.clear();
      m_dragButton = nullptr;
      m_suppressedButton = button;
      button->setDown(false);

      auto* drag = new QDrag{this};
      auto* mimeData = new QMimeData{};
      mimeData->setData(QString::fromLatin1(ToolSidebarDragMimeType), dragId.toUtf8());
      drag->setMimeData(mimeData);

      if (auto* action = findActionById(dragId); action && !action->icon().isNull())
      {
        const auto pixmap = action->icon().pixmap(QSize{24, 24});
        if (!pixmap.isNull())
        {
          const auto logical = pixmap.deviceIndependentSize();
          drag->setPixmap(pixmap);
          drag->setHotSpot(QPoint{
            static_cast<int>(std::lround(logical.width() * 0.5)),
            static_cast<int>(std::lround(logical.height() * 0.5))});
        }
      }

      const auto self = QPointer<ToolSidebar>{this};
      m_dragInProgress = true;
      m_deferredRebuild = false;
      drag->exec(Qt::MoveAction);
      if (self)
      {
        self->m_dragInProgress = false;
        self->m_dropTarget.reset();
        if (!(QGuiApplication::mouseButtons() & Qt::LeftButton))
        {
          self->m_suppressedButton = nullptr;
        }
        if (self->m_deferredRebuild)
        {
          self->m_deferredRebuild = false;
          self->rebuildStrip();
        }
        else
        {
          self->update();
        }
      }
      return true;
    }
    break;
  }
  case QEvent::ContextMenu: {
    const auto* contextEvent = static_cast<QContextMenuEvent*>(event);
    showEntryContextMenu(entryId, contextEvent->globalPos());
    return true;
  }
  default:
    break;
  }

  return QToolBar::eventFilter(watched, event);
}

void ToolSidebar::dragEnterEvent(QDragEnterEvent* event)
{
  if (m_locked || !m_expanded)
  {
    event->ignore();
    return;
  }

  const auto entryId = extractDragEntryId(event->mimeData());
  if (entryId.isEmpty() || !hasEntry(entryId))
  {
    event->ignore();
    return;
  }

  m_dropTarget = computeDropTarget(event->position().toPoint());
  update();
  event->acceptProposedAction();
}

void ToolSidebar::dragMoveEvent(QDragMoveEvent* event)
{
  if (m_locked || !m_expanded)
  {
    if (m_dropTarget.has_value())
    {
      m_dropTarget.reset();
      update();
    }
    event->ignore();
    return;
  }

  const auto entryId = extractDragEntryId(event->mimeData());
  if (entryId.isEmpty() || !hasEntry(entryId))
  {
    if (m_dropTarget.has_value())
    {
      m_dropTarget.reset();
      update();
    }
    event->ignore();
    return;
  }

  const auto newTarget = computeDropTarget(event->position().toPoint());
  if (newTarget != m_dropTarget)
  {
    m_dropTarget = newTarget;
    update();
  }
  if (m_dropTarget)
  {
    event->acceptProposedAction();
  }
  else
  {
    event->ignore();
  }
}

void ToolSidebar::dragLeaveEvent(QDragLeaveEvent* /* event */)
{
  m_dropTarget.reset();
  update();
}

void ToolSidebar::dropEvent(QDropEvent* event)
{
  const auto clearIndicator = kdl::invoke_later{[this] {
    m_dropTarget.reset();
    update();
  }};

  if (m_locked || !m_expanded)
  {
    event->ignore();
    return;
  }

  const auto entryId = extractDragEntryId(event->mimeData());
  if (entryId.isEmpty() || !hasEntry(entryId))
  {
    event->ignore();
    return;
  }

  const auto target = computeDropTarget(event->position().toPoint());
  if (!target)
  {
    event->ignore();
    return;
  }

  applyDropTarget(entryId, *target);
  event->acceptProposedAction();
}

void ToolSidebar::applyExpanded(const bool expanded)
{
  m_expanded = expanded;

  if (!expanded)
  {
    m_dropTarget.reset();
    m_dragEntryId.clear();
    m_dragButton = nullptr;
  }

  rebuildStrip();

  if (expanded)
  {
    m_expandAction->setIcon(loadSVGIcon("ToolSidebarCollapse.svg"));
    m_expandAction->setText(tr("Collapse Tool Sidebar"));
  }
  else
  {
    m_expandAction->setIcon(loadSVGIcon("ToolSidebarExpand.svg"));
    m_expandAction->setText(tr("Expand Tool Sidebar"));
  }
}

void ToolSidebar::applyLocked(const bool locked)
{
  m_locked = locked;

  if (m_locked)
  {
    m_dragEntryId.clear();
    m_dragButton = nullptr;
    m_dropTarget.reset();
  }

  if (m_lockAction)
  {
    m_lockAction->setChecked(m_locked);
    m_lockAction->setIcon(loadSVGIcon(m_locked ? "Lock_on.svg" : "Lock_off.svg"));
    const auto tip = m_locked
                       ? tr("Unlock Tool Sidebar (allow rearranging icons)")
                       : tr("Lock Tool Sidebar (prevent rearranging icons)");
    m_lockAction->setText(tip);
    m_lockAction->setToolTip(tip);
  }

  update();
}

void ToolSidebar::rebuildStrip()
{
  if (m_dragInProgress)
  {
    m_deferredRebuild = true;
    return;
  }

  clearButtonEventFilters();
  dropDeadEntries();

  // the entries are shared with menus, so the strip never hides them; it takes them out
  for (const auto& entry : m_entries)
  {
    if (entry.action)
    {
      removeAction(entry.action);
    }
  }

  clearIslandGaps();

  if (m_expanded)
  {
    bool hasPrevVisibleIsland = false;
    size_t gapCount = 0u;
    for (size_t islandIdx = 0u; islandIdx < m_layout.islands.size(); ++islandIdx)
    {
      const auto& island = m_layout.islands[islandIdx];
      std::vector<QAction*> visibleIslandActions;
      visibleIslandActions.reserve(island.size());

      for (const auto& id : island)
      {
        if (isToolSidebarEntryHidden(m_layout, id))
        {
          continue;
        }
        if (auto* action = findActionById(id))
        {
          visibleIslandActions.push_back(action);
        }
      }

      if (visibleIslandActions.empty())
      {
        continue;
      }

      if (hasPrevVisibleIsland)
      {
        auto* gap = new QWidget{};
        gap->setObjectName(QStringLiteral("MapWindow_ToolSidebar_IslandGap_%1")
                             .arg(static_cast<qulonglong>(gapCount++)));
        gap->setFixedHeight(IslandGapHeight);
        gap->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        gap->setFocusPolicy(Qt::NoFocus);
        gap->setAttribute(Qt::WA_TransparentForMouseEvents);

        auto* gapAction = insertWidget(m_spacerAction, gap);
        m_islandGapActions.emplace_back(gapAction);
      }

      for (auto* action : visibleIslandActions)
      {
        insertAction(m_spacerAction, action);
        if (auto* button = widgetForAction(action))
        {
          button->installEventFilter(this);
          m_filteredButtons.emplace_back(button);
        }
      }

      hasPrevVisibleIsland = true;
    }
  }

  if (m_spacerAction)
  {
    m_spacerAction->setVisible(m_expanded);
  }
  if (m_lockWidgetAction)
  {
    m_lockWidgetAction->setVisible(m_expanded);
  }

  updateGeometry();
  update();
}

void ToolSidebar::clearIslandGaps()
{
  for (auto& gapAction : m_islandGapActions)
  {
    if (gapAction)
    {
      removeAction(gapAction);
      delete gapAction;
    }
  }
  m_islandGapActions.clear();
}

void ToolSidebar::clearButtonEventFilters()
{
  for (auto& button : m_filteredButtons)
  {
    if (button)
    {
      button->removeEventFilter(this);
    }
  }
  m_filteredButtons.clear();
}

void ToolSidebar::dropDeadEntries()
{
  std::erase_if(m_entries, [](const auto& entry) { return entry.action.isNull(); });
}

void ToolSidebar::onEntryDestroyed(const QString& entryId)
{
  std::erase_if(m_entries, [&](const auto& entry) {
    return entry.id == entryId || entry.action.isNull();
  });
  reconcileLayoutFromPreferences();
  rebuildStrip();
}

std::vector<QString> ToolSidebar::registeredIds() const
{
  auto ids = std::vector<QString>{};
  ids.reserve(m_entries.size());
  for (const auto& entry : m_entries)
  {
    if (entry.action)
    {
      ids.push_back(entry.id);
    }
  }
  return ids;
}

QAction* ToolSidebar::findActionById(const QString& entryId) const
{
  const auto it = std::ranges::find_if(m_entries, [&](const auto& entry) {
    return entry.id == entryId && !entry.action.isNull();
  });
  return it != m_entries.end() ? it->action.data() : nullptr;
}

QString ToolSidebar::findEntryIdForAction(const QAction* action) const
{
  if (!action)
  {
    return {};
  }
  const auto it = std::ranges::find_if(m_entries, [&](const auto& entry) {
    return entry.action.data() == action;
  });
  return it != m_entries.end() ? it->id : QString{};
}

bool ToolSidebar::hasEntry(const QString& entryId) const
{
  return findActionById(entryId) != nullptr;
}

void ToolSidebar::reconcileLayoutFromPreferences()
{
  const auto saved = parseToolSidebarLayout(pref(Preferences::ToolSidebarLayout));
  m_layout = reconcileToolSidebarLayout(saved, registeredIds());
}

void ToolSidebar::preferenceDidChange(const std::filesystem::path& path)
{
  if (m_updatingPreferences)
  {
    return;
  }

  if (path == Preferences::ToolSidebarLayout.path)
  {
    dropDeadEntries();
    const auto saved = parseToolSidebarLayout(pref(Preferences::ToolSidebarLayout));
    auto reconciled = reconcileToolSidebarLayout(saved, registeredIds());
    if (reconciled != m_layout)
    {
      m_layout = std::move(reconciled);
      rebuildStrip();
      emit layoutChanged();
    }
  }
  else if (path == Preferences::ToolSidebarLocked.path)
  {
    const bool newLocked = pref(Preferences::ToolSidebarLocked);
    if (newLocked != m_locked)
    {
      applyLocked(newLocked);
      emit lockedChanged(newLocked);
    }
  }
}

std::optional<ToolSidebar::DropTarget> ToolSidebar::computeDropTarget(
  const QPoint& localPos) const
{
  if (!m_expanded || m_layout.islands.empty())
  {
    return std::nullopt;
  }

  struct ButtonSlot
  {
    size_t entryIndex = 0u;
    QRect rect;
  };

  struct IslandGeometry
  {
    size_t islandIndex = 0u;
    std::vector<ButtonSlot> buttons;
    int top = 0;
    int bottom = 0;
  };

  auto islandGeoms = std::vector<IslandGeometry>{};
  islandGeoms.reserve(m_layout.islands.size());

  for (size_t i = 0u; i < m_layout.islands.size(); ++i)
  {
    auto geom = IslandGeometry{};
    geom.islandIndex = i;
    int minTop = std::numeric_limits<int>::max();
    int maxBottom = std::numeric_limits<int>::min();

    for (size_t j = 0u; j < m_layout.islands[i].size(); ++j)
    {
      auto* action = findActionById(m_layout.islands[i][j]);
      auto* widget = action ? widgetForAction(action) : nullptr;
      if (widget && widget->isVisible() && !widget->geometry().isEmpty())
      {
        const auto rect = widget->geometry();
        minTop = std::min(minTop, rect.top());
        maxBottom = std::max(maxBottom, rect.bottom());
        geom.buttons.push_back(ButtonSlot{j, rect});
      }
    }

    if (!geom.buttons.empty())
    {
      geom.top = minTop;
      geom.bottom = maxBottom;
      islandGeoms.push_back(std::move(geom));
    }
  }

  if (islandGeoms.empty())
  {
    return std::nullopt;
  }

  const int y = localPos.y();
  const int indicatorWidth = std::max(0, width() - 4);

  // Above the top of island 0 -> new island at index 0
  if (y < islandGeoms.front().top)
  {
    const int gapHeight = std::max(4, islandGeoms.front().top - 1);
    return DropTarget{
      0u,
      0u,
      true,
      0,
      QRect{2, 1, indicatorWidth, gapHeight},
    };
  }

  // Inter-island gaps -> new island between adjacent islands
  for (size_t i = 0u; i + 1u < islandGeoms.size(); ++i)
  {
    const int prevBottom = islandGeoms[i].bottom;
    const int nextTop = islandGeoms[i + 1u].top;
    if (y > prevBottom && y < nextTop)
    {
      const int top = prevBottom + 2;
      const int height = std::max(6, nextTop - prevBottom - 4);
      return DropTarget{
        islandGeoms[i].islandIndex + 1u,
        0u,
        true,
        0,
        QRect{2, top, indicatorWidth, height},
      };
    }
  }

  // Below the last island (in the spacer area above bottom controls) -> new island at end
  const int lastBottom = islandGeoms.back().bottom;
  if (y > lastBottom)
  {
    const auto hitsBottomControl = [&](const QWidget* control) {
      return control && control->isVisible() && !control->geometry().isEmpty()
             && control->geometry().top() > lastBottom && y >= control->geometry().top();
    };
    const auto* lockWidget =
      m_lockWidgetAction ? widgetForAction(m_lockWidgetAction) : nullptr;
    const auto* expandWidget =
      m_expandAction ? widgetForAction(m_expandAction) : nullptr;
    const auto* extWidget = findChild<QWidget*>(QStringLiteral("qt_toolbar_ext_button"));
    if (
      hitsBottomControl(lockWidget) || hitsBottomControl(expandWidget)
      || hitsBottomControl(extWidget))
    {
      return std::nullopt;
    }

    return DropTarget{
      islandGeoms.back().islandIndex + 1u,
      0u,
      true,
      0,
      QRect{2, lastBottom + 4, indicatorWidth, 8},
    };
  }

  // Inside an island -> insert before or after the nearest button based on vertical midpoint
  for (const auto& geom : islandGeoms)
  {
    if (y >= geom.top && y <= geom.bottom)
    {
      size_t bestIdx = 0u;
      int bestDist = std::numeric_limits<int>::max();
      for (size_t k = 0u; k < geom.buttons.size(); ++k)
      {
        const auto& rect = geom.buttons[k].rect;
        if (y >= rect.top() && y <= rect.bottom())
        {
          bestIdx = k;
          break;
        }
        const int centerY = rect.top() + rect.height() / 2;
        const int dist = std::abs(y - centerY);
        if (dist < bestDist)
        {
          bestDist = dist;
          bestIdx = k;
        }
      }

      const auto& slot = geom.buttons[bestIdx];
      const int midY = slot.rect.top() + slot.rect.height() / 2;
      if (y < midY)
      {
        const int indicatorY =
          bestIdx == 0u
            ? (slot.rect.top() - 1)
            : ((geom.buttons[bestIdx - 1u].rect.bottom() + slot.rect.top()) / 2);
        return DropTarget{
          geom.islandIndex,
          slot.entryIndex,
          false,
          indicatorY,
          QRect{},
        };
      }
      else
      {
        const int indicatorY =
          bestIdx + 1u == geom.buttons.size()
            ? (slot.rect.bottom() + 1)
            : ((slot.rect.bottom() + geom.buttons[bestIdx + 1u].rect.top()) / 2);
        return DropTarget{
          geom.islandIndex,
          slot.entryIndex + 1u,
          false,
          indicatorY,
          QRect{},
        };
      }
    }
  }

  return std::nullopt;
}

void ToolSidebar::applyDropTarget(const QString& entryId, const DropTarget& target)
{
  const auto updated = target.createNewIsland
                         ? moveToolSidebarEntryToNewIsland(
                             m_layout, entryId, target.islandIndex)
                         : moveToolSidebarEntry(
                             m_layout, entryId, target.islandIndex, target.entryIndex);
  setLayoutConfig(updated);
}

void ToolSidebar::showEntryContextMenu(const QString& entryId, const QPoint& globalPos)
{
  if (m_locked)
  {
    return;
  }

  size_t currentIsland = m_layout.islands.size();
  for (size_t i = 0u; i < m_layout.islands.size(); ++i)
  {
    if (std::ranges::find(m_layout.islands[i], entryId) != m_layout.islands[i].end())
    {
      currentIsland = i;
      break;
    }
  }

  // Do not parent a stack-allocated QMenu to `this`, otherwise destroying ToolSidebar
  // while `menu.exec()` is running would call `delete` on the stack object.
  auto menu = QMenu{};
  menu.setPalette(palette());
  auto islandActions = std::vector<std::pair<QAction*, size_t>>{};
  for (size_t i = 0u; i < m_layout.islands.size(); ++i)
  {
    auto* moveAction =
      menu.addAction(tr("Move to Island %1").arg(static_cast<qulonglong>(i + 1u)));
    moveAction->setEnabled(i != currentIsland);
    islandActions.emplace_back(moveAction, i);
  }

  menu.addSeparator();
  auto* newIslandAction = menu.addAction(tr("Move to New Island"));
  if (
    currentIsland + 1u == m_layout.islands.size()
    && m_layout.islands[currentIsland].size() == 1u)
  {
    newIslandAction->setEnabled(false);
  }
  menu.addSeparator();
  auto* resetAction = menu.addAction(tr("Reset Sidebar Layout"));

  const auto layoutSnapshot = m_layout;
  const auto self = QPointer<ToolSidebar>{this};
  auto* chosen = menu.exec(globalPos);
  if (!self || !chosen || self->m_locked)
  {
    return;
  }

  if (chosen == resetAction)
  {
    self->dropDeadEntries();
    if (!pref(Preferences::ToolSidebarLayout).empty())
    {
      self->m_updatingPreferences = true;
      const auto resetGuard =
        kdl::invoke_later{[self] { if (self) { self->m_updatingPreferences = false; } }};
      PreferenceManager::instance().setAndSave(
        Preferences::ToolSidebarLayout, std::string{});
    }
    const auto prevLayout = self->m_layout;
    self->reconcileLayoutFromPreferences();
    if (self->m_layout != prevLayout)
    {
      self->rebuildStrip();
      emit self->layoutChanged();
    }
    return;
  }

  if (self->m_layout != layoutSnapshot)
  {
    return;
  }

  if (chosen == newIslandAction)
  {
    self->setLayoutConfig(moveToolSidebarEntryToNewIsland(
      self->m_layout, entryId, self->m_layout.islands.size()));
    return;
  }

  for (const auto& [action, islandIdx] : islandActions)
  {
    if (chosen == action && islandIdx < self->m_layout.islands.size())
    {
      self->setLayoutConfig(moveToolSidebarEntry(
        self->m_layout, entryId, islandIdx, self->m_layout.islands[islandIdx].size()));
      return;
    }
  }
}

bool toolSidebarEntryLess(const QAction& lhs, const QAction& rhs)
{
  return QString::localeAwareCompare(entryKey(lhs), entryKey(rhs)) < 0;
}

} // namespace tb::ui
