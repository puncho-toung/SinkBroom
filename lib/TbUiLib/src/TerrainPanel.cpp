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

#include "ui/TerrainPanel.h"

#include <QApplication>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QEvent>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLocale>
#include <QMetaObject>
#include <QPixmap>
#include <QPointer>
#include <QPushButton>
#include <QRandomGenerator>
#include <QScrollArea>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QSlider>
#include <QSpinBox>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>

#include "base/Logger.h"
#include "gl/MaterialManager.h"
#include "mdl/BrushFace.h"
#include "mdl/Map.h"
#include "mdl/Selection.h"
#include "ui/ElidedLabel.h"
#include "ui/MapDocument.h"
#include "ui/MapViewToolBox.h"
#include "ui/MapWindow.h"

#include "kd/result.h"

#include "vm/bbox.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <numeric>
#include <utility>

namespace tb::ui
{
namespace
{

using Kind = mdl::TerrainKind;
using Settings = mdl::TerrainSettings;

constexpr auto PreviewSize = 256;
// the edge of the world
constexpr auto MaxPosition = 131072;
constexpr auto MaxExtent = 2 * MaxPosition;
// with less of the walkable ground in one piece, the summary says so
constexpr auto MinWalkablePercent = 95;

// the materials while none is current, if the game has them: brushes without a material can
// hardly be seen
constexpr auto DefaultGroundMaterial = "polyhaven/terrain/rock/coast_sand_05";
constexpr auto DefaultCliffMaterial = "polyhaven/terrain/rock/rocky_trail";

bool hasLevels(const Settings& s)
{
  return s.kind == Kind::Mesa || s.kind == Kind::Terraces;
}

bool isNoiseBased(const Settings& s)
{
  return s.kind != Kind::Flat && s.kind != Kind::Noise && s.kind != Kind::Dunes;
}

/** The brushes' tops from above, north up, shaded and tinted by height; steep ones rust. */
QImage createPreviewImage(const mdl::TerrainGeneration& g)
{
  auto image = QImage{PreviewSize, PreviewSize, QImage::Format_RGB32};
  image.fill(qRgb(48, 48, 48));

  const bool ceilingOnly = g.cells.empty() && !g.ceilingCells.empty();
  const auto& cells = ceilingOnly ? g.ceilingCells : g.cells;
  if (cells.empty())
  {
    return image;
  }

  const auto scale = double(std::max(g.columns, g.rows)) / PreviewSize; // cells a pixel
  const auto left = (g.columns - PreviewSize * scale) / 2.0;
  const auto south = (g.rows - PreviewSize * scale) / 2.0;
  const auto heightRange = double(std::max(
    1,
    ceilingOnly ? (g.maxCeilingBottom - g.minCeilingBottom) : (g.maxTop - g.minTop)));
  constexpr auto light = std::array{-0.4, 0.5, 0.768}; // from the north west, high

  for (int py = 0; py < PreviewSize; ++py)
  {
    auto* line = reinterpret_cast<QRgb*>(image.scanLine(py));
    for (int px = 0; px < PreviewSize; ++px)
    {
      const auto x = left + (px + 0.5) * scale;
      const auto y = south + (PreviewSize - py - 0.5) * scale;
      const auto column = int(std::floor(x)), row = int(std::floor(y));
      if (column < 0 || column >= g.columns || row < 0 || row >= g.rows)
      {
        continue;
      }
      const auto& cell = cells[size_t(row) * size_t(g.columns) + size_t(column)];
      const auto u = x - column, v = y - row;
      const auto t = size_t(cell.diagonal == 0 ? (v <= u ? 0 : 1) : (u + v <= 1.0 ? 0 : 1));

      const auto& corners = mdl::terrainTriangleCorners(cell.diagonal, t);
      const auto& z = cell.tops[t];
      const double ax = corners[1][0] - corners[0][0], ay = corners[1][1] - corners[0][1];
      const double bx = corners[2][0] - corners[0][0], by = corners[2][1] - corners[0][1];
      const auto az = (double(z[1]) - z[0]) / g.cellSize;
      const auto bz = (double(z[2]) - z[0]) / g.cellSize;
      const auto nx = ay * bz - az * by, ny = az * bx - ax * bz, nz = ax * by - ay * bx;
      const auto facing = std::abs(nx * light[0] + ny * light[1] + nz * light[2])
                          / std::sqrt(nx * nx + ny * ny + nz * nz);
      const auto shade = 0.3 + 0.7 * std::min(facing, 1.0);
      const auto avgZ = (double(z[0]) + z[1] + z[2]) / 3.0;
      const auto h =
        ceilingOnly ? (double(g.maxCeilingBottom) - avgZ) / heightRange
                    : (avgZ - double(g.minTop)) / heightRange;
      const auto color =
        cell.steep[t] ? std::array{156.0, 92.0, 70.0}
                      : std::array{92.0 + 120.0 * h, 112.0 + 84.0 * h, 70.0 + 90.0 * h};
      line[px] =
        qRgb(int(color[0] * shade), int(color[1] * shade), int(color[2] * shade));
    }
  }
  return image;
}

/** Scrolls the panel, not the value, when the mouse wheel turns over an unfocused control. */
class WheelFilter : public QObject
{
public:
  using QObject::QObject;

