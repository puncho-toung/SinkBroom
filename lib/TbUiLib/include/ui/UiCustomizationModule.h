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

#include <QString>
#include <QWidget>

namespace tb::ui
{

/**
 * Base class for modular UI customization tabs hosted inside InterfacePreferencePane.
 *
 * Adding a new customizable UI surface (radial menu, toolbars, docks, status bar, etc.)
 * only requires implementing this interface and registering the module in
 * createUiCustomizationModules().
 */
class UiCustomizationModule : public QWidget
{
  Q_OBJECT
public:
  explicit UiCustomizationModule(QWidget* parent = nullptr)
    : QWidget{parent}
  {
  }
  ~UiCustomizationModule() override = default;

  virtual QString moduleId() const = 0;
  virtual QString title() const = 0;
  virtual void updateControls() = 0;
  virtual void resetToDefaults() = 0;
  virtual bool validate() { return true; }
};

} // namespace tb::ui
