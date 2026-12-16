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

#include "base/NotifierConnection.h"
#include "base/Result.h"
#include "mdl/Light.h"
#include "mdl/LightPresets.h"
#include "ui/TabBook.h"

#include <filesystem>
#include <memory>
#include <string>

class QCloseEvent;
class QHideEvent;
class QTimer;

namespace tb::ui
{
class AppController;
class MapDocument;

/**
 * The "Presets" tab of the Light Editor panel. Lets the mapper configure one emitter
 * preset per light kind (Point, Spot, Sun), choose the default kind for newly placed
 * lights, save/load presets to a text file, toggle which fields are included, and apply a
 * preset across all matching lights in the map in one undo step. Usable with nothing
 * selected.
 */
class LightPresetsPage : public TabBookPage
{
  Q_OBJECT
private:
  struct Controls;

  AppController& m_appController;
  MapDocument& m_document;

  std::string m_gameName;
  mdl::LightPresetConfig m_config;
  mdl::LightType m_selectedKind = mdl::LightType::Point;
  bool m_committing = false;
  bool m_commitPending = false;

  QTimer* m_commitTimer = nullptr;
  std::unique_ptr<Controls> m_controls;
  NotifierConnection m_notifierConnection;

public:
  LightPresetsPage(
    AppController& appController, MapDocument& document, QWidget* parent = nullptr);
  ~LightPresetsPage() override;

  const mdl::LightPresetConfig& config() const;
  mdl::LightType selectedKind() const;

  Result<void> savePresetsToPath(const std::filesystem::path& path);
  Result<void> loadPresetsFromPath(const std::filesystem::path& path);

protected:
  void hideEvent(QHideEvent* event) override;
  void closeEvent(QCloseEvent* event) override;

private:
  void createGui();
  void connectControls();
  void connectObservers();

  void loadFromGameInfo();
  void updateControls();
  void scheduleCommit();
  void flushPendingCommit();
  void commitConfig();
  void setAllApplyFields(bool checked);
  void savePresetsToFile();
  void loadPresetsFromFile();
  void applyPresetToMap(mdl::LightType type);
};

} // namespace tb::ui
