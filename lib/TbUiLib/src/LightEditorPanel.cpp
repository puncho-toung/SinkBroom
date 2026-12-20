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

#include <QButtonGroup>
#include <QCheckBox>
#include <QColor>
#include <QComboBox>
#include <QLabel>
#include <QLineEdit>
#include <QPoint>
#include <QRadioButton>
#include <QRect>
#include <QSignalBlocker>
#include <QSlider>
#include <QStackedWidget>
#include <QToolButton>

#include "LightEditorPanel_local.h"

#include "base/PreferenceManager.h"
#include "mdl/Entity.h"
#include "mdl/EntityDefinition.h"
#include "mdl/EntityModelManager.h"
#include "mdl/EntityNode.h"
#include "mdl/EntityProperties.h"
#include "mdl/EntityRotation.h"
#include "mdl/GameConfig.h"
#include "mdl/GameInfo.h"
#include "mdl/Light.h"
#include "mdl/LightVolume.h"
#include "mdl/LoadMaterialCollections.h"
#include "mdl/Map.h"
#include "mdl/Map_Nodes.h"
#include "mdl/NodeContents.h"
#include "mdl/PropertyDefinition.h"
#include "mdl/Selection.h"
#include "prefs/Preferences.h"
#include "ui/ColorButton.h"
#include "ui/FormWithSectionsLayout.h"
#include "ui/LightVolumeTool.h"
#include "ui/MapDocument.h"
#include "ui/MapViewToolBox.h"
#include "ui/SignalDelayer.h"
#include "ui/SpinControl.h"
#include "ui/TabBook.h"

#include "kd/contracts.h"
#include "kd/ranges/to.h"

