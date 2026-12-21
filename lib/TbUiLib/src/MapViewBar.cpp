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

#include "ui/MapViewBar.h"

#include <QAbstractSpinBox>
#include <QChildEvent>
#include <QComboBox>
#include <QEvent>
#include <QFrame>
#include <QHBoxLayout>
#include <QResizeEvent>
#include <QScrollArea>
#include <QScrollBar>
#include <QShowEvent>
#include <QSizePolicy>
#include <QStackedLayout>
#include <QWheelEvent>
#include <QtSystemDetection>

#include "base/PreferenceManager.h"
#include "prefs/Preferences.h"
#include "ui/MapDocument.h"
#include "ui/ViewConstants.h"
#include "ui/ViewEditor.h"

#include <algorithm>

namespace tb::ui
{
namespace
{

/**
 * Frameless horizontal scroll container for the MapViewBar tool pages. Reports zero
 * minimum/preferred width so wide tool pages (e.g. DrawShapeTool Stairs/Arch) never
 * inflate MapViewBar or MapWindow past the viewport width, while preserving the exact
 * natural vertical height of the tool pages and supporting wheel scrolling when needed.
 */
class HorizontalToolScrollArea : public QScrollArea
{
private:
  QStackedLayout* m_toolBook = nullptr;

public:
  explicit HorizontalToolScrollArea(QStackedLayout* toolBook, QWidget* parent = nullptr)
    : QScrollArea{parent}
    , m_toolBook{toolBook}
  {
    setFrameShape(QFrame::NoFrame);
    setWidgetResizable(false);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    setAutoFillBackground(false);
    if (auto* vp = viewport())
    {
      vp->setAutoFillBackground(false);
    }
  }

  void installWheelFiltersRecursively(QObject* root)
  {
    if (!root)
    {
      return;
    }
    root->installEventFilter(this);
    for (auto* child : root->children())
    {
      installWheelFiltersRecursively(child);
    }
  }

  int currentPageHeight(const bool includeSizeHint) const
  {
    // Use a consistent baseline height across single-row tool pages so switching
    // between Select/Empty/DrawShape never causes 1-10 px vertical jitter and
    // OpenGL FBO reallocations, while still never letting an inactive tall page
    // inflate the bar.
    constexpr int MaxSingleRowBarHeight = 40;
    int bestH = 0;
    if (m_toolBook)
    {
      for (int i = 0; i < m_toolBook->count(); ++i)
      {
        if (const auto* page = m_toolBook->widget(i))
        {
          const int pageMinH = std::max(0, page->minimumSizeHint().height());
          const int pageH =
            includeSizeHint ? std::max(pageMinH, page->sizeHint().height()) : pageMinH;
          if (pageH <= MaxSingleRowBarHeight)
          {
            bestH = std::max(bestH, pageH);
          }
        }
      }
    }
    const auto* target =
      (m_toolBook && m_toolBook->currentWidget()) ? m_toolBook->currentWidget() : widget();
    if (target)
    {
      const int curMinH = std::max(0, target->minimumSizeHint().height());
      const int curH =
        includeSizeHint ? std::max(curMinH, target->sizeHint().height()) : curMinH;
      bestH = std::max(bestH, curH);
    }
    return bestH;
  }

  QSize minimumSizeHint() const override
  {
    return QSize{0, currentPageHeight(false)};
  }

  QSize sizeHint() const override
  {
    return QSize{0, currentPageHeight(true)};
  }

