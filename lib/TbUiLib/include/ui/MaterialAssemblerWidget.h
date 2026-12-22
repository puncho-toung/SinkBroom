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

#include <QPointer>
#include <QWidget>

#include "base/NotifierConnection.h"
#include "mdl/MaterialAssembler.h"

#include <array>
#include <chrono>
#include <filesystem>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QDragEnterEvent;
class QDropEvent;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QSplitter;
class QStackedWidget;
class QTabBar;
class QTimer;
class QToolButton;
class QUndoStack;

namespace tb::ui
{
class AppController;
class CollapsibleBladePane;
class ElidedLabel;
class ElidingPushButton;
class FloatSliderSpinBox;
class ImageCurveWidget;
class MapDocument;
class MaterialAssemblerPreviewWidget;
class MaterialAssemblerPreviewWindow;

/**
 * TextureDoc Tab 1: Material Assembler (D-MA-1 through D-MA-7).
 * Assembles PBR (BaseColor + Normal + RMAO/RMAOD + Emissive) or Legacy Specular
 * Doom 3 / RBDOOM-3-BFG materials, applies per-component & direct per-channel PBR filters,
 * previews on a lit Sphere or Flat Quad (in an independent second window by default, or
 * docked), writes auto-named baked PNGs + flat .mtr, and reloads material collections.
 */
class MaterialAssemblerWidget : public QWidget
{
  Q_OBJECT
public:
  MaterialAssemblerWidget(
    AppController& appController, MapDocument& document, QWidget* parent = nullptr);
  ~MaterialAssemblerWidget() override;

  static bool isSupportedMaterialImagePath(const std::filesystem::path& path);

  const mdl::MaterialAssemblerSpec& spec() const;
  const mdl::MaterialAssemblerImages& images() const;
  std::string generatedMtrText() const;
  bool isDirty() const;

  MaterialAssemblerPreviewWidget* previewWidget() const;
  QWidget* previewPane() const;
  CollapsibleBladePane* leftBladePane() const;
  CollapsibleBladePane* rightBladePane() const;
  QUndoStack* undoStack() const;

  void setPreviewDockHost(MaterialAssemblerPreviewWindow* window);
  bool isPreviewDocked() const;
  void setPreviewDocked(bool docked);
  void saveSplitterStates() const;
  void restoreSplitterStates();

  void resetNewMaterial();
  void setSlotImage(
    mdl::MaterialComponentSlot slot,
    img::Image image,
    const std::filesystem::path& sourcePath = {});
  void clearSlotImage(mdl::MaterialComponentSlot slot);

  /**
   * Imports local image files by prompting "Which PBR component?" for each file
   * (never guessing from filename suffix, D-MA-7).
   */
  void importImageFiles(const std::vector<std::filesystem::path>& paths);

  bool saveMaterial();
  bool loadExistingMaterial();
  bool loadMaterialFromMtr(
    const std::filesystem::path& mtrPath,
    const std::optional<std::string>& declName = std::nullopt);
  bool confirmDiscardChanges();

  // Internal helpers for QUndoCommand subclasses
  void restoreFilterSnapshot(
    const std::array<img::ImageFilterParams, mdl::MaterialComponentSlotCount>& filters,
    const std::array<img::ChannelAdjustParams, mdl::RmaoChannelCount>& rmaoChannels);
  void restoreSlotImageSnapshot(
    mdl::MaterialComponentSlot slot,
    const std::optional<img::Image>& image,
    const std::array<img::ImageFilterParams, mdl::MaterialComponentSlotCount>& filters,
    const std::array<img::ChannelAdjustParams, mdl::RmaoChannelCount>& rmaoChannels);
  void redoBakeSnapshot(
    mdl::MaterialComponentSlot slot,
    bool isRmaoChannelBake,
    mdl::RmaoChannel rmaoChannel,
    const std::optional<img::Image>& beforeImage,
    const std::array<img::ImageFilterParams, mdl::MaterialComponentSlotCount>& beforeFilters,
    const std::array<img::ChannelAdjustParams, mdl::RmaoChannelCount>& beforeChannels,
    const std::array<img::ImageFilterParams, mdl::MaterialComponentSlotCount>& afterFilters,
    const std::array<img::ChannelAdjustParams, mdl::RmaoChannelCount>& afterChannels);
  void adjustBakeUndoBytes(ptrdiff_t delta);
  size_t bakeUndoBytes() const { return m_bakeUndoBytes; }

signals:
  void dirtyStateChanged(bool dirty);
  void materialTitleChanged(const QString& title);
  void materialSaved(const std::string& declPath, const std::string& registeredName);
  void createHotspotSheetRequested(
    const std::string& registeredMaterialName, double defaultDensity);
  void previewDockedChanged(bool docked);
  void fullScreenPreviewRequested();

protected:
  void dragEnterEvent(QDragEnterEvent* event) override;
  void dropEvent(QDropEvent* event) override;

private:
  struct SlotRowWidgets
  {
    QWidget* container = nullptr;
    QLabel* thumbLabel = nullptr;
    ElidingPushButton* selectBtn = nullptr;
    ElidedLabel* infoLabel = nullptr;
    QPushButton* loadBtn = nullptr;
    QPushButton* clearBtn = nullptr;
  };

