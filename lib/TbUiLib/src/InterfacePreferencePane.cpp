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

#include "ui/InterfacePreferencePane.h"

#include <QBoxLayout>
#include <QTabWidget>

#include "ui/RadialMenuCustomizationModule.h"
#include "ui/ToolbarsCustomizationModule.h"
#include "ui/UiCustomizationModule.h"
#include "ui/ViewConstants.h"

#include <algorithm>

namespace tb::ui
{

std::vector<std::unique_ptr<UiCustomizationModule>> createUiCustomizationModules(
  AppController& /*appController*/, MapDocument* /*document*/, QWidget* parent)
{
  auto modules = std::vector<std::unique_ptr<UiCustomizationModule>>{};
  modules.push_back(std::make_unique<RadialMenuCustomizationModule>(parent));
  modules.push_back(std::make_unique<ToolbarsCustomizationModule>(parent));
  // Register future UI customization modules here (one line each).
  return modules;
}

InterfacePreferencePane::InterfacePreferencePane(
  AppController& appController, MapDocument* document, QWidget* parent)
  : PreferencePane{parent}
  , m_appController{appController}
  , m_document{document}
{
  createGui();
}

void InterfacePreferencePane::createGui()
{
  m_tabWidget = new QTabWidget{this};
  m_tabWidget->setObjectName(QStringLiteral("InterfacePreferencePane_tabWidget"));

  auto modules = createUiCustomizationModules(m_appController, m_document, m_tabWidget);
  m_modules.reserve(modules.size());
  for (auto& mod : modules)
  {
    auto* rawModule = mod.release();
    m_modules.push_back(rawModule);
    m_tabWidget->addTab(rawModule, rawModule->title());
  }

  auto* layout = new QVBoxLayout{this};
  layout->setContentsMargins(
    LayoutConstants::WideHMargin,
    LayoutConstants::WideVMargin,
    LayoutConstants::WideHMargin,
    LayoutConstants::MediumVMargin);
  layout->addWidget(m_tabWidget, 1);
}

bool InterfacePreferencePane::canResetToDefaults()
{
  return true;
}

void InterfacePreferencePane::doResetToDefaults()
{
  if (auto* current = qobject_cast<UiCustomizationModule*>(m_tabWidget->currentWidget()))
  {
    current->resetToDefaults();
  }
}

void InterfacePreferencePane::updateControls()
{
  for (auto* module : m_modules)
  {
    module->updateControls();
  }
}

bool InterfacePreferencePane::validate()
{
  return std::ranges::all_of(
    m_modules, [](UiCustomizationModule* module) { return module->validate(); });
}

} // namespace tb::ui
