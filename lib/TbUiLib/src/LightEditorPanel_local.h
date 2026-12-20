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

#include "ui/LightEditorPanel.h"
#include "ui/SpinControl.h"

#include "vm/vec.h"

#include <array>
#include <optional>
#include <string>
#include <utility>
#include <vector>

class QButtonGroup;
class QCheckBox;
class QComboBox;
class QRadioButton;
class QSlider;
class QToolButton;

namespace tb::mdl
{
class Map;
} // namespace tb::mdl

namespace tb::ui::light_editor_detail
{

using StyleOptions = std::vector<std::pair<std::string, std::string>>;

inline constexpr auto SliderSteps = 1000;
// a slider spans its spin box's range unless it has a maximum of its own in this property
// (the Fog page's Glow and Soft sides, whose spin boxes take typed values past the
// slider's end, as the engine's ctrl+click does)
inline constexpr auto SliderMaximumProperty = "LightEditorPanel_SliderMaximum";

// the top-level Selected page of m_modeTabs
inline constexpr auto SelectedModePageIndex = 0;

// the pages of the two kinds of light, and the Fog page, which is no kind
inline constexpr auto EmitterPageIndex = 0;
inline constexpr auto TexturePageIndex = 1;
inline constexpr auto FogPageIndex = 2;

inline const auto EngineDefaultTexture = QString{"(engine default)"};

/**
 * A spin box that shows "multi" where the selected lights differ. Like in the face
 * attribute editor, "multi" is the special value text of the minimum, but here the
 * minimum lies one unit of the last decimal below the range while "multi" is shown: were
 * it the range minimum, typing the range minimum into a "multi" field would not change
 * the value, and nothing would be written.
 */
class MultiSpinControl : public SpinControl
{
private:
  double m_rangeMinimum = 0.0;

public:
  void setValueRange(double minimum, double maximum);
  double rangeMinimum() const;
  bool isMulti() const;
  void setMulti();
  void setLightValue(double value);
  void stepBy(int steps) override;
};

double sliderMaximum(const QSlider& slider, const MultiSpinControl& spin);
double intensityOf(const vm::vec3d& color);
vm::vec3d hueOf(const vm::vec3d& color);
bool hasStaleSpotKeys(const mdl::Entity& entity, const mdl::LightProperties& light);
bool isFogLight(const mdl::Map& map, const mdl::LightProperties& light);
bool materialsLoaded(const mdl::Map& map);

} // namespace tb::ui::light_editor_detail

namespace tb::ui
{
class ColorButton;
class FormWithSectionsLayout;
class TabBookPage;

struct LightEditorPanel::Controls
{
  using MultiSpinControl = light_editor_detail::MultiSpinControl;
  using StyleOptions = light_editor_detail::StyleOptions;

  QLabel* header = nullptr;
  QWidget* badTargetNotice = nullptr;
  QToolButton* fixBadTarget = nullptr;
  QWidget* staleSpotKeysNotice = nullptr;
  QToolButton* fixStaleSpotKeys = nullptr;
  QWidget* offCentreNotice = nullptr;
  QLabel* offCentreText = nullptr;
  QWidget* lightOriginNotice = nullptr;
  QToolButton* convertLightOrigin = nullptr;
  QWidget* styledNotice = nullptr;
  // the label of the centre row, "Bulb offset" for emitter omnis
  QLabel* centerLabel = nullptr;

  QWidget* editor = nullptr;
  // the light's geometry and colour
  FormWithSectionsLayout* form = nullptr;
  // the pages of emitters and texture lights, each with its own form, and the Fog page
  TabBook* tabs = nullptr;
  TabBookPage* emitterPage = nullptr;
  TabBookPage* texturePage = nullptr;
  TabBookPage* fogPage = nullptr;
  FormWithSectionsLayout* emitterForm = nullptr;
  FormWithSectionsLayout* textureForm = nullptr;
  FormWithSectionsLayout* fogForm = nullptr;
  FormWithSectionsLayout* miscForm = nullptr;
  // the top-level page of m_modeTabs (Selected or Presets)
  int modePage = light_editor_detail::SelectedModePageIndex;
  // the page that the tab book shows; the Fog page stays shown while the selection is the
  // same (V7)
  int page = light_editor_detail::EmitterPageIndex;
  bool selectionChanged = true;

  // every control that the user changes, blocked while the controls are set
  std::vector<QObject*> inputs;

  QButtonGroup* type = nullptr;
  std::array<QRadioButton*, 3> typeRadios = {};

  QCheckBox* equalRadius = nullptr;
  // the session's choice of one radius for lights whose three radii are equal, off at
  // first, so that a light shows its three radii (D52)
  bool equilateral = false;
  // an emitter omni shows one Range, its three radii behind Equilateral, which shows
  // ticked while they are equal; the session's choice to show them while they are equal
  bool emitterRadiiShown = false;
  // the selection is emitter omnis only, whose Equilateral box follows the rule above
  bool emitterOmnis = false;
  MultiSpinControl* radius = nullptr;
  std::array<MultiSpinControl*, 3> radiusXyz = {};
  QCheckBox* center = nullptr;
  std::array<MultiSpinControl*, 3> centerXyz = {};

  std::array<MultiSpinControl*, 3> target = {};
  std::array<MultiSpinControl*, 3> right = {};
  std::array<MultiSpinControl*, 3> up = {};
  QCheckBox* explicitStartEnd = nullptr;
  std::array<MultiSpinControl*, 3> start = {};
  std::array<MultiSpinControl*, 3> end = {};

