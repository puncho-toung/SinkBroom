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

#include <QDialog>

#include "base/NotifierConnection.h"

namespace tb::ui
{
class EntityPropertyEditor;
class MapDocument;

/**
 * Dedicated modeless floating window displaying EntityPropertyEditor (entity keys/values,
 * smart property editors, and entity documentation) separated from the sidebar Entity
 * Palette. Opens expanded to 75% of the main viewport's size centered over it.
 */
class EntityPropertiesDialog : public QDialog
{
  Q_OBJECT
private:
  MapDocument& m_document;
  EntityPropertyEditor* m_propertyEditor = nullptr;
  NotifierConnection m_notifierConnection;

public:
  explicit EntityPropertiesDialog(MapDocument& document, QWidget* parent = nullptr);
  ~EntityPropertiesDialog() override;

  EntityPropertyEditor* propertyEditor() const;

  void openForViewport(const QWidget* mainViewport);

protected:
  void showEvent(QShowEvent* event) override;
  void keyPressEvent(QKeyEvent* event) override;

private:
  void updateWindowTitle();
};

} // namespace tb::ui
