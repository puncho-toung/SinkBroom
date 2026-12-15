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
#include "ui/SidebarPanel.h"

#include "vm/mat.h"

#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <string>

class QLabel;
class QStackedWidget;

namespace tb::mdl
{
class Entity;
struct LightProperties;
} // namespace tb::mdl

namespace tb::ui
{
class AppController;
class LightPresetsPage;
class MapDocument;
class SignalDelayer;
class TabBook;

/**
 * The sidebar panel that edits id Tech 4 lights. It applies to games whose config sets
 * entities.lightEditor, and edits the selection only if it consists of light entities.
 *
 * Page 0 tells the user what to select; page 1 is the editor. Every control writes when
 * the user changes it, as one undoable command for all selected lights, and only the
 * properties that its change alters on each light; a field in which the selected lights
 * differ shows "multi". The controls are set from the map once the event loop has
 * processed the notifications of a change while the panel can be seen, and when it is
 * shown again. The header names the light and shows what the engine reads differently
 * from what the editor shows, with a fix where there is one; a light with the legacy
 * light_origin is read-only until it is converted.
 *
 * The editor shows the volume tools first, then the light's type, volume, transform and
 * colour, then an Emitter and a Texture page with the options of each kind of light, then
 * the flags. The page follows the selected lights; a click on the Emitter or Texture tab
 * makes them lights of its kind: emitter is set, and the other emitter properties are
 * kept.
 *
 * A third page, Fog, is the engine's Fog tab (V7): the density, albedo, glow, soft sides
 * and fog pass of fog lights, and a button that makes other lights fog lights. It is no
 * kind of light: a click on its tab writes nothing, and it stays shown until the
 * selection changes or another tab is clicked.
 *
 * Its Draw volume button is the only way to the light volume tool, which is active only
 * to draw a volume: the button activates it in draw mode, follows it when it is
 * deactivated or leaves draw mode, and closing the panel deactivates it. The handles and
 * the surfaces of the light volumes work without the tool (D56).
 */
class LightEditorPanel : public SidebarPanel
{
  Q_OBJECT
private:
  struct Controls;

  AppController& m_appController;
  MapDocument& m_document;
  MapViewToolBox& m_toolBox;

  QStackedWidget* m_rootStack = nullptr;
  QLabel* m_noLightEditorLabel = nullptr;
  TabBook* m_modeTabs = nullptr;
  LightPresetsPage* m_presetsPage = nullptr;

  QStackedWidget* m_stack = nullptr;
  QLabel* m_messageLabel = nullptr;
  std::unique_ptr<Controls> m_controls;

  SignalDelayer* m_updateSignalDelayer = nullptr;

  NotifierConnection m_notifierConnection;

public:
  explicit LightEditorPanel(const SidebarContext& context, QWidget* parent = nullptr);
  ~LightEditorPanel() override;

  QString panelId() const override;
  QString title() const override;
  std::filesystem::path iconPath() const override;

  void panelShown() override;
  void panelHidden() override;

private:
  void createGui();
  QWidget* createEditorPage();
  void connectEditor();
  void connectObservers();

  void refresh();
  /**
   * Whether the panel cannot be seen: it is hidden, as in a closed dock, or it lies
   * outside its window, where Qt moves a dock that is tabbed behind another instead of
   * hiding it. A panel that is its own window is never out of sight.
   */
  bool isOutOfSight() const;
  void updateControls();
  void updateEditor();
  void updateVolumeToolButtons();

  void toggleVolumeDrawing();

  void editLights(
    const std::string& commandName,
    const std::function<void(mdl::LightProperties&)>& edit);
  void editLightEntities(
    const std::string& commandName,
    const std::function<void(const mdl::Entity&, mdl::LightProperties&)>& edit);
  /**
   * Like editLightEntities, but the edit may also return a rotation (column i is the
   * light's axis[i]) that is written with the light, in the same command.
   */
  void editOrientedLights(
    const std::string& commandName,
    const std::function<
      std::optional<vm::mat3x3d>(const mdl::Entity&, mdl::LightProperties&)>& edit);
  /**
   * Makes the selected lights lights of the kind of the given page, as a click on its tab
   * does; the Fog page is no kind, and its tab changes nothing.
   */
  void switchLightKind(int pageIndex);
  void editAngles(std::size_t component, double value);
  void removeTargetProperties(
    const std::string& commandName,
    const std::function<bool(const mdl::Entity&, const mdl::LightProperties&)>& applies);
  void convertLightOrigins();
};

} // namespace tb::ui