  std::array<MultiSpinControl*, 3> origin = {};
  std::array<MultiSpinControl*, 3> angles = {};

  ColorButton* color = nullptr;
  MultiSpinControl* intensity = nullptr;
  QComboBox* texture = nullptr;
  // the names of the light materials are copied again on the next update
  bool texturesStale = true;
  QComboBox* styleChoice = nullptr;
  // the values and descriptions of the definition's style choices, else of the engine's
  // predefined styles, copied
  StyleOptions styleOptions;

  // the emitter block
  QComboBox* falloff = nullptr;
  MultiSpinControl* emitSize = nullptr;
  MultiSpinControl* emitStart = nullptr;
  QCheckBox* autoRange = nullptr;
  MultiSpinControl* range = nullptr;
  // "Range", or "Range (auto)" while auto range is in force on every selected light
  QLabel* rangeLabel = nullptr;
  MultiSpinControl* coneH = nullptr;
  MultiSpinControl* coneV = nullptr;
  QSlider* penumbraSlider = nullptr;
  MultiSpinControl* penumbra = nullptr;
  QSlider* squarenessSlider = nullptr;
  MultiSpinControl* squareness = nullptr;
  QComboBox* pattern = nullptr;
  QSlider* patternStrengthSlider = nullptr;
  MultiSpinControl* patternStrength = nullptr;
  QSlider* patternScaleSlider = nullptr;
  MultiSpinControl* patternScale = nullptr;
  QSlider* patternPhaseSlider = nullptr;
  MultiSpinControl* patternPhase = nullptr;
  QCheckBox* energyClamp = nullptr;
  QComboBox* effect = nullptr;
  MultiSpinControl* effectSpeed = nullptr;
  QSlider* effectAmountSlider = nullptr;
  MultiSpinControl* effectAmount = nullptr;
  MultiSpinControl* effectPhase = nullptr;

  // the Fog page (V7)
  QLabel* fogNoticeText = nullptr;
  QToolButton* makeFogLight = nullptr;
  QComboBox* fogMaterial = nullptr;
  QComboBox* fogDensityForm = nullptr;
  QSlider* fogDensitySlider = nullptr;
  MultiSpinControl* fogDensity = nullptr;
  MultiSpinControl* fogDistance = nullptr;
  QLabel* fogDistanceText = nullptr;
  QSlider* fogStrengthSlider = nullptr;
  MultiSpinControl* fogStrength = nullptr;
  QSlider* fogAlbedoSlider = nullptr;
  MultiSpinControl* fogAlbedo = nullptr;
  QSlider* fogGlowSlider = nullptr;
  MultiSpinControl* fogGlow = nullptr;
  QSlider* fogEdgeSlider = nullptr;
  MultiSpinControl* fogEdge = nullptr;
  QLabel* fogColourText = nullptr;
  QComboBox* fogDrawnBy = nullptr;
  QComboBox* lightInTheFog = nullptr;

  QCheckBox* castShadows = nullptr;
  QCheckBox* skipSpecular = nullptr;

  QToolButton* drawVolumeButton = nullptr;
  QToolButton* resetVolumeButton = nullptr;
  MultiSpinControl* handleThreshold = nullptr;
  // the threshold that the spin box writes once its steps pause
  SignalDelayer* handleThresholdDelayer = nullptr;
  std::optional<double> pendingHandleThreshold;

  // the rows of form that depend on the light's type and options
  int mixedTypesRow = -1;
  int equalRadiusRow = -1;
  int radiusRow = -1;
  int radiusXyzRow = -1;
  int centerRow = -1;
  int centerXyzRow = -1;
  int targetRow = -1;
  int rightRow = -1;
  int upRow = -1;
  int explicitStartEndRow = -1;
  int startRow = -1;
  int endRow = -1;
  // an emitter omni's or spot's range and what follows it, together; an emitter spot's
  // cone, in the place of the spot vectors
  int rangeRow = -1;
  int autoRangeRow = -1;
  int emitSizeRow = -1;
  int emitStartRow = -1;
  int autoRangeNoteRow = -1;
  int coneHRow = -1;
  int coneVRow = -1;
  // the rows of emitterForm
  int mixedEmitterRow = -1;
  int falloffRow = -1;
  int penumbraRow = -1;
  int squarenessRow = -1;
  int patternRow = -1;
  int patternStrengthRow = -1;
  int patternScaleRow = -1;
  int patternPhaseRow = -1;
  int energyClampRow = -1;
  int effectRow = -1;
  int effectSpeedRow = -1;
  int effectAmountRow = -1;
  int effectPhaseRow = -1;
  // the rows of fogForm and of the Misc form's Volumetric fog section
  int fogNoticeRow = -1;
  int fogStatusRow = -1;
  int fogMaterialRow = -1;
  int fogDensitySectionRow = -1;
  int ownFogDistanceRow = -1;
  int fogDensityFormRow = -1;
  int fogDensityRow = -1;
  int fogDistanceRow = -1;
  int fogDistanceTextRow = -1;
  int fogStrengthRow = -1;
  int fogMediumSectionRow = -1;
  int fogAlbedoRow = -1;
  int fogGlowRow = -1;
  int fogEdgeRow = -1;
  int fogColourTextRow = -1;
  int fogDrawnByRow = -1;
  int volumetricSectionRow = -1;
  int lightInTheFogRow = -1;
};

} // namespace tb::ui
