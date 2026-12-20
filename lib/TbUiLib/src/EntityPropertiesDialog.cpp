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

#include "ui/EntityPropertiesDialog.h"

#include <QGuiApplication>
#include <QKeyEvent>
#include <QScreen>
#include <QShowEvent>
#include <QVBoxLayout>

#include "mdl/Entity.h"
#include "mdl/EntityNodeBase.h"
#include "mdl/Map.h"
#include "mdl/Selection.h"
#include "ui/EntityPropertyEditor.h"
#include "ui/MapDocument.h"

#include <algorithm>
#include <cmath>
#include <string>

namespace tb::ui
{

EntityPropertiesDialog::EntityPropertiesDialog(MapDocument& document, QWidget* parent)
  : QDialog{
      parent,
      Qt::Window | Qt::WindowTitleHint | Qt::WindowSystemMenuHint
        | Qt::WindowCloseButtonHint | Qt::WindowMinMaxButtonsHint}
  , m_document{document}
{
  setObjectName("EntityPropertiesDialog");
  setModal(false);
  setMinimumSize(420, 320);

  m_propertyEditor = new EntityPropertyEditor{m_document, this};

  auto* layout = new QVBoxLayout{};
  layout->setContentsMargins(0, 0, 0, 0);
  layout->setSpacing(0);
  layout->addWidget(m_propertyEditor, 1);
  setLayout(layout);

  m_notifierConnection +=
    m_document.selectionDidChangeNotifier.connect([this](const auto&) {
      if (isVisible())
      {
        updateWindowTitle();
      }
    });
  m_notifierConnection += m_document.nodesDidChangeNotifier.connect([this](const auto&) {
    if (isVisible())
    {
      updateWindowTitle();
    }
  });
  m_notifierConnection += m_document.documentWasLoadedNotifier.connect([this]() {
    if (isVisible())
    {
      updateWindowTitle();
    }
  });

  updateWindowTitle();
}

EntityPropertiesDialog::~EntityPropertiesDialog() = default;

EntityPropertyEditor* EntityPropertiesDialog::propertyEditor() const
{
  return m_propertyEditor;
}

void EntityPropertiesDialog::openForViewport(const QWidget* mainViewport)
{
  updateWindowTitle();

  const auto* screen = mainViewport && mainViewport->screen()
                         ? mainViewport->screen()
                         : QGuiApplication::primaryScreen();
  const auto avail = screen ? screen->availableGeometry() : QRect{0, 0, 1920, 1080};

  if (mainViewport && mainViewport->width() > 0 && mainViewport->height() > 0)
  {
    const auto targetW = std::clamp(
      static_cast<int>(std::lround(static_cast<double>(mainViewport->width()) * 0.75)),
      minimumWidth(),
      std::max(minimumWidth(), static_cast<int>(avail.width() * 0.9)));
    const auto targetH = std::clamp(
      static_cast<int>(std::lround(static_cast<double>(mainViewport->height()) * 0.75)),
      minimumHeight(),
      std::max(minimumHeight(), static_cast<int>(avail.height() * 0.9)));
    resize(targetW, targetH);

    const auto center = mainViewport->mapToGlobal(mainViewport->rect().center());
    const auto maxX = std::max(avail.left(), avail.right() - width() + 1);
    const auto maxY = std::max(avail.top(), avail.bottom() - height() + 1);
    const auto posX = std::clamp(center.x() - width() / 2, avail.left(), maxX);
    const auto posY = std::clamp(center.y() - height() / 2, avail.top(), maxY);
    move(posX, posY);
  }
  else
  {
    const auto targetW = std::clamp(
      static_cast<int>(std::lround(static_cast<double>(avail.width()) * 0.55)),
      minimumWidth(),
      avail.width());
    const auto targetH = std::clamp(
      static_cast<int>(std::lround(static_cast<double>(avail.height()) * 0.65)),
      minimumHeight(),
      avail.height());
    resize(targetW, targetH);
  }

  show();
  raise();
  activateWindow();
}

void EntityPropertiesDialog::showEvent(QShowEvent* event)
{
  QDialog::showEvent(event);
  updateWindowTitle();
}

void EntityPropertiesDialog::keyPressEvent(QKeyEvent* event)
{
  if (event && (event->key() == Qt::Key_Escape || event->matches(QKeySequence::Cancel)))
  {
    event->accept();
    return;
  }
  QDialog::keyPressEvent(event);
}

void EntityPropertiesDialog::updateWindowTitle()
{
  const auto entities = m_document.map().selection().allEntities();
  if (entities.empty())
  {
    setWindowTitle(tr("Entity Properties"));
    return;
  }

  const auto& firstClassname = entities.front()->entity().classname();
  const auto allSame =
    std::ranges::all_of(entities, [&](const auto* entityNode) {
      return entityNode->entity().classname() == firstClassname;
    });

  if (entities.size() == 1u)
  {
    setWindowTitle(
      tr("Entity Properties — %1").arg(QString::fromStdString(firstClassname)));
  }
  else if (allSame)
  {
    setWindowTitle(tr("Entity Properties — %1 (%2)")
                     .arg(QString::fromStdString(firstClassname))
                     .arg(entities.size()));
  }
  else
  {
    setWindowTitle(tr("Entity Properties (%1 entities)").arg(entities.size()));
  }
}

} // namespace tb::ui