  enum class FilterControlId
  {
    Brightness = 0,
    Contrast,
    Saturation,
    TintR,
    TintG,
    TintB,
    LevelsBlack,
    LevelsWhite,
    Gamma,
    BlurSharpen,
    BlurRadius,
    Curve,
    ChannelValue,
    ChannelConstant,
    ChannelMin,
    ChannelMax,
    ChannelContrast,
    ChannelGamma,
    ChannelLow,
    ChannelHigh,
    ChannelBlurSharpen,
    ChannelBlurRadius,
    ChannelCurve,
    DiscreteToggle,
  };

  void createGui();
  void connectObservers();
  QWidget* createPreviewPane();
  std::filesystem::path resolveModRoot() const;
  std::string registeredNameForDecl(const std::string& declPath) const;
  void refreshFolderList();
  void syncUiFromSpec();
  void syncSlotRow(mdl::MaterialComponentSlot slot);
  void syncRmaoThumbnailsFromEffective(const std::optional<img::Image>& effectiveRmao);
  void syncFilterControlsFromActiveSlot();
  void syncChannelControlsFromActiveChannel();
  void updateChannelControlStates();
  void selectActiveFilterSlot(mdl::MaterialComponentSlot slot);
  void selectActiveRmaoChannel(mdl::RmaoChannel channel);
  void applyFilterControlsToActiveSlot(FilterControlId controlId);
  void applyChannelControlsToActiveChannel(FilterControlId controlId);
  void bumpFilterMergeEpoch();
  void markNonUndoableDirty();
  void updateDirtyState();
  void bakeActiveSlotFilters();
  void bakeActiveRmaoChannel();
  void updateWorkflowVisibility();
  void syncSlotProxies(mdl::MaterialComponentSlot slot);
  void rebuildAllProxies();
  mdl::MaterialAssemblerSpec makeScaledSpecForImages(
    const mdl::MaterialAssemblerImages& proxyImages) const;
  void markPreviewDirty(uint32_t mask);
  void schedulePreviewUpdate(uint32_t dirtyMask = 0x3Fu);
  void updateMtrTextOnly();
  void updatePreviewAndMtr();
  void syncDockButtons();
  void setDirty(bool dirty);
  bool hasAnyNonIdentityFilters() const;
  bool loadMaterialFromMtrUnchecked(
    const std::filesystem::path& modRoot,
    const std::filesystem::path& mtrPath,
    const std::optional<std::string>& declName);

  AppController& m_appController;
  MapDocument& m_document;

  mdl::MaterialAssemblerSpec m_spec;
  mdl::MaterialAssemblerImages m_images;
  mdl::MaterialAssemblerImages m_previewSourceImages;
  mdl::MaterialAssemblerImages m_thumbSourceImages;
  std::optional<img::Image> m_cachedPreviewEffectiveRmao;
  uint32_t m_pendingPreviewDirtyMask = 0x3Fu;
  size_t m_bakeUndoBytes = 0;
  mdl::MaterialComponentSlot m_activeFilterSlot = mdl::MaterialComponentSlot::BaseColor;
  mdl::RmaoChannel m_activeRmaoChannel = mdl::RmaoChannel::Roughness;
  bool m_dirty = false;
  bool m_nonUndoableDirty = false;
  bool m_updatingUi = false;
  bool m_previewDocked = true;
  uint32_t m_pendingSlotThumbnailMask = 0u;
  uint64_t m_mergeEpoch = 1;
  std::chrono::steady_clock::time_point m_lastFilterPushTime{};
  std::string m_lastSavedRegisteredName;
  std::string m_selectedMtrFile;
  std::string m_lastSavedMtrFile;
  std::string m_savedDeclPath;
  std::unordered_map<std::string, std::string> m_lastWrittenDecls;
  NotifierConnection m_notifierConnection;

  QUndoStack* m_undoStack = nullptr;
  QTimer* m_previewDebounce = nullptr;

  // Layout containers & dock host
  QSplitter* m_mainSplitter = nullptr;
  QSplitter* m_previewSplitter = nullptr;
  CollapsibleBladePane* m_leftBladePane = nullptr;
  QPointer<CollapsibleBladePane> m_rightBladePane;
  QPointer<QWidget> m_previewPane;
  QPointer<MaterialAssemblerPreviewWindow> m_dockHost;
  QToolButton* m_leftDockToggleBtn = nullptr;
  QToolButton* m_previewDockToggleBtn = nullptr;
  QToolButton* m_previewFullScreenBtn = nullptr;

