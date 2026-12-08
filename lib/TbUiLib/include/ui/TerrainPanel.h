/*
 Copyright (C) 2026 NecroGame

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

#include <QImage>
#include <QString>

#include "base/NotifierConnection.h"
#include "mdl/Map_Terrain.h"
#include "mdl/TerrainGenerator.h"
#include "ui/SidebarPanel.h"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

class QFormLayout;
class QLabel;
class QPushButton;
class QTimer;
class QToolButton;

namespace tb::ui
{
class ElidedLabel;
class MapDocument;
class MapViewToolBox;

/**
 * Generates ground from a few settings, with a preview from above, and makes it as ordinary
 * brushes that are selected in the map. The panel keeps nothing in the map and draws nothing
 * in the map views: once made, the brushes are like any others.
 */
class TerrainPanel : public SidebarPanel
{
  Q_OBJECT
public:
  static constexpr auto PanelId = "Terrain";

private:
  struct Result
  {
    mdl::TerrainGeneration generation;
    QImage image;
  };

  struct Job
  {
    std::shared_ptr<std::atomic<bool>> cancel;
    std::future<Result> future;
    uint64_t serial;
  };

  /** A setting that only some landforms use; its row is hidden for the others. */
  struct Row
  {
    QWidget* field;
    std::function<bool(const mdl::TerrainSettings&)> used;
  };

  MapDocument& m_document;
  MapViewToolBox& m_toolBox;

  mdl::TerrainSettings m_settings;
  // what each landform was left with
  std::map<mdl::TerrainKind, mdl::TerrainSettings> m_leftSettings;
  // unset: the map's current material, and the same as the ground; see materials
  std::optional<std::string> m_groundMaterial;
  std::optional<std::string> m_cliffMaterial;

  // counts the changes of the settings; m_generation is the ground of m_resultSerial
  uint64_t m_serial = 1;
  uint64_t m_startedSerial = 0;
  uint64_t m_resultSerial = 0;
  std::optional<mdl::TerrainGeneration> m_generation;
  std::vector<Job> m_jobs; // the newest last, the others cancelled
  std::thread m_createThread;
  std::shared_ptr<std::atomic<bool>> m_createCancel;
  std::shared_ptr<std::atomic<bool>> m_alive = std::make_shared<std::atomic<bool>>(true);
  uint64_t m_createGeneration = 0u;
  uint64_t m_createProgressToken = 0u;
  QTimer* m_startTimer = nullptr;
  QTimer* m_pollTimer = nullptr;

  // each writes a setting into its control
  std::vector<std::function<void()>> m_updaters;
  std::vector<Row> m_rows;
  QFormLayout* m_shapeForm = nullptr;
  QLabel* m_preview = nullptr;
  QLabel* m_summary = nullptr;
  QToolButton* m_selectionBoundsButton = nullptr;
  ElidedLabel* m_groundLabel = nullptr;
  ElidedLabel* m_cliffLabel = nullptr;
  QToolButton* m_groundResetButton = nullptr;
  QToolButton* m_cliffResetButton = nullptr;
  QPushButton* m_createButton = nullptr;

  NotifierConnection m_notifierConnection;

public:
  explicit TerrainPanel(const SidebarContext& context, QWidget* parent = nullptr);
  ~TerrainPanel() override;

  QString panelId() const override;
  QString title() const override;
  std::filesystem::path iconPath() const override;
  void panelShown() override;

signals:
  /** The terrain was added to the map and is selected. */
  void brushesCreated();

private:
  void createGui();
  QWidget* createNumber(
    const QString& name, int32_t& value, int min, int max, int increment);
  QWidget* createSlider(
    const QString& name, int32_t& value, int min, int max, int sliderMax, int increment);
  QWidget* createUnitSlider(const QString& name, double& value);
  QWidget* createMaterialRow(
    const QString& name,
    std::optional<std::string>& material,
    ElidedLabel*& label,
    QToolButton*& resetButton);
  void addShapeRow(
    const QString& label,
    QWidget* field,
    const QString& toolTip,
    std::function<bool(const mdl::TerrainSettings&)> used);

  void connectObservers();

  void setLandform(mdl::TerrainKind kind);
  void settingsChanged();
  void updateControls();
  void updateMaterials();
  void updateSelectionBoundsButton();
  void useSelectionBounds();
  mdl::TerrainMaterials materials() const;

  static Result computeResult(
    const mdl::TerrainSettings& settings, const std::atomic<bool>* cancel);
  void startJob();
  void pollJobs();
  void showResult(const Result& result);

  void createBrushes();
};

} // namespace tb::ui
