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

#include "ui/PreferencePane.h"

#include <memory>
#include <vector>

class QTabWidget;

namespace tb::ui
{
class AppController;
class MapDocument;
class UiCustomizationModule;

/**
 * Factory creating the built-in modular UI customization tabs hosted by
 * InterfacePreferencePane. Register new UI customization modules here (one line each).
 */
std::vector<std::unique_ptr<UiCustomizationModule>> createUiCustomizationModules(
  AppController& appController, MapDocument* document, QWidget* parent = nullptr);

class InterfacePreferencePane : public PreferencePane
{
  Q_OBJECT
private:
  AppController& m_appController;
  MapDocument* m_document = nullptr;
  QTabWidget* m_tabWidget = nullptr;
  std::vector<UiCustomizationModule*> m_modules;

public:
  InterfacePreferencePane(
    AppController& appController, MapDocument* document, QWidget* parent = nullptr);

  QTabWidget* tabWidget() const { return m_tabWidget; }
  const std::vector<UiCustomizationModule*>& modules() const { return m_modules; }

  bool canResetToDefaults() override;
  void updateControls() override;
  bool validate() override;

private:
  void createGui();
  void doResetToDefaults() override;
};

} // namespace tb::ui