  // Identity controls
  QLineEdit* m_nameEdit = nullptr;
  QComboBox* m_folderCombo = nullptr;
  QComboBox* m_mtrFileCombo = nullptr;
  QComboBox* m_workflowCombo = nullptr;
  QDoubleSpinBox* m_densitySpin = nullptr;

  // Component slots
  std::array<SlotRowWidgets, mdl::MaterialComponentSlotCount> m_slotRows{};
  QCheckBox* m_displacementAlphaCheck = nullptr;

  // Per-Component Filters container
  QLabel* m_activeSlotLabel = nullptr;
  QStackedWidget* m_filterStack = nullptr;

  // Page 0: Color / Normal / Emissive / Specular filter controls
  QWidget* m_colorFilterPage = nullptr;
  QLabel* m_contrastLabel = nullptr;
  FloatSliderSpinBox* m_brightnessControl = nullptr;
  FloatSliderSpinBox* m_contrastControl = nullptr;
  FloatSliderSpinBox* m_saturationControl = nullptr;
  FloatSliderSpinBox* m_tintRControl = nullptr;
  FloatSliderSpinBox* m_tintGControl = nullptr;
  FloatSliderSpinBox* m_tintBControl = nullptr;
  FloatSliderSpinBox* m_levelsBlackControl = nullptr;
  FloatSliderSpinBox* m_levelsWhiteControl = nullptr;
  FloatSliderSpinBox* m_gammaControl = nullptr;
  FloatSliderSpinBox* m_blurSharpenControl = nullptr;
  FloatSliderSpinBox* m_blurRadiusControl = nullptr;
  QCheckBox* m_invertCheck = nullptr;
  QCheckBox* m_invertUnsharpCheck = nullptr;
  QCheckBox* m_invertGreenCheck = nullptr;
  ImageCurveWidget* m_curveWidget = nullptr;

  // Page 1: Direct PBR scalar channel controls (Roughness / Metallic / AO / Height)
  QWidget* m_channelFilterPage = nullptr;
  QTabBar* m_rmaoChannelTabs = nullptr;
  QLabel* m_channelSourceLabel = nullptr;
  QLabel* m_channelValueLabel = nullptr;
  FloatSliderSpinBox* m_channelValueControl = nullptr;
  QCheckBox* m_channelConstantCheck = nullptr;
  FloatSliderSpinBox* m_channelConstantControl = nullptr;
  QLabel* m_channelByteLabel = nullptr;
  QLabel* m_channelMinLabel = nullptr;
  FloatSliderSpinBox* m_channelMinControl = nullptr;
  QLabel* m_channelMaxLabel = nullptr;
  FloatSliderSpinBox* m_channelMaxControl = nullptr;
  QLabel* m_channelContrastLabel = nullptr;
  FloatSliderSpinBox* m_channelContrastControl = nullptr;
  QLabel* m_channelGammaLabel = nullptr;
  FloatSliderSpinBox* m_channelGammaControl = nullptr;
  QLabel* m_channelLowLabel = nullptr;
  FloatSliderSpinBox* m_channelLowControl = nullptr;
  QLabel* m_channelHighLabel = nullptr;
  FloatSliderSpinBox* m_channelHighControl = nullptr;
  QLabel* m_channelBlurSharpenLabel = nullptr;
  FloatSliderSpinBox* m_channelBlurSharpenControl = nullptr;
  QLabel* m_channelBlurRadiusLabel = nullptr;
  FloatSliderSpinBox* m_channelBlurRadiusControl = nullptr;
  QCheckBox* m_channelInvertCheck = nullptr;
  QCheckBox* m_channelInvertUnsharpCheck = nullptr;
  ImageCurveWidget* m_channelCurveWidget = nullptr;
  QPushButton* m_resetChannelBtn = nullptr;
  QPushButton* m_bakeChannelBtn = nullptr;

  // Preview pane: preview + scrollable right column (keywords + .mtr) + pinned actions
  QPointer<MaterialAssemblerPreviewWidget> m_previewWidget;
  QComboBox* m_surfaceTypeCombo = nullptr;
  QCheckBox* m_twoSidedCheck = nullptr;
  QCheckBox* m_translucentCheck = nullptr;
  QCheckBox* m_alphaTestCheck = nullptr;
  QDoubleSpinBox* m_alphaTestSpin = nullptr;
  QCheckBox* m_polygonOffsetCheck = nullptr;
  QCheckBox* m_noShadowsCheck = nullptr;
  QCheckBox* m_noSelfShadowCheck = nullptr;
  QCheckBox* m_nonsolidCheck = nullptr;
  QComboBox* m_sortCombo = nullptr;
  QPlainTextEdit* m_advancedText = nullptr;
  QPointer<QPlainTextEdit> m_mtrPreview;
  QPushButton* m_createHotspotBtn = nullptr;
};

} // namespace tb::ui