#include "vm/mat.h"
#include "vm/vec.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <memory>
#include <optional>
#include <ranges>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace tb::ui
{
using namespace light_editor_detail;

namespace
{

enum class PanelState
{
  NoLightEditor,
  NoLightSelected,
  NotOnlyLightsSelected,
  OnlyLightsSelected,
};

PanelState panelState(const mdl::Map& map)
{
  if (!mdl::hasLightEditor(map.gameInfo().gameConfig))
  {
    return PanelState::NoLightEditor;
  }

  // the selected entity nodes only: allEntities() also yields worldspawn for a selected
  // brush and the parent entity of a selected brush or patch
  const auto& selection = map.selection();
  const auto isLight = [](const auto* entityNode) {
    return mdl::isLightEntity(entityNode->entity());
  };

  if (selection.hasOnlyEntities() && std::ranges::all_of(selection.entities, isLight))
  {
    return PanelState::OnlyLightsSelected;
  }
  if (std::ranges::any_of(selection.entities, isLight))
  {
    return PanelState::NotOnlyLightsSelected;
  }
  return PanelState::NoLightSelected;
}

/**
 * The lights that a write changes: the selected light nodes, or none if the selection
 * does not consist of lights only. Every write reads the selection anew, because a spin
 * box that loses the focus writes after the selection has changed.
 */
std::vector<mdl::EntityNode*> selectedLightNodes(const mdl::Map& map)
{
  return panelState(map) == PanelState::OnlyLightsSelected
           ? map.selection().entities
           : std::vector<mdl::EntityNode*>{};
}

/**
 * The lights that an edit changes: the selected lights, or none if one of them has the
 * legacy light_origin, which makes the panel read-only until it is converted (D8).
 */
std::vector<mdl::EntityNode*> editableLightNodes(const mdl::Map& map)
{
  auto lightNodes = selectedLightNodes(map);
  return std::ranges::none_of(
           lightNodes,
           [](const auto* entityNode) {
             return entityNode->entity().hasProperty(mdl::LightPropertyKeys::LightOrigin);
           })
           ? lightNodes
           : std::vector<mdl::EntityNode*>{};
}

using NodesToSwap = std::vector<std::pair<mdl::Node*, mdl::NodeContents>>;

/**
 * Swaps the given contents in as one command. Returns false if nothing was swapped in,
 * because there was nothing to swap or because the command failed (a conflict between
 * linked groups).
 */
bool swapNodeContents(
  mdl::Map& map, const std::string& commandName, NodesToSwap nodesToSwap)
{
  return !nodesToSwap.empty()
         && mdl::updateNodeContents(map, commandName, std::move(nodesToSwap));
}

const auto Multi = QString{"multi"};

int sliderPosition(
  const QSlider& slider, const MultiSpinControl& spin, const double value)
{
  const auto minimum = spin.rangeMinimum();
  const auto maximum = sliderMaximum(slider, spin);
  const auto t = (std::clamp(value, minimum, maximum) - minimum) / (maximum - minimum);
  return int(std::lround(t * SliderSteps));
}

QColor toQColor(const vm::vec3d& hue)
{
  return QColor::fromRgbF(
    float(std::clamp(hue.x(), 0.0, 1.0)),
    float(std::clamp(hue.y(), 0.0, 1.0)),
    float(std::clamp(hue.z(), 0.0, 1.0)));
}

/**
 * How far the far rectangle of an off-centre spot light moves when the first box edit
 * recentres it: the largest distance between one of its far corners and the same corner
 * of the light that its own edit box gives. Nothing for a centred or degenerate spot,
 * or for one whose own edit box is refused.
 * Never for an emitter, which ignores the target keys.
 */
std::optional<double> recentreDistance(const mdl::LightProperties& light)
{
  if (
    light.type != mdl::LightType::Spot || mdl::lightUsesEmitter(light)
    || mdl::isCentredSpot(light))
  {
    return std::nullopt;
  }

  const auto frustum = mdl::spotLightFrustum(light);
  const auto box = mdl::lightEditBox(light);
  if (!frustum || !box)
  {
    return std::nullopt;
  }

  const auto edited = mdl::lightFromEditBox(light, vm::mat3x3d::identity(), *box);
  const auto recentred = edited ? mdl::spotLightFrustum(*edited) : std::nullopt;
  if (!recentred)
  {
    return std::nullopt;
  }

  auto distance = 0.0;
  for (size_t i = 0; i < frustum->farCorners.size(); ++i)
  {
    distance =
      std::max(distance, vm::length(frustum->farCorners[i] - recentred->farCorners[i]));
  }
  return distance;
}

/**
 * The entity's rotation as pitch, yaw and roll in degrees with a positive pitch pointing
 * down, the way the id Tech 4 policy writes "angles".
 */
vm::vec3d pitchYawRoll(const mdl::Entity& entity, const mdl::EntityRotationPolicy policy)
{
  const auto yawPitchRoll =
    mdl::entityYawPitchRoll(vm::mat4x4d::identity(), mdl::entityRotation(entity, policy));
  return vm::is_nan(yawPitchRoll)
           ? vm::vec3d{0, 0, 0}
           : vm::vec3d{yawPitchRoll.y(), yawPitchRoll.x(), yawPitchRoll.z()};
}

std::string formatAngles(const vm::vec3d& pitchYawRoll)
{
  return mdl::formatIdTech4Float(pitchYawRoll.x(), 2) + " "
         + mdl::formatIdTech4Float(pitchYawRoll.y(), 2) + " "
         + mdl::formatIdTech4Float(pitchYawRoll.z(), 2);
}

QString lightName(const mdl::Entity& entity)
{
  const auto* name = entity.property("name");
  return QString::fromStdString(name && !name->empty() ? *name : entity.classname());
}

/**
 * The value of the first of the given values, and whether another one differs from it.
 */
template <typename T, typename Get>
auto firstValue(const std::vector<T>& values, const Get& get)
{
  const auto value = get(values.front());
  const auto multi =
    std::ranges::any_of(values, [&](const auto& other) { return get(other) != value; });
  return std::pair{value, multi};
}

void setSpinValue(MultiSpinControl* spin, const double value, const bool multi)
{
  if (multi)
  {
    spin->setMulti();
  }
  else
  {
    spin->setLightValue(value);
  }
}

template <typename T, typename Get>
void setSpin(MultiSpinControl* spin, const std::vector<T>& values, const Get& get)
{
  const auto [value, multi] = firstValue(values, get);
  setSpinValue(spin, double(value), multi);
}

template <typename T, typename Get>
void setVec3(
  const std::array<MultiSpinControl*, 3>& spins,
  const std::vector<T>& values,
  const Get& get)
{
  for (size_t i = 0; i < 3; ++i)
  {
    setSpin(spins[i], values, [&](const auto& value) { return get(value)[i]; });
  }
}

template <typename Get>
void setSlider(
  QSlider* slider,
  MultiSpinControl* spin,
  const std::vector<mdl::LightProperties>& lights,
  const Get& get)
{
  const auto [value, multi] = firstValue(lights, get);
  setSpinValue(spin, value, multi);
  // a handle the user holds stays where the press found it, so that its release compares
  // with the position it was pressed at; the release's refresh moves it
  if (!slider->isSliderDown())
  {
    slider->setValue(sliderPosition(*slider, *spin, value));
  }
}

template <typename Get>
void setCheckBox(
  QCheckBox* checkBox, const std::vector<mdl::LightProperties>& lights, const Get& get)
{
  const auto [checked, multi] = firstValue(lights, get);
  if (multi)
  {
    // a click checks it
    checkBox->setCheckState(Qt::PartiallyChecked);
  }
  else
  {
    checkBox->setTristate(false);
    checkBox->setChecked(checked);
  }
}

template <typename Get>
void setComboBox(
  QComboBox* comboBox, const std::vector<mdl::LightProperties>& lights, const Get& get)
{
  const auto [index, multi] = firstValue(lights, get);
  comboBox->setPlaceholderText(Multi);
  comboBox->setCurrentIndex(multi ? -1 : int(index));
}

/**
 * Like setComboBox, for a combo box whose items hold their values as their data, in an
 * order of their own.
 */
template <typename Get>
void setComboBoxData(
  QComboBox* comboBox, const std::vector<mdl::LightProperties>& lights, const Get& get)
{
  const auto [value, multi] = firstValue(lights, get);
  comboBox->setPlaceholderText(Multi);
  comboBox->setCurrentIndex(multi ? -1 : comboBox->findData(int(value)));
}

void updateTextureItems(QComboBox& comboBox, const mdl::Map& map)
{
  // the pointer is replaced by every reload of the shaders, so the names are copied
  const auto shaders = map.entityModelManager().shaders();
  const auto names = shaders ? mdl::shaderNamesWithPrefix(*shaders, {"lights/", "fogs/"})
                             : std::vector<std::string>{};

  comboBox.clear();
  comboBox.addItem(EngineDefaultTexture);
  comboBox.setItemData(0, "lights/squarelight1", Qt::ToolTipRole);
  for (const auto& name : names)
  {
    comboBox.addItem(QString::fromStdString(name));
  }
}

// the fog lights among the light materials, which the Fog page offers (V7)
void updateFogMaterialItems(QComboBox& comboBox, const mdl::Map& map)
{
  const auto shaders = map.entityModelManager().shaders();
  const auto names =
    shaders ? mdl::fogLightShaderNames(*shaders) : std::vector<std::string>{};

  comboBox.clear();
  for (const auto& name : names)
  {
    comboBox.addItem(QString::fromStdString(name));
  }
}

/**
 * What the engine's Fog tab reads of the light's material (V7): nothing for an emitter, a
 * light with the engine's default material, a material that no shader has, or while no
 * shaders are loaded.
 */
std::optional<mdl::LightShaderFacts> lightShaderFactsOf(
  const mdl::Map& map, const mdl::LightProperties& light)
{
  if (mdl::lightUsesEmitter(light) || light.texture.empty())
  {
    return std::nullopt;
  }
  const auto shaders = map.entityModelManager().shaders();
  return shaders ? mdl::lightShaderFacts(*shaders, light.texture) : std::nullopt;
}

/**
 * The value and the name of no style and of each of the engine's predefined light styles,
 * like the style choices of an entity definition.
 */
StyleOptions predefinedStyleOptions()
{
  auto options = StyleOptions{};
  for (int style = -1; style < mdl::LightStyleCount; ++style)
  {
    options.emplace_back(std::to_string(style), std::string{mdl::lightStyleName(style)});
  }
  return options;
}

/**
 * Fills a style combo box with items "value: name" whose data is the value.
 */
void setStyleItems(QComboBox& comboBox, const StyleOptions& options)
{
  comboBox.clear();
  for (const auto& [value, name] : options)
  {
    comboBox.addItem(
      QString::fromStdString(value + ": " + name), QString::fromStdString(value));
  }
}

int findStyleIndex(const QComboBox& comboBox, const int style)
{
  for (int i = 0; i < comboBox.count(); ++i)
  {
    auto ok = false;
    if (comboBox.itemData(i).toString().toInt(&ok) == style && ok)
    {
      return i;
    }
  }
  return -1;
}

/**
 * The draw button's click: turns the light volume tool off if it draws, else switches it
 * to draw mode and turns it on (D20). Its handles work without it (D56).
 */
void toggleLightVolumeDrawing(MapViewToolBox& toolBox)
{
  auto& tool = toolBox.lightVolumeTool();
  if (tool.active() && tool.mode() == LightVolumeTool::Mode::Draw)
  {
    toolBox.toggleTool(tool);
  }
  else
  {
    tool.setMode(LightVolumeTool::Mode::Draw);
    if (!tool.active())
    {
      toolBox.toggleTool(tool);
    }
  }
}

/**
 * The given entity with only the properties that the given edit of its light changes
 * (lightKeyDiff), so that the light keeps its other values and a value that is written
 * unchanged is not rounded (D42), and with the given rotation written as the panel writes
 * angles. Nothing when the edit changes nothing.
 */
std::optional<mdl::Entity> editedLightEntity(
  const mdl::Entity& entity,
  const mdl::LightProperties& light,
  const std::optional<vm::mat3x3d>& rotation)
{
  // nothing to write is no copy of the entity; the light diff never touches the rotation
  // keys, so the rotation is compared with the entity's own
  const auto diff = mdl::lightKeyDiff(entity, light);
  const auto rotationUpdate =
    rotation ? mdl::lightRotationUpdate(entity, *rotation) : mdl::EntityRotationUpdate{};
  if (
    diff.set.empty() && diff.remove.empty() && !rotationUpdate.set
    && rotationUpdate.remove.empty())
  {
    return std::nullopt;
  }

  auto changed = mdl::applyLightPropertyUpdate(entity, diff);
  mdl::applyEntityRotationUpdate(changed, rotationUpdate);
  return changed == entity ? std::nullopt : std::optional{std::move(changed)};
}

} // namespace

namespace light_editor_detail
{

/**
 * Sets the range of the values that the spin box shows and writes.
 */
void MultiSpinControl::setValueRange(const double minimum, const double maximum)
{
  m_rangeMinimum = minimum;
  setRange(minimum, maximum);
}

/**
 * The lowest value that the spin box shows and writes; its minimum lies below it while
 * it shows "multi".
 */
double MultiSpinControl::rangeMinimum() const { return m_rangeMinimum; }

/**
 * Whether the spin box shows "multi": its value is the minimum below the range.
 */
bool MultiSpinControl::isMulti() const { return minimum() < m_rangeMinimum && value() == minimum(); }

/**
 * Shows "multi". It emits nothing, because it shows what the map holds.
 */
void MultiSpinControl::setMulti()
{
  const auto blocker = QSignalBlocker{this};
  setSpecialValueText(Multi);
  setMinimum(m_rangeMinimum - std::pow(10.0, -decimals()));
  setValue(minimum());
}

/**
 * Shows the value of the selected lights. It emits nothing, because it shows what the
 * map holds; raising the minimum can change the value on its own.
 */
void MultiSpinControl::setLightValue(const double value)
{
  const auto blocker = QSignalBlocker{this};
  setSpecialValueText({});
  setMinimum(m_rangeMinimum);
  setValue(value);
}

/**
 * From "multi", a step up starts at the range minimum, and a step down changes nothing
 * because the value is the lowest already. A value typed over "multi" is stepped from
 * as it is: raising the minimum first would replace it.
 */
void MultiSpinControl::stepBy(const int steps)
{
  if (isMulti() && text() == specialValueText())
  {
    if (steps <= 0)
    {
      return;
    }

    const auto blocker = QSignalBlocker{this};
    setMinimum(m_rangeMinimum);
  }

  SpinControl::stepBy(steps);
}

// a slider spans the range of its spin box's values, never the "multi" below it, up to
// its own maximum where it has one
double sliderMaximum(const QSlider& slider, const MultiSpinControl& spin)
{
  const auto maximum = slider.property(SliderMaximumProperty);
  return maximum.isValid() ? maximum.toDouble() : spin.maximum();
}

// the colour of a light is its hue times its intensity (D41); the panel shows no
// intensity below 0, which every reach factor reads as 0 too
double intensityOf(const vm::vec3d& color)
{
  return std::max(mdl::lightIntensity(color), 0.0);
}

vm::vec3d hueOf(const vm::vec3d& color)
{
  const auto intensity = intensityOf(color);
  return intensity > 0.0 ? color / intensity : vm::vec3d{1, 1, 1};
}

/**
 * Whether the given sun still has all three spot vectors. With them, the engine reads
 * neither light_radius nor light_center (d3xp/Light.cpp), so the sun has a radius of 0
 * in the game until they are removed.
 * Never for an emitter, which ignores the target keys.
 */
bool hasStaleSpotKeys(const mdl::Entity& entity, const mdl::LightProperties& light)
{
  return !mdl::lightUsesEmitter(light) && light.type == mdl::LightType::Sun
         && entity.hasProperty(mdl::LightPropertyKeys::LightTarget)
         && entity.hasProperty(mdl::LightPropertyKeys::LightRight)
         && entity.hasProperty(mdl::LightPropertyKeys::LightUp);
}

/**
 * Whether the light is a fog light, as the engine's LightIsFogLight says: not an emitter,
 * and its material has the keyword fogLight.
 */
bool isFogLight(const mdl::Map& map, const mdl::LightProperties& light)
{
  const auto facts = lightShaderFactsOf(map, light);
  return facts && facts->fogLight;
}

/**
 * Whether the map has its materials, without which no light can be told to be a fog light
 * (no game path, or a load that failed): an editor's state the engine never is in.
 */
bool materialsLoaded(const mdl::Map& map)
{
  const auto shaders = map.entityModelManager().shaders();
  return shaders && !shaders->shaders().empty();
}

} // namespace light_editor_detail

LightEditorPanel::LightEditorPanel(const SidebarContext& context, QWidget* parent)
  : SidebarPanel{parent}
  , m_appController{context.appController}
  , m_document{context.document}
  , m_toolBox{context.toolBox}
  , m_controls{std::make_unique<Controls>()}
  , m_updateSignalDelayer{new SignalDelayer{this}}
{
  createGui();
  connectEditor();
  connectObservers();
  updateControls();
}

LightEditorPanel::~LightEditorPanel() = default;

QString LightEditorPanel::panelId() const
{
  return "LightEditor";
}

QString LightEditorPanel::title() const
{
  return tr("Light Editor");
}

std::filesystem::path LightEditorPanel::iconPath() const
{
  return "LightEditor.svg";
}

void LightEditorPanel::panelShown()
{
  // not through refresh(): a panel that comes back into sight is brought up to date
  m_updateSignalDelayer->queueSignal();
}

void LightEditorPanel::panelHidden()
{
  // closing the panel closes its tool (D18); hiding it behind a tab does not
  if (auto& tool = m_toolBox.lightVolumeTool(); tool.active())
  {
    m_toolBox.toggleTool(tool);
  }
}

void LightEditorPanel::connectObservers()
{
  connect(
    m_updateSignalDelayer,
    &SignalDelayer::processSignal,
    this,
    &LightEditorPanel::updateControls);

  // the document outlives the map it holds: on load the old map is freed before these
  // notifications run, so they hold nothing of it and every update reads the map anew;
  // nodesDidChange is not observed, because it is sent inside a command, and the
  // controls are set only from the delayed update
  m_notifierConnection += m_document.documentWasLoadedNotifier.connect([&] {
    m_controls->texturesStale = true;
    refresh();
  });
  m_notifierConnection +=
    m_document.documentDidChangeNotifier.connect([&] { refresh(); });
  // a new selection shows the page of its kind, the Fog page too (V7)
  m_notifierConnection += m_document.selectionDidChangeNotifier.connect([&](const auto&) {
    m_controls->selectionChanged = true;
    refresh();
  });
  m_notifierConnection +=
    m_document.entityDefinitionsDidChangeNotifier.connect([&] { refresh(); });
  // a reload of the material collections parses the shaders again
  m_notifierConnection += m_document.materialCollectionsDidChangeNotifier.connect([&] {
    m_controls->texturesStale = true;
    refresh();
  });

  // the shaders are loaded again when the mods or the game path change
  m_notifierConnection += m_document.modsDidChangeNotifier.connect([&] {
    m_controls->texturesStale = true;
    refresh();
  });
  // of the preferences, only two matter: the game path, whose change reloads the models
  // and materials (Map::setGamePath) with no other notification, and the handle
  // threshold, which the panel shows and View Options resets; the others are ignored,
  // because the steps of a spin box or the ticks of the fly speed wheel save them, and
  // reading the light materials again walks every shader
  m_notifierConnection +=
    PreferenceManager::instance().preferenceDidChangeNotifier.connect(
      [&](const std::filesystem::path& path) {
        if (path == m_document.map().gameInfo().gamePathPreference.path)
        {
          m_controls->texturesStale = true;
          refresh();
        }
        else if (path == Preferences::LightVolumeHandleThreshold.path)
        {
          refresh();
        }
      });

  // the buttons follow the tool, which Esc, another tool or a new map also deactivate
  const auto toolChanged = [&](Tool& tool) {
    if (&tool == &m_toolBox.lightVolumeTool())
    {
      updateVolumeToolButtons();
    }
  };
  m_notifierConnection += m_toolBox.toolActivatedNotifier.connect(toolChanged);
  m_notifierConnection += m_toolBox.toolDeactivatedNotifier.connect(toolChanged);
  m_notifierConnection += m_toolBox.lightVolumeTool().modeDidChangeNotifier.connect(
    [&]() { updateVolumeToolButtons(); });
}

void LightEditorPanel::refresh()
{
  // a panel out of sight is brought up to date when it is shown (panelShown)
  if (!isOutOfSight())
  {
    m_updateSignalDelayer->queueSignal();
  }
}

bool LightEditorPanel::isOutOfSight() const
{
  if (isWindow())
  {
    return false;
  }

  const auto* topLevel = window();
  return !isVisible()
         || !QRect{mapTo(topLevel, QPoint{0, 0}), size()}.intersects(topLevel->rect());
}

void LightEditorPanel::updateControls()
{
  // a drag of the volume tool changes the light at every mouse move; the commit at its
  // end refreshes the panel
  if (m_toolBox.lightVolumeTool().isDragging())
  {
    return;
  }

  if (!mdl::hasLightEditor(m_document.map().gameInfo().gameConfig))
  {
    m_messageLabel->setText(tr("This game has no light editor"));
    m_stack->setCurrentIndex(0);
    m_rootStack->setCurrentIndex(0);
    return;
  }

  m_rootStack->setCurrentIndex(1);
  if (m_controls->modePage != SelectedModePageIndex)
  {
    return;
  }

  switch (panelState(m_document.map()))
  {
  case PanelState::NoLightEditor:
    break;
  case PanelState::NoLightSelected:
    m_messageLabel->setText(tr("Select a light"));
    m_stack->setCurrentIndex(0);
    break;
  case PanelState::NotOnlyLightsSelected:
    m_messageLabel->setText(tr("Select only lights"));
    m_stack->setCurrentIndex(0);
    break;
  case PanelState::OnlyLightsSelected:
    updateEditor();
    m_stack->setCurrentIndex(1);
    break;
  }
}

void LightEditorPanel::updateEditor()
{
  auto& c = *m_controls;
  const auto& map = m_document.map();
  const auto& entityNodes = map.selection().entities;
  contract_pre(!entityNodes.empty());

  const auto policy = map.gameInfo().gameConfig.entityConfig.rotationPolicy;
  const auto& firstEntity = entityNodes.front()->entity();
  const auto lights = entityNodes | std::views::transform([](const auto* entityNode) {
                        return mdl::parseLightProperties(entityNode->entity());
                      })
                      | kdl::ranges::to<std::vector>();
  const auto angles = entityNodes | std::views::transform([&](const auto* entityNode) {
                        return pitchYawRoll(entityNode->entity(), policy);
                      })
                      | kdl::ranges::to<std::vector>();
  const auto anyLight = [&](const auto& predicate) {
    return std::ranges::any_of(lights, predicate);
  };
  const auto allLights = [&](const auto& predicate) {
    return std::ranges::all_of(lights, predicate);
  };
  const auto anyEmitter =
    anyLight([](const auto& light) { return mdl::lightUsesEmitter(light); });
  const auto allEmitters =
    allLights([](const auto& light) { return mdl::lightUsesEmitter(light); });

  // setting a control must not write it
  auto blockers = std::vector<QSignalBlocker>{};
  blockers.reserve(c.inputs.size());
  for (auto* input : c.inputs)
  {
    blockers.emplace_back(input);
  }

  // header and notices
  c.header->setText(
    lights.size() == 1 ? tr("Light: %1").arg(lightName(firstEntity))
                       : tr("%1 lights selected: edits apply to all").arg(lights.size()));

  const auto readOnly = anyLight([](const auto& light) { return light.hasLightOrigin; });
  c.lightOriginNotice->setVisible(readOnly);
  c.editor->setEnabled(!readOnly);

  // shown after every edit until the keys are removed, because the light is read again
  c.badTargetNotice->setVisible(
    anyLight([](const auto& light) { return light.badTargetInfo; }));
  c.fixBadTarget->setEnabled(!readOnly);

  auto staleSpotKeys = false;
  for (size_t i = 0; i < lights.size(); ++i)
  {
    staleSpotKeys =
      staleSpotKeys || hasStaleSpotKeys(entityNodes[i]->entity(), lights[i]);
  }
  c.staleSpotKeysNotice->setVisible(staleSpotKeys);
  c.fixStaleSpotKeys->setEnabled(!readOnly);

  auto recentre = std::optional<double>{};
  for (const auto& light : lights)
  {
    if (const auto distance = recentreDistance(light))
    {
      recentre = std::max(recentre.value_or(0.0), *distance);
    }
  }
  // a threshold still to be written stays: the preference holds the one that it replaces
  if (!c.pendingHandleThreshold)
  {
    c.handleThreshold->setValue(
      double(pref(Preferences::LightVolumeHandleThreshold)) * 100.0);
  }
  // an emitter's handle box is its volume, without a threshold
  c.handleThreshold->setEnabled(!allEmitters);

  c.offCentreNotice->setVisible(recentre.has_value());
  if (recentre)
  {
    c.offCentreText->setText(
      tr("Off-centre projection: the first box edit recentres it (the far rectangle "
         "moves by up to %1 units)")
        .arg(std::ceil(*recentre)));
  }

  c.styledNotice->setVisible(anyLight([](const auto& light) {
    return light.style != -1 && !mdl::lightUsesEmitter(light);
  }));

  // type
  const auto [type, mixedTypes] =
    firstValue(lights, [](const auto& light) { return light.type; });
  c.type->setExclusive(false);
  for (auto* radio : c.typeRadios)
  {
    radio->setChecked(false);
  }
  c.type->setExclusive(true);
  if (!mixedTypes)
  {
    c.typeRadios[size_t(type)]->setChecked(true);
  }

  // volume, only for lights of one type
  const auto isPointOrSun = !mixedTypes && type != mdl::LightType::Spot;
  const auto isSpot = !mixedTypes && type == mdl::LightType::Spot;
  // an emitter has no target vectors: its range and cone take their place
  const auto isTextureSpot = isSpot && !anyEmitter;
  const auto isEmitterSpot = isSpot && allEmitters;
  // emitter omnis and spots, whatever the mix, share the rows that set their extent
  // (G0 section 9, range and reach in the panel)
  const auto isEmitterOmniOrSpot = allEmitters && allLights([](const auto& light) {
                                     return light.type != mdl::LightType::Sun;
                                   });
  c.emitterOmnis = isEmitterOmniOrSpot && !mixedTypes && type == mdl::LightType::Point;
  const auto allEqualRadius =
    allLights([](const auto& light) { return light.equalRadius; });
  // one radius only when the user chose it and every light has one (D52); an emitter
  // omni's Equilateral shows ticked while its radii are equal, unless the user chose to
  // see them
  const auto equilateral = c.emitterOmnis ? allEqualRadius && !c.emitterRadiiShown
                                          : c.equilateral && allEqualRadius;
  const auto hasCenter = allLights([](const auto& light) { return light.hasCenter; });
  const auto explicitStartEnd =
    allLights([](const auto& light) { return light.explicitStartEnd; });

  c.form->setRowVisible(c.mixedTypesRow, mixedTypes && !isEmitterOmniOrSpot);
  c.form->setRowVisible(c.equalRadiusRow, isPointOrSun);
  // an emitter omni's one radius is its Range
  c.form->setRowVisible(c.radiusRow, isPointOrSun && equilateral && !c.emitterOmnis);
  c.form->setRowVisible(c.radiusXyzRow, isPointOrSun && !equilateral);
  c.form->setRowVisible(c.centerRow, isPointOrSun);
  c.form->setRowVisible(c.centerXyzRow, isPointOrSun && hasCenter);
  c.form->setRowVisible(c.targetRow, isTextureSpot);
  c.form->setRowVisible(c.rightRow, isTextureSpot);
  c.form->setRowVisible(c.upRow, isTextureSpot);
  c.form->setRowVisible(c.explicitStartEndRow, isTextureSpot);
  c.form->setRowVisible(c.startRow, isTextureSpot && explicitStartEnd);
  c.form->setRowVisible(c.endRow, isTextureSpot && explicitStartEnd);
  // Range, Auto range, Size and Start, each light set by its own rule; Auto range and
  // Size only for a curve that uses them; none for a sun. The cone only when every light
  // is a spot.
  const auto hasReachCurve = anyLight(
    [](const auto& light) { return mdl::emitterCurveHasReach(light.emitter.falloff); });
  const auto autoRangeInForce =
    allLights([](const auto& light) { return mdl::emitterAutoRangeInForce(light); });
  c.form->setRowVisible(c.rangeRow, isEmitterOmniOrSpot);
  c.form->setRowVisible(c.autoRangeRow, isEmitterOmniOrSpot && hasReachCurve);
  c.form->setRowVisible(c.emitSizeRow, isEmitterOmniOrSpot && hasReachCurve);
  c.form->setRowVisible(c.emitStartRow, isEmitterOmniOrSpot);
  c.form->setRowVisible(c.autoRangeNoteRow, isEmitterOmniOrSpot && hasReachCurve);
  c.rangeLabel->setText(
    isEmitterOmniOrSpot && autoRangeInForce ? tr("Range (auto)") : tr("Range"));
  c.form->setRowVisible(c.coneHRow, isEmitterSpot);
  c.form->setRowVisible(c.coneVRow, isEmitterSpot);
  // an emitter omni's light_center is the bulb's offset from its origin
  const auto centerText = allEmitters && !mixedTypes && type == mdl::LightType::Point
                            ? tr("Bulb offset")
                            : tr("Center");
  c.center->setText(centerText);
  c.centerLabel->setText(centerText);

  c.equalRadius->setChecked(equilateral);
  setSpin(c.radius, lights, [](const auto& light) { return light.radius.x(); });
  setVec3(c.radiusXyz, lights, [](const auto& light) { return light.radius; });
  setCheckBox(c.center, lights, [](const auto& light) { return light.hasCenter; });
  setVec3(c.centerXyz, lights, [](const auto& light) { return light.center; });
  setVec3(c.target, lights, [](const auto& light) { return light.target; });
  setVec3(c.right, lights, [](const auto& light) { return light.right; });
  setVec3(c.up, lights, [](const auto& light) { return light.up; });
  setCheckBox(
    c.explicitStartEnd, lights, [](const auto& light) { return light.explicitStartEnd; });
  setVec3(c.start, lights, [](const auto& light) { return light.start; });
  setVec3(c.end, lights, [](const auto& light) { return light.end; });

  // transform
  setVec3(c.origin, lights, [](const auto& light) { return light.origin; });
  setVec3(c.angles, angles, [](const auto& pitchYawRoll) { return pitchYawRoll; });

  // colour and texture; the colour button shows the first light's hue
  c.color->setColor(toQColor(hueOf(lights.front().color)));
  setSpin(
    c.intensity, lights, [](const auto& light) { return intensityOf(light.color); });

  if (c.texturesStale)
  {
    updateTextureItems(*c.texture, map);
    updateFogMaterialItems(*c.fogMaterial, map);
    c.texturesStale = false;
  }
  const auto [texture, textureMulti] =
    firstValue(lights, [](const auto& light) { return light.texture; });
  c.texture->lineEdit()->setPlaceholderText(textureMulti ? Multi : QString{});
  if (textureMulti)
  {
    c.texture->setCurrentIndex(-1);
    c.texture->setEditText({});
  }
  else if (texture.empty())
  {
    c.texture->setCurrentIndex(0);
  }
  else
  {
    const auto text = QString::fromStdString(texture);
    c.texture->setCurrentIndex(c.texture->findText(text));
    c.texture->setEditText(text);
  }

  // the style choices of the first light's definition, else the engine's predefined
  // styles, copied: the definitions are freed when they are reloaded
  auto styleOptions = StyleOptions{};
  if (
    const auto* propertyDefinition =
      mdl::getPropertyDefinition(firstEntity.definition(), mdl::LightPropertyKeys::Style))
  {
    if (
      const auto* choice =
        std::get_if<mdl::PropertyValueTypes::Choice>(&propertyDefinition->valueType))
    {
      for (const auto& option : choice->options)
      {
        styleOptions.emplace_back(option.value, option.description);
      }
    }
  }
  if (styleOptions.empty())
  {
    styleOptions = predefinedStyleOptions();
  }
  if (styleOptions != c.styleOptions)
  {
    c.styleOptions = std::move(styleOptions);
    setStyleItems(*c.styleChoice, c.styleOptions);
  }

  const auto [style, styleMulti] =
    firstValue(lights, [](const auto& light) { return light.style; });
  c.styleChoice->setPlaceholderText(styleMulti ? Multi : QString::number(style));
  c.styleChoice->setCurrentIndex(styleMulti ? -1 : findStyleIndex(*c.styleChoice, style));

  // the page follows the lights: emitters, and emitters mixed with texture lights, on the
  // Emitter page, texture lights on the Texture page; the Fog page, which is no kind,
  // stays while the selection is the same (V7); the tab book's signals are not blocked,
  // because its tab bar follows them
  const auto mixedKinds = anyEmitter && !allEmitters;
  if (c.page != FogPageIndex || c.selectionChanged)
  {
    c.tabs->switchToPage(anyEmitter ? EmitterPageIndex : TexturePageIndex);
  }
  c.selectionChanged = false;
  c.emitterForm->setRowVisible(c.mixedEmitterRow, mixedKinds);
  c.texturePage->setEnabled(!mixedKinds);

  // the emitter fields, only for lights of one kind: lights of both kinds have the notice
  const auto oneKind = !mixedKinds;
  // a sun's light_radius is a box, not a reach: no falloff; size, start and auto range
  // are in the Volume section
  const auto isSun = !mixedTypes && type == mdl::LightType::Sun;
  const auto hasCurve = oneKind && !isSun;
  const auto patterned = anyLight(
    [](const auto& light) { return light.emitter.pattern != mdl::LightPattern::None; });
  const auto animated =
    anyLight([](const auto& light) { return light.emitter.effect != 0; });

  c.emitterForm->setRowVisible(c.falloffRow, hasCurve);
  c.emitterForm->setRowVisible(c.penumbraRow, oneKind && isSpot);
  c.emitterForm->setRowVisible(c.squarenessRow, oneKind && isSpot);
  c.emitterForm->setRowVisible(c.patternRow, oneKind);
  c.emitterForm->setRowVisible(c.patternStrengthRow, oneKind && patterned);
  c.emitterForm->setRowVisible(c.patternScaleRow, oneKind && patterned);
  c.emitterForm->setRowVisible(c.patternPhaseRow, oneKind && patterned);
  c.emitterForm->setRowVisible(c.energyClampRow, oneKind);
  c.emitterForm->setRowVisible(c.effectRow, oneKind);
  c.emitterForm->setRowVisible(c.effectSpeedRow, oneKind && animated);
  c.emitterForm->setRowVisible(c.effectAmountRow, oneKind && animated);
  c.emitterForm->setRowVisible(c.effectPhaseRow, oneKind && animated);

  setComboBoxData(
    c.falloff, lights, [](const auto& light) { return int(light.emitter.falloff); });
  setSpin(c.emitSize, lights, [](const auto& light) { return light.emitter.size; });
  setSpin(c.emitStart, lights, [](const auto& light) { return light.emitter.start; });
  setCheckBox(
    c.autoRange, lights, [](const auto& light) { return light.emitter.autoRange; });
  setSpin(
    c.range, lights, [](const auto& light) { return mdl::emitterRange(light.radius); });
  setSpin(c.coneH, lights, [](const auto& light) { return light.emitter.coneH; });
  setSpin(c.coneV, lights, [](const auto& light) { return light.emitter.coneV; });
  setSlider(c.penumbraSlider, c.penumbra, lights, [](const auto& light) {
    return light.emitter.penumbra;
  });
  setSlider(c.squarenessSlider, c.squareness, lights, [](const auto& light) {
    return light.emitter.squareness;
  });
  setComboBox(
    c.pattern, lights, [](const auto& light) { return int(light.emitter.pattern); });
  setSlider(c.patternStrengthSlider, c.patternStrength, lights, [](const auto& light) {
    return light.emitter.patternStrength;
  });
  setSlider(c.patternScaleSlider, c.patternScale, lights, [](const auto& light) {
    return light.emitter.patternScale;
  });
  setSlider(c.patternPhaseSlider, c.patternPhase, lights, [](const auto& light) {
    return light.emitter.patternPhase;
  });
  setCheckBox(
    c.energyClamp, lights, [](const auto& light) { return light.emitter.energyClamp; });
  setComboBoxData(
    c.effect, lights, [](const auto& light) { return light.emitter.effect; });
  setSpin(
    c.effectSpeed, lights, [](const auto& light) { return light.emitter.effectSpeed; });
  setSlider(c.effectAmountSlider, c.effectAmount, lights, [](const auto& light) {
    return light.emitter.effectAmount;
  });
  // the phase as the engine uses it, modulo 1
  setSpin(c.effectPhase, lights, [](const auto& light) {
    return light.emitter.effectPhase - std::floor(light.emitter.effectPhase);
  });

  // the Fog page (V7): the controls show the selected fog lights; the other lights get
  // the button that makes them fog lights. The density rows only where every fog light's
  // material takes its alpha from shaderParm3, as the engine's tab tests its stage 0
  auto fogLights = std::vector<mdl::LightProperties>{};
  auto densityFromLight = true;
  auto colourFromLight = true;
  for (const auto& light : lights)
  {
    if (const auto facts = lightShaderFactsOf(map, light); facts && facts->fogLight)
    {
      fogLights.push_back(light);
      densityFromLight = densityFromLight && facts->densityFromLight;
      colourFromLight = colourFromLight && facts->colourFromLight;
    }
  }
  const auto anyFog = !fogLights.empty();
  const auto allFog = fogLights.size() == lights.size();
  const auto parm3 = [](const auto& light) { return light.fog.distance.value_or(1.0); };
  const auto allFaint = anyFog && std::ranges::all_of(fogLights, [&](const auto& light) {
                          return mdl::fogIsFaint(parm3(light));
                        });
  const auto showDensity = anyFog && densityFromLight;

  const auto haveMaterials = materialsLoaded(map);
  c.fogNoticeText->setText(
    !haveMaterials ? tr("No materials are loaded: the editor cannot tell fog lights.")
    : anyFog
      ? tr(
          "Some of the selected lights are not fog lights: these controls change the "
          "fog lights only.")
      : tr("This light is not a fog light."));
  c.makeFogLight->setVisible(haveMaterials);
  c.fogForm->setRowVisible(c.fogNoticeRow, !allFog);
  for (const auto row :
       {c.fogStatusRow,
        c.fogMaterialRow,
        c.fogDensitySectionRow,
        c.fogMediumSectionRow,
        c.fogAlbedoRow,
        c.fogGlowRow,
        c.fogEdgeRow,
        c.fogColourTextRow,
        c.fogDrawnByRow})
  {
    c.fogForm->setRowVisible(row, anyFog);
  }
  c.fogForm->setRowVisible(c.ownFogDistanceRow, anyFog && !densityFromLight);
  c.fogForm->setRowVisible(c.fogDensityFormRow, showDensity);
  c.fogForm->setRowVisible(c.fogDensityRow, showDensity && !allFaint);
  c.fogForm->setRowVisible(c.fogDistanceRow, showDensity && !allFaint);
  c.fogForm->setRowVisible(c.fogDistanceTextRow, showDensity && !allFaint);
  c.fogForm->setRowVisible(c.fogStrengthRow, showDensity && allFaint);

  if (anyFog)
  {
    const auto [fogTexture, fogTextureMulti] =
      firstValue(fogLights, [](const auto& light) { return light.texture; });
    // a fog light whose material lies outside lights/ and fogs/ shows it, as the style
    // combo shows a style that is not in its list
    c.fogMaterial->setPlaceholderText(
      fogTextureMulti ? Multi : QString::fromStdString(fogTexture));
    c.fogMaterial->setCurrentIndex(
      fogTextureMulti ? -1
                      : c.fogMaterial->findText(
                          QString::fromStdString(fogTexture), Qt::MatchFixedString));

    // a distance at most 1 is no distance: the engine's DEFAULT_FOG_DISTANCE
    const auto distanceOf = [&](const auto& light) {
      const auto value = parm3(light);
      return value > 1.0 ? value : mdl::DefaultFogDistance;
    };
    setComboBox(c.fogDensityForm, fogLights, [&](const auto& light) {
      return mdl::fogIsFaint(parm3(light)) ? 1 : 0;
    });
    setSlider(c.fogDensitySlider, c.fogDensity, fogLights, [&](const auto& light) {
      return mdl::fogDistanceToDensity(distanceOf(light));
    });
    setSpin(c.fogDistance, fogLights, distanceOf);
    setSlider(c.fogStrengthSlider, c.fogStrength, fogLights, [&](const auto& light) {
      return std::max(parm3(light), 0.0);
    });
    setSlider(c.fogAlbedoSlider, c.fogAlbedo, fogLights, [](const auto& light) {
      return light.fog.albedo;
    });
    setSlider(c.fogGlowSlider, c.fogGlow, fogLights, [](const auto& light) {
      return light.fog.emission;
    });
    setSlider(c.fogEdgeSlider, c.fogEdge, fogLights, [](const auto& light) {
      return light.fog.edge;
    });

    // what the volumetric fog leaves of the light behind the fog, at the engine's rate,
    // in the engine's words; the line speaks of one distance, so it hides while the fog
    // lights' distances differ
    const auto [distance, distanceMulti] = firstValue(fogLights, distanceOf);
    c.fogForm->setRowVisible(
      c.fogDistanceTextRow, showDensity && !allFaint && !distanceMulti);
    const auto left = 100.0 * std::exp(-mdl::FogLightRate);
    c.fogDistanceText->setText(
      tr(
        "Classic fog: opaque at %1 units. Volumetric fog: %2 % of the light is left "
        "after %1 units, %3 % after %4.")
        .arg(distance, 0, 'f', 0)
        .arg(left, 0, 'f', 1)
        .arg(left * left / 100.0, 0, 'f', 2)
        .arg(2.0 * distance, 0, 'f', 0));
    c.fogColourText->setText(
      colourFromLight ? tr("The colour tints the glow only. Set it under Color above.")
                      : tr("This material ignores the light's colour."));
  }

  // a fog light that says volumetric 1 shows it as a third item of Drawn by, kept until
  // another is chosen (the engine's review CN3-6)
  const auto anyAlways = std::ranges::any_of(
    fogLights, [](const auto& light) { return light.fog.volumetric == 1; });
  if (anyAlways && c.fogDrawnBy->count() == 2)
  {
    c.fogDrawnBy->addItem(tr("Always ( as Automatic for a fog light )"), 1);
  }
  else if (!anyAlways && c.fogDrawnBy->count() == 3)
  {
    c.fogDrawnBy->removeItem(2);
  }
  if (anyFog)
  {
    setComboBoxData(
      c.fogDrawnBy, fogLights, [](const auto& light) { return light.fog.volumetric; });
  }

  // misc; the light in the fog while no selected light is a fog light
  c.miscForm->setRowVisible(c.volumetricSectionRow, !anyFog);
  c.miscForm->setRowVisible(c.lightInTheFogRow, !anyFog);
  setComboBox(
    c.lightInTheFog, lights, [](const auto& light) { return light.fog.volumetric; });
  setCheckBox(c.castShadows, lights, [](const auto& light) { return light.castShadows; });
  setCheckBox(
    c.skipSpecular, lights, [](const auto& light) { return light.skipSpecular; });

  updateVolumeToolButtons();
}

void LightEditorPanel::updateVolumeToolButtons()
{
  auto& c = *m_controls;
  const auto& tool = m_toolBox.lightVolumeTool();
  const auto active = tool.active();

  // the tool draws for exactly one light without light_origin; while it is active, the
  // button can always turn it off
  c.drawVolumeButton->setEnabled(active || tool.volumeBox().has_value());
  c.drawVolumeButton->setChecked(active && tool.mode() == LightVolumeTool::Mode::Draw);
}

void LightEditorPanel::toggleVolumeDrawing()
{
  toggleLightVolumeDrawing(m_toolBox);
  updateVolumeToolButtons();
}

void LightEditorPanel::editLights(
  const std::string& commandName, const std::function<void(mdl::LightProperties&)>& edit)
{
  editLightEntities(
    commandName, [&](const mdl::Entity&, mdl::LightProperties& light) { edit(light); });
}

void LightEditorPanel::editLightEntities(
  const std::string& commandName,
  const std::function<void(const mdl::Entity&, mdl::LightProperties&)>& edit)
{
  editOrientedLights(
    commandName, [&](const mdl::Entity& entity, mdl::LightProperties& light) {
      edit(entity, light);
      return std::optional<vm::mat3x3d>{};
    });
}

void LightEditorPanel::editOrientedLights(
  const std::string& commandName,
  const std::function<
    std::optional<vm::mat3x3d>(const mdl::Entity&, mdl::LightProperties&)>& edit)
{
  auto& map = m_document.map();

  // per light, only the properties that the edit changes (editedLightEntity)
  auto nodesToSwap = NodesToSwap{};
  for (auto* entityNode : editableLightNodes(map))
  {
    const auto& entity = entityNode->entity();
    auto light = mdl::parseLightProperties(entity);
    const auto rotation = edit(entity, light);
    if (auto changed = editedLightEntity(entity, light, rotation))
    {
      nodesToSwap.emplace_back(entityNode, mdl::NodeContents{std::move(*changed)});
    }
  }

  if (!swapNodeContents(map, commandName, std::move(nodesToSwap)))
  {
    // the control that the user changed may show a value that no light has
    refresh();
  }
}

void LightEditorPanel::switchLightKind(const int pageIndex)
{
  // the Fog page is no kind of light: its tab writes nothing (V7)
  if (pageIndex == FogPageIndex)
  {
    return;
  }

  auto& map = m_document.map();
  const auto policy = map.gameInfo().gameConfig.entityConfig.rotationPolicy;

  if (pageIndex == TexturePageIndex)
  {
    editLights("Set Light Kind", [](mdl::LightProperties& light) {
      // the emit_* keys stay; a spot gets the pyramid round its cone with its rotation
      // unchanged, an omni or a sun keeps its volume keys, which it shares
      light = mdl::asTextureLight(light);
    });
    return;
  }

  // to emitters, in one command: a texture light gets its kept block or a new one
  auto nodesToSwap = NodesToSwap{};
  for (auto* entityNode : editableLightNodes(map))
  {
    const auto& entity = entityNode->entity();
    auto light = mdl::parseLightProperties(entity);
    if (mdl::lightUsesEmitter(light))
    {
      continue;
    }

    auto [emitter, rotation] = mdl::asEmitterLight(entity, light, policy);
    if (auto changed = editedLightEntity(entity, emitter, rotation))
    {
      nodesToSwap.emplace_back(entityNode, mdl::NodeContents{std::move(*changed)});
    }
  }

  if (!swapNodeContents(map, "Set Light Kind", std::move(nodesToSwap)))
  {
    refresh();
  }
}

void LightEditorPanel::editAngles(const std::size_t component, const double value)
{
  auto& map = m_document.map();
  const auto policy = map.gameInfo().gameConfig.entityConfig.rotationPolicy;

  // the rotation belongs to the id Tech 4 rotation policy, which writes "angles" and
  // removes the properties that the engine would read instead (D7)
  auto nodesToSwap = NodesToSwap{};
  for (auto* entityNode : editableLightNodes(map))
  {
    auto entity = entityNode->entity();
    const auto oldAngles = pitchYawRoll(entity, policy);
    auto newAngles = oldAngles;
    newAngles[component] = value;

    const auto update = mdl::idTech4AnglesUpdate(entity, newAngles);
    if (!update.remove.empty() || update.set->value() != formatAngles(oldAngles))
    {
      mdl::applyEntityRotationUpdate(entity, update);
      nodesToSwap.emplace_back(entityNode, mdl::NodeContents{std::move(entity)});
    }
  }

  if (!swapNodeContents(map, "Set Light Angles", std::move(nodesToSwap)))
  {
    refresh();
  }
}

void LightEditorPanel::removeTargetProperties(
  const std::string& commandName,
  const std::function<bool(const mdl::Entity&, const mdl::LightProperties&)>& applies)
{
  auto& map = m_document.map();

  // not a light edit: the light that the engine reads does not change until the keys
  // are gone, so a light diff would keep them
  auto nodesToSwap = NodesToSwap{};
  for (auto* entityNode : editableLightNodes(map))
  {
    auto entity = entityNode->entity();
    if (applies(entity, mdl::parseLightProperties(entity)))
    {
      for (const auto* key :
           {&mdl::LightPropertyKeys::LightTarget,
            &mdl::LightPropertyKeys::LightRight,
            &mdl::LightPropertyKeys::LightUp})
      {
        if (entity.hasProperty(*key))
        {
          entity.removeProperty(*key);
        }
      }
      nodesToSwap.emplace_back(entityNode, mdl::NodeContents{std::move(entity)});
    }
  }

  if (!swapNodeContents(map, commandName, std::move(nodesToSwap)))
  {
    refresh();
  }
}

void LightEditorPanel::convertLightOrigins()
{
  auto& map = m_document.map();

  auto nodesToSwap = NodesToSwap{};
  for (auto* entityNode : selectedLightNodes(map))
  {
    auto entity = entityNode->entity();
    if (const auto* lightOrigin = entity.property(mdl::LightPropertyKeys::LightOrigin))
    {
      const auto origin = *lightOrigin;

      // EntityRotationKeyValidator's "Convert to Angles": the rotation written unchanged
      // replaces light_rotation, rotation and light_angles by "angles"
      if (!mdl::idTech4ConvertedRotationKeys(entity).empty())
      {
        mdl::applyEntityRotationUpdate(
          entity,
          mdl::applyEntityRotation(
            entity, vm::mat4x4d::identity(), mdl::EntityRotationPolicy::IdTech4));
      }

      entity.addOrUpdateProperty(mdl::EntityPropertyKeys::Origin, origin);
      entity.removeProperty(mdl::LightPropertyKeys::LightOrigin);
      nodesToSwap.emplace_back(entityNode, mdl::NodeContents{std::move(entity)});
    }
  }

  if (!swapNodeContents(map, "Convert Light Origin", std::move(nodesToSwap)))
  {
    refresh();
  }
}

} // namespace tb::ui