  void syncContentSize()
  {
    auto* w = widget();
    const auto* vp = viewport();
    if (!w || !vp)
    {
      return;
    }

    const auto* currentPage = m_toolBook ? m_toolBook->currentWidget() : nullptr;
    const auto neededWidth =
      currentPage
        ? std::max(currentPage->sizeHint().width(), currentPage->minimumSizeHint().width())
        : std::max(w->sizeHint().width(), w->minimumSizeHint().width());
    const auto neededHeight = currentPageHeight(true);
    const auto targetSize = QSize{
      std::max(vp->width(), neededWidth), std::max(vp->height(), neededHeight)};
    if (w->size() != targetSize)
    {
      w->resize(targetSize);
    }
  }

protected:
  bool eventFilter(QObject* obj, QEvent* event) override
  {
    if (event->type() == QEvent::ChildAdded)
    {
      auto* childEvent = static_cast<QChildEvent*>(event);
      installWheelFiltersRecursively(childEvent->child());
    }
    else if (event->type() == QEvent::Wheel)
    {
      auto* childWidget = qobject_cast<QWidget*>(obj);
      const bool isSpinOrCombo =
        qobject_cast<QComboBox*>(childWidget) != nullptr
        || qobject_cast<QAbstractSpinBox*>(childWidget) != nullptr;
      if (isSpinOrCombo && !childWidget->hasFocus())
      {
        if (auto* bar = horizontalScrollBar(); bar && bar->maximum() > bar->minimum())
        {
          wheelEvent(static_cast<QWheelEvent*>(event));
          return true;
        }
      }
    }

    const auto result = QScrollArea::eventFilter(obj, event);
    if (obj == widget() && event->type() == QEvent::LayoutRequest)
    {
      syncContentSize();
      updateGeometry();
    }
    return result;
  }

  void resizeEvent(QResizeEvent* event) override
  {
    QScrollArea::resizeEvent(event);
    syncContentSize();
  }

  void showEvent(QShowEvent* event) override
  {
    QScrollArea::showEvent(event);
    syncContentSize();
  }

  void wheelEvent(QWheelEvent* event) override
  {
    if (auto* bar = horizontalScrollBar(); bar && bar->maximum() > bar->minimum())
    {
      const auto delta =
        event->angleDelta().x() != 0 ? event->angleDelta().x() : event->angleDelta().y();
      if (delta != 0)
      {
        bar->setValue(bar->value() - delta / 2);
        event->accept();
        return;
      }
    }
    QScrollArea::wheelEvent(event);
  }
};

} // namespace

MapViewBar::MapViewBar(MapDocument& document, QWidget* parent)
  : ContainerBar(Sides::BottomSide, parent)
{
  createGui(document);
}

QStackedLayout* MapViewBar::toolBook()
{
  return m_toolBook;
}

void MapViewBar::createGui(MapDocument& document)
{
  setAttribute(Qt::WA_MacSmallSize);
  setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);

  m_toolBook = new QStackedLayout{};
  m_toolBook->setContentsMargins(0, 0, 0, 0);

  auto* toolBookContainer = new QWidget{};
  toolBookContainer->setLayout(m_toolBook);

  auto* scrollArea = new HorizontalToolScrollArea{m_toolBook};
  scrollArea->setWidget(toolBookContainer);
  toolBookContainer->setAutoFillBackground(false);
  scrollArea->installWheelFiltersRecursively(toolBookContainer);
  m_toolBookScrollArea = scrollArea;

  connect(m_toolBook, &QStackedLayout::currentChanged, this, [scrollArea](const int) {
    if (auto* bar = scrollArea->horizontalScrollBar())
    {
      bar->setValue(0);
    }
    scrollArea->syncContentSize();
    scrollArea->updateGeometry();
  });

  m_viewEditor = new ViewPopupEditor{document};

#if defined(Q_OS_MACOS)
  const auto theme = pref(Preferences::Theme);
  const auto vMargin =
    (theme == Preferences::DarkTheme || theme == Preferences::BlackGoldTheme)
      ? LayoutConstants::MediumVMargin
      : 0;
#else
  const auto vMargin = LayoutConstants::MediumVMargin;
#endif

  auto* layout = new QHBoxLayout{};
  layout->setContentsMargins(
    LayoutConstants::WideHMargin, vMargin, LayoutConstants::WideHMargin, vMargin);
  layout->setSpacing(LayoutConstants::WideHMargin);
  layout->addWidget(m_toolBookScrollArea, 1);
  layout->addWidget(m_viewEditor, 0, Qt::AlignVCenter);

  setLayout(layout);
}

} // namespace tb::ui