  bool eventFilter(QObject* watched, QEvent* event) override
  {
    if (event->type() == QEvent::Wheel)
    {
      if (const auto* widget = qobject_cast<QWidget*>(watched);
          widget && !widget->hasFocus())
      {
        event->ignore();
        return true;
      }
    }
    return QObject::eventFilter(watched, event);
  }
};

void guardWheel(QWidget* widget)
{
  widget->setFocusPolicy(Qt::StrongFocus);
  widget->installEventFilter(new WheelFilter{widget});
}

QWidget* createRowWidget(const std::vector<std::pair<QWidget*, int>>& widgets)
{
  auto* layout = new QHBoxLayout{};
  layout->setContentsMargins(0, 0, 0, 0);
  for (const auto& [widget, stretch] : widgets)
  {
    layout->addWidget(widget, stretch);
  }
  auto* result = new QWidget{};
  result->setLayout(layout);
  return result;
}

QString warningText(const QString& text)
{
  return QString{"<span style=\"color:#d08030\">%1</span>"}.arg(text.toHtmlEscaped());
}

} // namespace

TerrainPanel::TerrainPanel(const SidebarContext& context, QWidget* parent)
  : SidebarPanel{parent}
  , m_document{context.document}
  , m_toolBox{context.toolBox}
  , m_startTimer{new QTimer{this}}
  , m_pollTimer{new QTimer{this}}
{
  m_startTimer->setSingleShot(true);
  m_startTimer->setInterval(100);
  connect(m_startTimer, &QTimer::timeout, this, [this]() { startJob(); });
  m_pollTimer->setInterval(30);
  connect(m_pollTimer, &QTimer::timeout, this, [this]() { pollJobs(); });

  mdl::setTerrainPreset(m_settings, Kind::Hills);
  createGui();
  connectObservers();

  updateControls();
  updateMaterials();
  updateSelectionBoundsButton();
}

TerrainPanel::~TerrainPanel()
{
  if (m_alive)
  {
    m_alive->store(false, std::memory_order_release);
  }
  if (m_createCancel)
  {
    m_createCancel->store(true, std::memory_order_relaxed);
  }
  if (m_createThread.joinable())
  {
    m_createThread.join();
  }
  // each job's future waits for it in its destructor
  for (auto& job : m_jobs)
  {
    *job.cancel = true;
  }
}

QString TerrainPanel::panelId() const
{
  return PanelId;
}

QString TerrainPanel::title() const
{
  return tr("Terrain");
}

std::filesystem::path TerrainPanel::iconPath() const
{
  return "Terrain.svg";
}

void TerrainPanel::panelShown()
{
  if (m_startedSerial != m_serial)
  {
    m_startTimer->start();
  }
}

void TerrainPanel::createGui()
{
  auto& s = m_settings;

  m_preview = new QLabel{};
  m_preview->setObjectName("TerrainPanel_Preview");
  m_preview->setFixedSize(PreviewSize, PreviewSize);
  m_preview->setToolTip(
    tr("The terrain seen from above, north up. Higher ground is lighter; ground that is "
       "too steep to walk on is red-brown."));
  m_summary = new QLabel{};
  m_summary->setObjectName("TerrainPanel_Summary");
  m_summary->setWordWrap(true);
  m_summary->setTextFormat(Qt::RichText);

  // the landform
  auto* kind = new QComboBox{};
  kind->setObjectName("TerrainPanel_Landform");
  kind->addItem(tr("Flat"), int(Kind::Flat));
  kind->addItem(tr("Plains"), int(Kind::Plains));
  kind->addItem(tr("Hills"), int(Kind::Hills));
  kind->addItem(tr("Dunes"), int(Kind::Dunes));
  kind->addItem(tr("Ridges"), int(Kind::Ridges));
  kind->addItem(tr("Mesa"), int(Kind::Mesa));
  kind->addItem(tr("Terraces"), int(Kind::Terraces));
  kind->addItem(tr("Caldera"), int(Kind::Caldera));
  kind->addItem(tr("Cavern"), int(Kind::Cavern));
  kind->addItem(tr("Fjords"), int(Kind::Fjords));
  kind->addItem(tr("River delta"), int(Kind::Delta));
  kind->addItem(tr("Voronoi noise"), int(Kind::Noise));
  guardWheel(kind);
  connect(kind, &QComboBox::activated, this, [this, kind]() {
    setLandform(Kind(kind->currentData().toInt()));
  });
  m_updaters.emplace_back(
    [this, kind]() { kind->setCurrentIndex(kind->findData(int(m_settings.kind))); });

  // the buttons take the focus when clicked, so that a number being typed counts first
  auto* defaults = new QToolButton{};
  defaults->setObjectName("TerrainPanel_Defaults");
  defaults->setText(tr("Reset"));
  defaults->setToolTip(tr("Back to the shape this landform starts with"));
  defaults->setFocusPolicy(Qt::StrongFocus);
  connect(defaults, &QToolButton::clicked, this, [this]() {
    mdl::setTerrainPreset(m_settings, m_settings.kind);
    settingsChanged();
  });

  auto* seed = createNumber("Seed", s.seed, 0, 1 << 30, 1);
  auto* randomSeed = new QToolButton{};
  randomSeed->setObjectName("TerrainPanel_RandomSeed");
  randomSeed->setText(tr("Random"));
  randomSeed->setToolTip(tr("Show another landscape with the same settings"));
  randomSeed->setFocusPolicy(Qt::StrongFocus);
  connect(randomSeed, &QToolButton::clicked, this, [this]() {
    m_settings.seed = QRandomGenerator::global()->bounded(1000000);
    settingsChanged();
  });

  auto* kindForm = new QFormLayout{};
  kindForm->addRow(tr("Landform"), createRowWidget({{kind, 1}, {defaults, 0}}));
  kindForm->addRow(tr("Seed"), createRowWidget({{seed, 1}, {randomSeed, 0}}));

  // the shape
  m_shapeForm = new QFormLayout{};
  addShapeRow(
    tr("Ground Z"),
    createNumber("Ground", s.ground, -MaxPosition, MaxPosition, 16),
    tr("The height (Z) of the lowest ground"),
    [](const auto&) { return true; });
  addShapeRow(
    tr("Height"),
    createSlider("Height", s.height, 0, 16384, 4096, 16),
    tr("How far the terrain rises above the lowest ground"),
    [](const auto& t) { return t.kind != Kind::Flat && t.kind != Kind::Terraces; });
  addShapeRow(
    tr("Feature size"),
    createSlider("Size", s.size, 512, 65536, 16384, 128),
    tr("How far apart the hills, dunes or ridges are"),
    [](const auto& t) { return t.kind != Kind::Flat; });
  addShapeRow(
    tr("Roughness"),
    createUnitSlider("Roughness", s.roughness),
    tr("How strong the smaller bumps are"),
    [](const auto& t) { return isNoiseBased(t) || t.kind == Kind::Noise; });
  addShapeRow(
    tr("Sharpness"),
    createUnitSlider("Sharpness", s.sharpness),
    tr("From rolling hills to sharp crests"),
    isNoiseBased);
  addShapeRow(
    tr("Erosion"),
    createUnitSlider("Erosion", s.erosion),
    tr("Smooths the slopes and valleys but keeps the crests"),
    isNoiseBased);
  auto* windWidget = createSlider("Wind", s.wind, 0, 359, 359, 1);
  addShapeRow(
    tr("Wind direction"),
    windWidget,
    tr("Direction for wind, fjord axis, or river flow in degrees: 0 is +X, 90 is +Y"),
    [](const auto& t) {
      return t.kind == Kind::Dunes || t.kind == Kind::Fjords || t.kind == Kind::Delta;
    });
  if (auto* windLabel = qobject_cast<QLabel*>(m_shapeForm->labelForField(windWidget)))
  {
    m_updaters.emplace_back([this, windLabel]() {
      windLabel->setText(
        m_settings.kind == Kind::Fjords  ? tr("Fjord direction")
        : m_settings.kind == Kind::Delta ? tr("Flow direction")
                                         : tr("Wind direction"));
    });
  }
  addShapeRow(
    tr("Levels"),
    createNumber("Levels", s.levels, 1, 16, 1),
    tr("How many levels are stacked"),
    hasLevels);
  addShapeRow(
    tr("Level height"),
    createSlider("LevelHeight", s.levelHeight, 16, 1024, 1024, 16),
    tr("The height of one level"),
    hasLevels);

  auto* edges = new QComboBox{};
  edges->setObjectName("TerrainPanel_Edges");
  edges->addItem(tr("Walls"));
  edges->addItem(tr("Ramps"));
  guardWheel(edges);
  connect(edges, &QComboBox::activated, this, [this](const int index) {
    m_settings.ramps = index == 1;
    settingsChanged();
  });
  m_updaters.emplace_back(
    [this, edges]() { edges->setCurrentIndex(m_settings.ramps ? 1 : 0); });
  addShapeRow(
    tr("Level edges"), edges, tr("What lies between one level and the next"), hasLevels);
  addShapeRow(
    tr("Ways up"),
    createUnitSlider("Breaks", s.breaks),
    tr("How much of the walls is opened into ramps"),
    [](const auto& t) { return hasLevels(t) && !t.ramps; });
  addShapeRow(
    tr("Plateau cover"),
    createUnitSlider("Cover", s.cover),
    tr("About how much of the area the plateaus take"),
    [](const auto& t) { return t.kind == Kind::Mesa; });
  addShapeRow(
    tr("Concentric rings"),
    createSlider("Rings", s.rings, 1, 8, 8, 1),
    tr("Number of concentric ridges around the caldera: 1 for a single rim, 2 or more "
       "for ripple rings"),
    [](const auto& t) { return t.kind == Kind::Caldera; });
  addShapeRow(
    tr("Ripple decay"),
    createUnitSlider("RingDecay", s.ringDecay),
    tr("How much outer concentric rings drop in height compared to the inner rim"),
    [](const auto& t) { return t.kind == Kind::Caldera && t.rings > 1; });

  auto* cavernSurface = new QComboBox{};
  cavernSurface->setObjectName("TerrainPanel_CavernSurface");
  cavernSurface->addItem(tr("Floor (stalagmites)"), int(mdl::CavernSurface::Floor));
  cavernSurface->addItem(tr("Ceiling (stalactites)"), int(mdl::CavernSurface::Ceiling));
  cavernSurface->addItem(tr("Floor & ceiling"), int(mdl::CavernSurface::Both));
  guardWheel(cavernSurface);
  connect(cavernSurface, &QComboBox::activated, this, [this, cavernSurface]() {
    m_settings.cavernSurface = mdl::CavernSurface(cavernSurface->currentData().toInt());
    settingsChanged();
  });
  m_updaters.emplace_back([this, cavernSurface]() {
    cavernSurface->setCurrentIndex(
      cavernSurface->findData(int(m_settings.cavernSurface)));
  });
  addShapeRow(
    tr("Surface"),
    cavernSurface,
    tr("Generate a cavern floor with stalagmites, a hanging ceiling with stalactites, or "
       "both"),
    [](const auto& t) { return t.kind == Kind::Cavern; });
  addShapeRow(
    tr("Formations"),
    createUnitSlider("Speleothems", s.speleothems),
    tr("Density and height of stalagmites and stalactites"),
    [](const auto& t) { return t.kind == Kind::Cavern; });
  addShapeRow(
    tr("Cave clearance"),
    createSlider("CavernClearance", s.cavernClearance, 0, 8192, 2048, 16),
    tr("Minimum vertical space between the tallest stalagmites and lowest stalactites"),
    [](const auto& t) {
      return t.kind == Kind::Cavern && t.cavernSurface == mdl::CavernSurface::Both;
    });
  addShapeRow(
    tr("Channel width"),
    createUnitSlider("ChannelWidth", s.channelWidth),
    tr("How wide the carved inlets or river channels are relative to the surrounding land"),
    [](const auto& t) { return t.kind == Kind::Fjords || t.kind == Kind::Delta; });

  auto* detail = new QComboBox{};
  detail->setObjectName("TerrainPanel_Detail");
  detail->addItem(tr("Fine (heights on 8)"), int(mdl::TerrainDetail::Fine));
  detail->addItem(tr("Medium (heights on 16)"), int(mdl::TerrainDetail::Medium));
  detail->addItem(tr("Coarse (larger facets)"), int(mdl::TerrainDetail::Coarse));
  guardWheel(detail);
  connect(detail, &QComboBox::activated, this, [this, detail]() {
    m_settings.detail = mdl::TerrainDetail(detail->currentData().toInt());
    settingsChanged();
  });
  m_updaters.emplace_back([this, detail]() {
    detail->setCurrentIndex(detail->findData(int(m_settings.detail)));
  });
  addShapeRow(
    tr("Detail"),
    detail,
    tr("The grid that the heights are on. With brushes 128 wide, Coarse also makes the "
       "facets 256 wide."),
    [](const auto& t) { return t.kind != Kind::Flat && t.kind != Kind::Noise; });
  auto* shapeBox = new QGroupBox{tr("Shape")};
  shapeBox->setLayout(m_shapeForm);

  // the area
  m_selectionBoundsButton = new QToolButton{};
  m_selectionBoundsButton->setObjectName("TerrainPanel_SelectionBounds");
  m_selectionBoundsButton->setText(tr("Use Selection Bounds"));
  m_selectionBoundsButton->setToolTip(
    tr("Take X, Y and the bottom from the selected objects, for example a box drawn with "
       "the shape tool. The box itself stays in the map: delete it once its bounds are "
       "taken."));
  m_selectionBoundsButton->setFocusPolicy(Qt::StrongFocus);
  connect(m_selectionBoundsButton, &QToolButton::clicked, this, [this]() {
    useSelectionBounds();
  });

  auto* cellSize = new QComboBox{};
  cellSize->setObjectName("TerrainPanel_BrushWidth");
  cellSize->addItem("128", 128);
  cellSize->addItem("256", 256);
  cellSize->setToolTip(tr("The width of one brush; 256 makes a quarter as many brushes"));
  guardWheel(cellSize);
  connect(cellSize, &QComboBox::activated, this, [this, cellSize]() {
    m_settings.cellSize = cellSize->currentData().toInt();
    settingsChanged();
  });
  m_updaters.emplace_back([this, cellSize]() {
    cellSize->setCurrentIndex(cellSize->findData(m_settings.cellSize));
  });

  auto* bottom = createNumber("Bottom", s.bottom, -MaxPosition, MaxPosition, 16);
  bottom->setToolTip(tr("The height (Z) of the flat underside of the brushes"));

  auto* areaForm = new QFormLayout{};
  areaForm->addRow(
    tr("Position X, Y"),
    createRowWidget(
      {{createNumber("X", s.x, -MaxPosition, MaxPosition, 256), 1},
       {createNumber("Y", s.y, -MaxPosition, MaxPosition, 256), 1}}));
  areaForm->addRow(
    tr("Size X, Y"),
    createRowWidget(
      {{createNumber("Width", s.width, 128, MaxExtent, 256), 1},
       {createNumber("Depth", s.depth, 128, MaxExtent, 256), 1}}));
  areaForm->addRow(tr("Bottom Z"), bottom);
  areaForm->addRow(tr("Brush width"), cellSize);
  areaForm->addRow(QString{}, m_selectionBoundsButton);
  auto* areaBox = new QGroupBox{tr("Area")};
  areaBox->setLayout(areaForm);

  // the materials
  auto* materialForm = new QFormLayout{};
  materialForm->addRow(
    tr("Ground"),
    createMaterialRow("Ground", m_groundMaterial, m_groundLabel, m_groundResetButton));
  materialForm->addRow(
    tr("Cliffs"),
    createMaterialRow("Cliff", m_cliffMaterial, m_cliffLabel, m_cliffResetButton));
  m_groundResetButton->setToolTip(tr("Follow the current material again"));
  m_cliffResetButton->setToolTip(tr("Use the ground material again"));
  auto* materialHint = new QLabel{
    tr("Click a material in the material browser, then Use Current. Cliffs are steep ground, "
       "the sides and the underside.")};
  materialHint->setWordWrap(true);
  materialForm->addRow(materialHint);
  auto* materialBox = new QGroupBox{tr("Materials")};
  materialBox->setLayout(materialForm);

  auto* settingsLayout = new QVBoxLayout{};
  settingsLayout->addWidget(m_preview, 0, Qt::AlignHCenter);
  settingsLayout->addWidget(m_summary);
  settingsLayout->addLayout(kindForm);
  settingsLayout->addWidget(shapeBox);
  settingsLayout->addWidget(areaBox);
  settingsLayout->addWidget(materialBox);
  settingsLayout->addStretch(1);
  auto* settingsWidget = new QWidget{};
  settingsWidget->setLayout(settingsLayout);
  auto* scrollArea = new QScrollArea{};
  scrollArea->setFrameShape(QFrame::NoFrame);
  scrollArea->setWidgetResizable(true);
  scrollArea->setWidget(settingsWidget);
  // never scrolls sideways: the dock is at least as wide as the settings
  scrollArea->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  scrollArea->setMinimumWidth(
    settingsWidget->minimumSizeHint().width()
    + scrollArea->verticalScrollBar()->sizeHint().width());

  m_createButton = new QPushButton{tr("Create Brushes")};
  m_createButton->setObjectName("TerrainPanel_Create");
  m_createButton->setToolTip(
    tr("Add the terrain to the map as brushes and select them. To change it afterwards, "
       "undo, adjust the settings and create it again."));
  connect(m_createButton, &QPushButton::clicked, this, [this]() { createBrushes(); });

  auto* createLayout = new QHBoxLayout{};
  createLayout->setContentsMargins(8, 4, 8, 8);
  createLayout->addWidget(m_createButton);

  auto* layout = new QVBoxLayout{};
  layout->setContentsMargins(0, 0, 0, 0);
  layout->setSpacing(0);
  layout->addWidget(scrollArea, 1);
  layout->addLayout(createLayout);
  setLayout(layout);
}

QWidget* TerrainPanel::createNumber(
  const QString& name, int32_t& value, const int min, const int max, const int increment)
{
  auto* spin = new QSpinBox{};
  spin->setObjectName("TerrainPanel_" + name);
  spin->setRange(min, max);
  spin->setSingleStep(increment);
  // a typed number counts when it is finished, not digit by digit
  spin->setKeyboardTracking(false);
  guardWheel(spin);
  connect(spin, &QSpinBox::valueChanged, this, [this, &value](const int newValue) {
    value = newValue;
    settingsChanged();
  });
  m_updaters.emplace_back([spin, &value]() {
    const auto blocker = QSignalBlocker{spin};
    spin->setValue(value);
  });
  return spin;
}

QWidget* TerrainPanel::createSlider(
  const QString& name,
  int32_t& value,
  const int min,
  const int max,
  const int sliderMax,
  const int increment)
{
  // the slider covers the usual values, the number all of them
  auto* number = createNumber(name, value, min, max, increment);
  auto* slider = new QSlider{Qt::Horizontal};
  slider->setRange(min / increment, sliderMax / increment);
  slider->setPageStep(8);
  guardWheel(slider);
  connect(
    slider, &QSlider::valueChanged, this, [this, &value, increment](const int steps) {
      value = steps * increment;
      settingsChanged();
    });
  m_updaters.emplace_back([slider, &value, increment]() {
    const auto blocker = QSignalBlocker{slider};
    slider->setValue(value / increment);
  });
  return createRowWidget({{slider, 1}, {number, 0}});
}

QWidget* TerrainPanel::createUnitSlider(const QString& name, double& value)
{
  auto* spin = new QDoubleSpinBox{};
  spin->setObjectName("TerrainPanel_" + name);
  spin->setRange(0.0, 1.0);
  spin->setDecimals(2);
  spin->setSingleStep(0.05);
  spin->setKeyboardTracking(false);
  guardWheel(spin);
  connect(
    spin, &QDoubleSpinBox::valueChanged, this, [this, &value](const double newValue) {
      value = newValue;
      settingsChanged();
    });
  auto* slider = new QSlider{Qt::Horizontal};
  slider->setRange(0, 100);
  slider->setPageStep(10);
  guardWheel(slider);
  connect(slider, &QSlider::valueChanged, this, [this, &value](const int percent) {
    value = percent / 100.0;
    settingsChanged();
  });
  m_updaters.emplace_back([spin, slider, &value]() {
    const auto spinBlocker = QSignalBlocker{spin};
    const auto sliderBlocker = QSignalBlocker{slider};
    spin->setValue(value);
    slider->setValue(int(std::lround(value * 100.0)));
  });
  return createRowWidget({{slider, 1}, {spin, 0}});
}

QWidget* TerrainPanel::createMaterialRow(
  const QString& name,
  std::optional<std::string>& material,
  ElidedLabel*& label,
  QToolButton*& resetButton)
{
  label = new ElidedLabel{Qt::ElideRight};
  label->setObjectName("TerrainPanel_" + name + "Material");

  auto* useCurrentButton = new QToolButton{};
  useCurrentButton->setObjectName("TerrainPanel_" + name + "UseCurrent");
  useCurrentButton->setText(tr("Use Current"));
  useCurrentButton->setToolTip(
    tr("Take the material that is current in the material browser, and keep it"));
  connect(useCurrentButton, &QToolButton::clicked, this, [this, &material]() {
    material = m_document.map().currentMaterialName();
    updateMaterials();
  });
  resetButton = new QToolButton{};
  resetButton->setObjectName("TerrainPanel_" + name + "Reset");
  resetButton->setText(tr("Reset"));
  connect(resetButton, &QToolButton::clicked, this, [this, &material]() {
    material = std::nullopt;
    updateMaterials();
  });
  return createRowWidget({{label, 1}, {useCurrentButton, 0}, {resetButton, 0}});
}

void TerrainPanel::addShapeRow(
  const QString& label,
  QWidget* field,
  const QString& toolTip,
  std::function<bool(const Settings&)> used)
{
  field->setToolTip(toolTip);
  m_shapeForm->addRow(label, field);
  m_shapeForm->labelForField(field)->setToolTip(toolTip);
  m_rows.push_back(Row{field, std::move(used)});
}

void TerrainPanel::connectObservers()
{
  m_notifierConnection += m_document.documentWasLoadedNotifier.connect([this]() {
    if (m_createCancel)
    {
      m_createCancel->store(true, std::memory_order_relaxed);
    }
    ++m_createGeneration;
    if (m_createThread.joinable())
    {
      m_createThread.join();
    }
    m_createCancel.reset();
    if (m_createButton)
    {
      m_createButton->setEnabled(true);
    }
    if (auto* mapWindow = qobject_cast<MapWindow*>(window()))
    {
      mapWindow->endProgress(m_createProgressToken);
    }
    m_groundMaterial = std::nullopt;
    m_cliffMaterial = std::nullopt;
    updateMaterials();
    updateSelectionBoundsButton();
    // the new map may have other world bounds
    settingsChanged();
  });
  m_notifierConnection += m_document.currentMaterialNameDidChangeNotifier.connect(
    [this]() { updateMaterials(); });
  m_notifierConnection += m_document.materialCollectionsDidChangeNotifier.connect(
    [this]() { updateMaterials(); });
  m_notifierConnection += m_document.selectionDidChangeNotifier.connect(
    [this](const auto&) { updateSelectionBoundsButton(); });
}

void TerrainPanel::setLandform(const Kind kind)
{
  if (kind == m_settings.kind)
  {
    return;
  }
  m_leftSettings[m_settings.kind] = m_settings;
  mdl::setTerrainPreset(m_settings, kind);
  if (const auto it = m_leftSettings.find(kind); it != m_leftSettings.end())
  {
    // its shape as it was left, in the present area
    auto settings = it->second;
    settings.ground = m_settings.bottom + (settings.ground - settings.bottom);
    settings.x = m_settings.x;
    settings.y = m_settings.y;
    settings.width = m_settings.width;
    settings.depth = m_settings.depth;
    settings.bottom = m_settings.bottom;
    settings.cellSize = m_settings.cellSize;
    settings.seed = m_settings.seed;
    m_settings = settings;
  }
  settingsChanged();
}

void TerrainPanel::settingsChanged()
{
  m_settings.size =
    std::max(m_settings.size, mdl::terrainMinSize(m_settings.kind, m_settings.cellSize));
  ++m_serial;
  updateControls();
  m_createButton->setEnabled(true);
  m_startTimer->start();
}

void TerrainPanel::updateControls()
{
  for (const auto& update : m_updaters)
  {
    update();
  }
  for (const auto& row : m_rows)
  {
    m_shapeForm->setRowVisible(row.field, row.used(m_settings));
  }
}

void TerrainPanel::updateMaterials()
{
  const auto shortName = [](const std::string& material) {
    return material == mdl::BrushFace::NoMaterialName
             ? tr("none")
             : QString::fromStdString(material.substr(material.find_last_of('/') + 1));
  };

  const auto [ground, cliff] = materials();
  m_groundLabel->setText(
    !m_groundMaterial && ground == m_document.map().currentMaterialName()
      ? tr("%1 (current)").arg(shortName(ground))
      : shortName(ground));
  m_groundLabel->setToolTip(QString::fromStdString(ground));
  m_groundResetButton->setVisible(m_groundMaterial.has_value());

  m_cliffLabel->setText(
    m_cliffMaterial || cliff != ground ? shortName(cliff) : tr("Same as ground"));
  m_cliffLabel->setToolTip(QString::fromStdString(cliff));
  m_cliffResetButton->setVisible(m_cliffMaterial.has_value());
}

void TerrainPanel::updateSelectionBoundsButton()
{
  m_selectionBoundsButton->setEnabled(m_document.map().selection().hasNodes());
}

void TerrainPanel::useSelectionBounds()
{
  const auto bounds = m_document.map().selectionBounds();
  if (!bounds)
  {
    return;
  }
  const auto toNumber = [](const double value) {
    return int32_t(std::clamp(value, double(-MaxPosition), double(MaxPosition)));
  };
  auto& s = m_settings;
  s.x = toNumber(std::floor(bounds->min.x()));
  s.y = toNumber(std::floor(bounds->min.y()));
  s.width = std::clamp(toNumber(std::ceil(bounds->max.x())) - s.x, 128, MaxExtent);
  s.depth = std::clamp(toNumber(std::ceil(bounds->max.y())) - s.y, 128, MaxExtent);
  // the ground keeps its height above the bottom
  const auto thickness = s.ground - s.bottom;
  s.bottom = toNumber(std::floor(bounds->min.z()));
  s.ground = toNumber(double(s.bottom) + thickness);
  settingsChanged();
}

mdl::TerrainMaterials TerrainPanel::materials() const
{
  const auto& map = m_document.map();
  if (
    !m_groundMaterial && map.currentMaterialName() == mdl::BrushFace::NoMaterialName
    && map.materialManager().material(DefaultGroundMaterial)
    && map.materialManager().material(DefaultCliffMaterial))
  {
    return {DefaultGroundMaterial, m_cliffMaterial.value_or(DefaultCliffMaterial)};
  }
  const auto ground = m_groundMaterial.value_or(map.currentMaterialName());
  return {ground, m_cliffMaterial.value_or(ground)};
}

TerrainPanel::Result TerrainPanel::computeResult(
  const Settings& settings, const std::atomic<bool>* cancel)
{
  auto generation = mdl::generateTerrain(settings, cancel);
  auto image = generation.cancelled ? QImage{} : createPreviewImage(generation);
  return Result{std::move(generation), std::move(image)};
}

void TerrainPanel::startJob()
{
  if (!isVisible())
  {
    // computed once the panel is shown
    return;
  }
  for (auto& job : m_jobs)
  {
    *job.cancel = true;
  }
  auto cancel = std::make_shared<std::atomic<bool>>(false);
  auto future = std::async(std::launch::async, [settings = m_settings, cancel]() {
    return computeResult(settings, cancel.get());
  });
  m_jobs.push_back(Job{std::move(cancel), std::move(future), m_serial});
  m_startedSerial = m_serial;
  m_pollTimer->start();
}

void TerrainPanel::pollJobs()
{
  std::erase_if(m_jobs, [&](auto& job) {
    if (job.future.wait_for(std::chrono::seconds{0}) != std::future_status::ready)
    {
      return false;
    }
    auto result = job.future.get();
    if (job.serial == m_serial && m_resultSerial != m_serial && !result.generation.cancelled)
    {
      showResult(result);
      m_generation = std::move(result.generation);
      m_resultSerial = job.serial;
    }
    return true;
  });
  if (m_jobs.empty())
  {
    m_pollTimer->stop();
  }
}

void TerrainPanel::showResult(const Result& result)
{
  const auto& g = result.generation;
  m_preview->setPixmap(QPixmap::fromImage(result.image));

  const auto minZ =
    !g.cells.empty() ? double(g.bottom) : double(g.minCeilingBottom);
  const auto maxZ = !g.ceilingCells.empty()
                      ? double(std::max(g.ceilingTop, int32_t(minZ) + 1))
                      : double(std::max(g.maxTop, g.bottom + 1));
  const auto bounds = vm::bbox3d{
    vm::vec3d{double(g.x), double(g.y), minZ},
    vm::vec3d{
      double(g.x) + double(g.columns) * g.cellSize,
      double(g.y) + double(g.rows) * g.cellSize,
      maxZ}};
  auto error = QString::fromStdString(g.error);
  if (error.isEmpty() && !m_document.map().worldBounds().encloses(bounds))
  {
    error =
      tr("The terrain reaches past the edge of the world: move it or make it smaller.");
  }
  m_createButton->setEnabled(error.isEmpty());
  if (!error.isEmpty())
  {
    m_summary->setText(warningText(error));
    return;
  }

  // the area as it comes out, grown to whole brushes
  auto text = QString{};
  if (!g.cells.empty() && !g.ceilingCells.empty())
  {
    text = tr("%1 brushes<br>X %2 to %3, Y %4 to %5<br>floor Z %6 to %7, ceiling Z %8 to %9")
             .arg(QLocale{}.toString(qulonglong(g.brushCount)))
             .arg(g.x)
             .arg(g.x + g.columns * g.cellSize)
             .arg(g.y)
             .arg(g.y + g.rows * g.cellSize)
             .arg(g.minTop)
             .arg(g.maxTop)
             .arg(g.minCeilingBottom)
             .arg(g.maxCeilingBottom);
  }
  else if (!g.ceilingCells.empty())
  {
    text = tr("%1 brushes<br>X %2 to %3, Y %4 to %5, ceiling Z %6 to %7")
             .arg(QLocale{}.toString(qulonglong(g.brushCount)))
             .arg(g.x)
             .arg(g.x + g.columns * g.cellSize)
             .arg(g.y)
             .arg(g.y + g.rows * g.cellSize)
             .arg(g.minCeilingBottom)
             .arg(g.maxCeilingBottom);
  }
  else
  {
    text = tr("%1 brushes<br>X %2 to %3, Y %4 to %5, tops at Z %6 to %7")
             .arg(QLocale{}.toString(qulonglong(g.brushCount)))
             .arg(g.x)
             .arg(g.x + g.columns * g.cellSize)
             .arg(g.y)
             .arg(g.y + g.rows * g.cellSize)
             .arg(g.minTop)
             .arg(g.maxTop);
  }
  if (!g.walkableParts.empty())
  {
    const auto total =
      std::accumulate(g.walkableParts.begin(), g.walkableParts.end(), uint64_t(0));
    const auto percent = 100 * uint64_t(g.walkableParts.front()) / total;
    if (percent < MinWalkablePercent)
    {
      text +=
        "<br>"
        + warningText(
          (m_settings.ramps
             ? tr("Only %1 % of the walkable ground is connected. Lower levels or a larger "
                  "feature size make the ramps less steep.")
             : tr("Only %1 % of the walkable ground is connected. More ways up, or ramps, "
                  "connect the rest."))
            .arg(percent));
    }
  }
  m_summary->setText(text);
}

void TerrainPanel::createBrushes()
{
  if (m_resultSerial != m_serial)
  {
    // the preview has not caught up with the settings yet
    auto result = computeResult(m_settings, nullptr);
    showResult(result);
    m_generation = std::move(result.generation);
    m_resultSerial = m_serial;
  }
  if (!m_createButton->isEnabled() || m_createThread.joinable())
  {
    return;
  }

  auto& map = m_document.map();
  // the new brushes are to be moved like any selection, not edited by a tool still active
  m_toolBox.deactivateAllTools();

  if (
    m_generation && m_generation->brushCount > 4096u
    && qobject_cast<MapWindow*>(window()) != nullptr)
  {
    auto* mapWindow = qobject_cast<MapWindow*>(window());
    const auto generation = *m_generation;
    const auto mats = materials();
    const auto params = mdl::terrainBuildParamsForMap(map);
    auto& taskManager = map.taskManager();

    auto cancelFlag = std::make_shared<std::atomic<bool>>(false);
    auto aliveFlag = m_alive;
    m_createCancel = cancelFlag;
    const auto gen = ++m_createGeneration;
    m_createButton->setEnabled(false);

    auto self = QPointer<TerrainPanel>{this};
    auto windowPtr = QPointer<MapWindow>{mapWindow};

    const auto progressToken = mapWindow->beginProgress(tr("Creating terrain..."), true, [self]() {
      if (self && self->m_createCancel)
      {
        self->m_createCancel->store(true, std::memory_order_relaxed);
      }
    });
    m_createProgressToken = progressToken;

    m_createThread = std::thread([this,
                                  self,
                                  windowPtr,
                                  aliveFlag,
                                  gen,
                                  progressToken,
                                  params,
                                  generation,
                                  mats,
                                  &taskManager,
                                  cancelFlag]() {
      auto lastPct = std::atomic<int>{-1};
      const auto onProgress = [&](const int pct) {
        int prev = lastPct.load(std::memory_order_relaxed);
        while (pct > prev && !lastPct.compare_exchange_weak(prev, pct, std::memory_order_relaxed))
        {
        }
        if (pct > prev && aliveFlag->load(std::memory_order_acquire))
        {
          QMetaObject::invokeMethod(
            this,
            [self, windowPtr, gen, progressToken, pct]() {
              if (self && gen == self->m_createGeneration && windowPtr)
              {
                windowPtr->updateProgress(progressToken, pct);
              }
            },
            Qt::QueuedConnection);
        }
      };

      tb::Result<std::vector<mdl::Brush>> buildResult = Error{"Failed to build terrain"};
      try
      {
        buildResult = mdl::buildTerrainBrushes(
          params, generation, mats, taskManager, cancelFlag.get(), onProgress);
      }
      catch (const std::exception& e)
      {
        buildResult = Error{e.what()};
      }
      catch (...)
      {
        buildResult = Error{"Unknown exception while building terrain"};
      }

      if (aliveFlag->load(std::memory_order_acquire))
      {
        auto sharedResult =
          std::make_shared<tb::Result<std::vector<mdl::Brush>>>(std::move(buildResult));
        QMetaObject::invokeMethod(
          this,
          [self, windowPtr, gen, progressToken, cancelFlag, sharedResult]() {
            if (!self || gen != self->m_createGeneration)
            {
              return;
            }
            if (self->m_createThread.joinable())
            {
              self->m_createThread.join();
            }
            self->m_createCancel.reset();
            self->m_createButton->setEnabled(true);
            if (windowPtr)
            {
              windowPtr->endProgress(progressToken);
            }
            if (
              cancelFlag->load(std::memory_order_relaxed)
              || (windowPtr && windowPtr->isLoadingDocument()))
            {
              return;
            }
            if (sharedResult->is_success())
            {
              QApplication::setOverrideCursor(Qt::WaitCursor);
              mdl::insertTerrainBrushes(
                self->m_document.map(), std::move(*sharedResult).value())
                | kdl::transform([&]() { emit self->brushesCreated(); })
                | kdl::transform_error([&](const auto& e) {
                    self->m_document.map().logger().error()
                      << "Could not create the terrain: " << e.msg;
                  });
              QApplication::restoreOverrideCursor();
            }
            else
            {
              self->m_document.map().logger().error()
                << "Could not create the terrain: "
                << std::get<Error>(sharedResult->error()).msg;
            }
          },
          Qt::QueuedConnection);
      }
    });
    return;
  }

  QApplication::setOverrideCursor(Qt::WaitCursor);
  mdl::createTerrainBrushes(map, *m_generation, materials())
    | kdl::transform([&]() { emit brushesCreated(); })
    | kdl::transform_error([&](const auto& e) {
        map.logger().error() << "Could not create the terrain: " << e.msg;
      });
  QApplication::restoreOverrideCursor();
}

} // namespace tb::ui
