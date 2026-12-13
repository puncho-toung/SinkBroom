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

#include "ui/EntityInspector.h"

#include <QVBoxLayout>

#include "ui/EntityBrowser.h"
#include "ui/EntityDefinitionFileChooser.h"
#include "ui/SwitchableTitledPanel.h"

namespace tb::ui
{

EntityInspector::EntityInspector(
  AppController& appController, MapDocument& document, QWidget* parent)
  : SidebarPanel{parent}
{
  // no narrower than the inspector that held this page
  setMinimumWidth(350);
  createGui(appController, document);
}

EntityInspector::~EntityInspector() = default;

QString EntityInspector::panelId() const
{
  return QString::fromLatin1(PanelId);
}

QString EntityInspector::title() const
{
  return tr("Entity Palette");
}

std::filesystem::path EntityInspector::iconPath() const
{
  return "EntityInspector.svg";
}

bool EntityInspector::shownByDefault() const
{
  return true;
}

void EntityInspector::createGui(AppController& appController, MapDocument& document)
{
  auto* layout = new QVBoxLayout{};
  layout->setContentsMargins(0, 0, 0, 0);
  layout->setSpacing(0);
  layout->addWidget(createEntityBrowser(appController, document, this), 1);
  setLayout(layout);
}

QWidget* EntityInspector::createEntityBrowser(
  AppController& appController, MapDocument& document, QWidget* parent)
{
  auto* panel = new SwitchableTitledPanel{
    tr("Entity Palette"), {{tr("Palette"), tr("Settings")}}, parent};

  m_entityBrowser = new EntityBrowser{appController, document};

  auto* entityBrowserLayout = new QVBoxLayout{};
  entityBrowserLayout->setContentsMargins(0, 0, 0, 0);
  entityBrowserLayout->addWidget(m_entityBrowser, 1);
  panel->getPanel(0)->setLayout(entityBrowserLayout);

  auto* entityDefinitionFileEditor = new EntityDefinitionFileChooser{document};

  auto* entityDefinitionFileEditorLayout = new QVBoxLayout{};
  entityDefinitionFileEditorLayout->setContentsMargins(0, 0, 0, 0);
  entityDefinitionFileEditorLayout->addWidget(entityDefinitionFileEditor, 1);
  panel->getPanel(1)->setLayout(entityDefinitionFileEditorLayout);

  return panel;
}

} // namespace tb::ui
