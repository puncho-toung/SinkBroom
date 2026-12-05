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

#include "ui/TerrainGeneratorDialog.h"

#include <QApplication>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QPixmap>
#include <QPushButton>
#include <QSlider>
#include <QSpinBox>
#include <QTimer>
#include <QVBoxLayout>

#include "gl/MaterialManager.h"
#include "mdl/Map.h"
#include "mdl/Map_Terrain.h"
#include "mdl/Terrain.h"

#include <fmt/format.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <climits>
#include <cmath>
#include <future>
#include <memory>
#include <optional>
#include <unordered_map>
#include <vector>

namespace tb::ui
{
namespace
{

using Kind = mdl::TerrainGeneratorKind;
constexpr auto PreviewSide = 256;

// LF1 item 7: the tops OK would add seen from above, north up, every lattice triangle
// flat-shaded by its normal and tinted by its height; a top cap in another material than
// the floor's (the cliff material) is rust
QImage previewImage(const mdl::TerrainGeneration& generation)
{
  auto image = QImage{PreviewSide, PreviewSide, QImage::Format_RGB32};
  image.fill(qRgb(48, 48, 48));
  if (generation.tiles.empty())
  {
    return image;
  }
  auto tiles = std::unordered_map<uint32_t, const mdl::Terrain*>{};
  auto tx0 = INT_MAX, ty0 = INT_MAX, tx1 = INT_MIN, ty1 = INT_MIN;
  for (const auto& terrain : generation.tiles)
  {
    tiles.emplace(terrain->tileId(), terrain.get());
    tx0 = std::min(tx0, int(terrain->tx()));
    ty0 = std::min(ty0, int(terrain->ty()));
    tx1 = std::max(tx1, int(terrain->tx()));
    ty1 = std::max(ty1, int(terrain->ty()));
  }
  const auto scale =
    double(std::max(tx1 - tx0 + 1, ty1 - ty0 + 1)) * 1024.0 / PreviewSide;
  const auto zspan = double(std::max(1, generation.zmax - generation.zmin));
  constexpr double light[3] = {-0.4, 0.5, 0.768}; // from the north-west, high
  for (auto py = 0; py < PreviewSide; ++py)
  {
    auto* line = reinterpret_cast<QRgb*>(image.scanLine(py));
    for (auto px = 0; px < PreviewSide; ++px)
    {
      const auto x = tx0 * 1024.0 + (px + 0.5) * scale;
      const auto y = ty0 * 1024.0 + (PreviewSide - py - 0.5) * scale;
      const auto tx = int(std::floor(x / 1024.0)), ty = int(std::floor(y / 1024.0));
      if (tx > tx1 || ty > ty1)
      {
        continue;
      }
      const auto found = tiles.find(mdl::Terrain::makeTileId(int16_t(tx), int16_t(ty)));
      if (found == tiles.end())
      {
        continue;
      }
      const auto& terrain = *found->second;
      const auto& tile = terrain.tile();
      const auto step = double(terrain.step());
      const auto n = 1024 / int(terrain.step());
      const auto lx = x - tx * 1024.0, ly = y - ty * 1024.0;
      const auto ci = std::min(n - 1, int(lx / step)),
                 cj = std::min(n - 1, int(ly / step));
      const auto u = lx - ci * step, v = ly - cj * step;
      const auto& column = tile.cols[size_t(cj * n + ci)];
      const auto tri = column.diagonal == 0 ? (v <= u ? 0 : 1) : (u + v <= step ? 0 : 1);
      if (column.count[tri] == 0)
      {
        continue;
      }
      const auto& span = tile.spans[column.first[tri] + column.count[tri] - 1];
      double p[3][3];
      for (size_t k = 0; k < 3; ++k)
      {
        const auto& sample = tile.samples[span.sample[k + 3]];
        p[k][0] = sample.x;
        p[k][1] = sample.y;
        p[k][2] = sample.z;
      }
      const double a[3] = {p[1][0] - p[0][0], p[1][1] - p[0][1], p[1][2] - p[0][2]};
      const double b[3] = {p[2][0] - p[0][0], p[2][1] - p[0][1], p[2][2] - p[0][2]};
      const double normal[3] = {
        a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
      const auto length =
        std::sqrt(normal[0] * normal[0] + normal[1] * normal[1] + normal[2] * normal[2]);
      const auto facing =
        length > 0.0
          ? std::abs(normal[0] * light[0] + normal[1] * light[1] + normal[2] * light[2])
              / length
          : 1.0;
      const auto shade = 0.3 + 0.7 * facing;
      const auto& materials = terrain.materials();
      const auto cliff = span.material[0] < materials.size()
                         && materials[span.material[0]] != materials.front();
      const auto h = std::clamp(
        ((p[0][2] + p[1][2] + p[2][2]) / 3.0 + terrain.origin()[2] - generation.zmin)
          / zspan,
        0.0,
        1.0);
      const auto rgb = cliff ? std::array<double, 3>{156.0, 92.0, 70.0}
                             : std::array<double, 3>{
                                 92.0 + 120.0 * h, 112.0 + 84.0 * h, 70.0 + 90.0 * h};
      line[px] = qRgb(int(rgb[0] * shade), int(rgb[1] * shade), int(rgb[2] * shade));
    }
  }
  return image;
}

// a slider and a spin box on one value (ruling 9: sizes by sliders)
struct IntSlider
{
  QSlider* slider = nullptr;
  QSpinBox* spin = nullptr;
  QWidget* widget = nullptr;
};

IntSlider makeIntSlider(const int lo, const int hi, const int step)
{
  auto result = IntSlider{new QSlider{Qt::Horizontal}, new QSpinBox{}, new QWidget{}};
  result.slider->setRange(lo, hi);
  result.slider->setSingleStep(step);
  result.slider->setPageStep(step * 8);
  result.spin->setRange(lo, hi);
  result.spin->setSingleStep(step);
  QObject::connect(
    result.slider, &QSlider::valueChanged, result.spin, &QSpinBox::setValue);
  QObject::connect(
    result.spin,
    QOverload<int>::of(&QSpinBox::valueChanged),
    result.slider,
    &QSlider::setValue);
  auto* layout = new QHBoxLayout{};
  layout->setContentsMargins(0, 0, 0, 0);
  layout->addWidget(result.slider, 1);
  layout->addWidget(result.spin);
  result.widget->setLayout(layout);
  return result;
}

struct UnitSlider
{
  QSlider* slider = nullptr;
  QDoubleSpinBox* spin = nullptr;
  QWidget* widget = nullptr;
};

UnitSlider makeUnitSlider()
{
  auto result =
    UnitSlider{new QSlider{Qt::Horizontal}, new QDoubleSpinBox{}, new QWidget{}};
  result.slider->setRange(0, 100);
  result.slider->setPageStep(10);
  result.spin->setRange(0.0, 1.0);
  result.spin->setDecimals(2);
  result.spin->setSingleStep(0.05);
  auto* spin = result.spin;
  auto* slider = result.slider;
  QObject::connect(slider, &QSlider::valueChanged, spin, [spin](const int value) {
    spin->setValue(value / 100.0);
  });
  QObject::connect(
    spin,
    QOverload<double>::of(&QDoubleSpinBox::valueChanged),
    slider,
    [slider](const double value) { slider->setValue(int(std::lround(value * 100.0))); });
  auto* layout = new QHBoxLayout{};
  layout->setContentsMargins(0, 0, 0, 0);
  layout->addWidget(result.slider, 1);
  layout->addWidget(result.spin);
  result.widget->setLayout(layout);
  return result;
}

QSpinBox* makeSpin(const int lo, const int hi)
{
  auto* box = new QSpinBox{};
  box->setRange(lo, hi);
  return box;
}

bool isLandform(const Kind kind)
{
  return kind != Kind::Flat && kind != Kind::Noise;
}

// fix round 2: the last OK'd settings, for the rest of the editor session (the rectangle
// still comes from the selection)
std::optional<mdl::TerrainGeneratorSettings>& lastSettings()
{
  static auto settings = std::optional<mdl::TerrainGeneratorSettings>{};
  return settings;
}

// fix round 2: the first open's ground and cliff when the game has them (the game's base,
// materials/textures_polyhaven_terrain.mtr); else the settings' common/caulk, which is
// invisible in game
constexpr auto DefaultGround = "polyhaven/terrain/rock/coast_sand_05";
constexpr auto DefaultCliff = "polyhaven/terrain/rock/rocky_trail";

class GeneratorDialog
{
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
    uint64_t serial = 0;
  };

  mdl::Map& m_map;
  QDialog m_dialog;
  std::shared_ptr<const std::unordered_map<uint32_t, uint16_t>> m_existing;
  std::shared_ptr<const mdl::TerrainBorderTops> m_borders; // fix round 1 (F4): the seam's
  mdl::TerrainGeneratorSettings m_settings;
  uint64_t m_serial = 0;          // of the settings the widgets hold
  std::vector<Job> m_jobs;        // the newest last; older ones are cancelled
  std::optional<Result> m_result; // the finished generation of m_resultSerial
  uint64_t m_resultSerial = 0;
  bool m_filling = false;
  QTimer m_debounce;
  QTimer m_poll;

  QComboBox* m_kind = nullptr;
  QSpinBox* m_rect[4] = {};
  QComboBox* m_step = nullptr;
  QLabel* m_stepNote = nullptr;
  QSpinBox* m_originZ = nullptr;
  QSpinBox* m_base = nullptr;
  QSpinBox* m_seed = nullptr;
  QLineEdit* m_material = nullptr;
  QLineEdit* m_cliff = nullptr;
  QGroupBox* m_oldGroup = nullptr;
  QSpinBox* m_height = nullptr;
  QSpinBox* m_amplitude = nullptr;
  QSpinBox* m_wavelength = nullptr;
  QDoubleSpinBox* m_roughness = nullptr;
  QGroupBox* m_fieldGroup = nullptr;
  QSpinBox* m_floor = nullptr;
  IntSlider m_relief, m_size, m_wind, m_riser;
  UnitSlider m_sharpness, m_erosion, m_detail, m_breaks, m_cover;
  QComboBox* m_finish = nullptr;
  QGroupBox* m_shelfGroup = nullptr;
  QSpinBox* m_levels = nullptr;
  QComboBox* m_riserForm = nullptr;
  QLabel* m_preview = nullptr;
  QLabel* m_readout = nullptr;
  QDialogButtonBox* m_buttons = nullptr;

public:
  GeneratorDialog(QWidget* parent, mdl::Map& map)
    : m_map{map}
    , m_dialog{parent}
    , m_existing{std::make_shared<const std::unordered_map<uint32_t, uint16_t>>(
        mdl::terrainTileSteps(map.worldNode()))}
    , m_borders{std::make_shared<const mdl::TerrainBorderTops>(
        mdl::terrainBorderTops(map.worldNode()))}
  {
    if (lastSettings())
    {
      m_settings = *lastSettings();
    }
    else
    {
      mdl::setTerrainGeneratorPreset(m_settings, Kind::Hills);
      const auto& materials = map.materialManager();
      if (materials.material(DefaultGround) && materials.material(DefaultCliff))
      {
        m_settings.material = DefaultGround;
        m_settings.cliffMaterial = DefaultCliff;
      }
    }
    // the rectangle: the selection's bounds in tiles, else four tiles around the origin
    m_settings.tx0 = -2;
    m_settings.ty0 = -2;
    m_settings.tx1 = 1;
    m_settings.ty1 = 1;
    if (const auto bounds = map.selectionBounds())
    {
      const auto tile = [](const double v) {
        return int16_t(std::clamp(std::floor(v / 1024.0), -127.0, 126.0));
      };
      m_settings.tx0 = tile(bounds->min.x());
      m_settings.ty0 = tile(bounds->min.y());
      m_settings.tx1 = tile(bounds->max.x() - 1.0);
      m_settings.ty1 = tile(bounds->max.y() - 1.0);
    }
    createGui();
    m_debounce.setSingleShot(true);
    QObject::connect(&m_debounce, &QTimer::timeout, &m_dialog, [this]() { start(); });
    QObject::connect(&m_poll, &QTimer::timeout, &m_dialog, [this]() { poll(); });
    fill();
    changed();
  }

  ~GeneratorDialog()
  {
    m_debounce.stop();
    m_poll.stop();
    for (auto& job : m_jobs)
    {
      job.cancel->store(true);
    }
    // each future waits for its job, which stops at the next tile
  }

  GeneratorDialog(const GeneratorDialog&) = delete;
  GeneratorDialog& operator=(const GeneratorDialog&) = delete;

  void run() { m_dialog.exec(); }

private:
  void createGui()
  {
    m_dialog.setWindowTitle(QObject::tr("Generate Terrain"));
    m_kind = new QComboBox{};
    m_kind->addItem(QObject::tr("Flat"), int(Kind::Flat));
    m_kind->addItem(QObject::tr("Noise (Voronoi)"), int(Kind::Noise));
    m_kind->addItem(QObject::tr("Plains"), int(Kind::Plains));
    m_kind->addItem(QObject::tr("Hills"), int(Kind::Hills));
    m_kind->addItem(QObject::tr("Dunes"), int(Kind::Dunes));
    m_kind->addItem(QObject::tr("Ridges"), int(Kind::Ridges));
    m_kind->addItem(QObject::tr("Mesa"), int(Kind::Mesa));
    m_kind->addItem(QObject::tr("Terraces"), int(Kind::Terraces));
    for (auto& box : m_rect)
    {
      box = makeSpin(-127, 126);
    }
    m_step = new QComboBox{};
    m_step->addItem("128", 128);
    m_step->addItem("256", 256);
    m_stepNote = new QLabel{};
    m_stepNote->setWordWrap(true);
    m_originZ = makeSpin(-32768, 32768);
    m_base = makeSpin(-16384, 16384);
    m_seed = makeSpin(0, 1 << 30);
    m_material = new QLineEdit{};
    m_cliff = new QLineEdit{};
    m_cliff->setPlaceholderText(QObject::tr("the material"));
    m_cliff->setToolTip(QObject::tr(
      "Wall sides and caps too steep to walk on (LF2); empty = the material"));

    m_height = makeSpin(4, 16384);
    m_amplitude = makeSpin(0, 16384);
    m_wavelength = makeSpin(512, 65536);
    m_roughness = new QDoubleSpinBox{};
    m_roughness->setRange(0.0, 1.0);
    m_roughness->setSingleStep(0.05);

    m_floor = makeSpin(-16384, 16384);
    m_floor->setToolTip(QObject::tr("The top where the landform is lowest"));
    m_relief = makeIntSlider(0, 4096, 16);
    m_relief.widget->setToolTip(
      QObject::tr("The landform's full height above the floor"));
    m_size = makeIntSlider(512, 16384, 128);
    m_size.widget->setToolTip(
      QObject::tr("The base wavelength (dunes: the crest spacing); at least 4 lattice "
                  "steps, dunes 8"));
    m_sharpness = makeUnitSlider();
    m_sharpness.widget->setToolTip(QObject::tr("0 rolling hills, 1 ridged crests"));
    m_erosion = makeUnitSlider();
    m_erosion.widget->setToolTip(QObject::tr(
      "Damps each finer octave by the slope below it: sharp crests, smooth valleys"));
    m_detail = makeUnitSlider();
    m_detail.widget->setToolTip(QObject::tr("The weight of each finer octave"));
    m_wind = makeIntSlider(0, 359, 1);
    m_wind.widget->setToolTip(
      QObject::tr("The direction the wind blows toward, in degrees (0 = +X, 90 = +Y)"));
    m_finish = new QComboBox{};
    m_finish->addItem(
      QObject::tr("Fine (Z quantum 8)"), int(mdl::TerrainGeneratorDetail::Fine));
    m_finish->addItem(
      QObject::tr("Medium (Z quantum 16)"), int(mdl::TerrainGeneratorDetail::Medium));
    m_finish->addItem(
      QObject::tr("Coarse (facet 256 on 16)"), int(mdl::TerrainGeneratorDetail::Coarse));
    m_finish->setToolTip(
      QObject::tr("Every top on a multiple of the quantum; coarse reads the landform "
                  "every 256 units, "
                  "on 16, and lays planes between (fewer planes and AAS areas); at step "
                  "256 coarse is "
                  "medium"));

    m_levels = makeSpin(1, 16);
    m_riser = makeIntSlider(16, 1024, 16);
    m_riserForm = new QComboBox{};
    m_riserForm->addItem(QObject::tr("Walls"));
    m_riserForm->addItem(QObject::tr("Ramps"));
    m_riserForm->setToolTip(
      QObject::tr("A wall blocks walkers: a level is reached only through a break, a "
                  "ramp or a stair"));
    m_breaks = makeUnitSlider();
    m_breaks.widget->setToolTip(
      QObject::tr("Where a second noise opens a wall into a ramp"));
    m_cover = makeUnitSlider();
    m_cover.widget->setToolTip(QObject::tr("About the plateaus' share of the ground"));

    m_preview = new QLabel{};
    m_preview->setFixedSize(PreviewSide, PreviewSide);
    m_readout = new QLabel{};
    m_readout->setWordWrap(true);
    m_readout->setMinimumWidth(PreviewSide);
    m_readout->setTextFormat(Qt::RichText);
    m_buttons = new QDialogButtonBox{QDialogButtonBox::Ok | QDialogButtonBox::Cancel};

    auto* general = new QFormLayout{};
    auto* rect = new QHBoxLayout{};
    for (auto* box : m_rect)
    {
      rect->addWidget(box);
    }
    general->addRow(QObject::tr("Kind"), m_kind);
    general->addRow(QObject::tr("Tiles (x0 y0 x1 y1)"), rect);
    general->addRow(QObject::tr("Step"), m_step);
    general->addRow({}, m_stepNote);
    general->addRow(QObject::tr("Origin z"), m_originZ);
    general->addRow(QObject::tr("Base"), m_base);
    general->addRow(QObject::tr("Seed"), m_seed);
    general->addRow(QObject::tr("Material"), m_material);
    general->addRow(QObject::tr("Cliff material"), m_cliff);

    m_oldGroup = new QGroupBox{QObject::tr("Flat and noise")};
    auto* old = new QFormLayout{};
    old->addRow(QObject::tr("Top"), m_height);
    old->addRow(QObject::tr("Amplitude"), m_amplitude);
    old->addRow(QObject::tr("Wavelength"), m_wavelength);
    old->addRow(QObject::tr("Roughness"), m_roughness);
    m_oldGroup->setLayout(old);

    m_fieldGroup = new QGroupBox{QObject::tr("Landform")};
    auto* field = new QFormLayout{};
    field->addRow(QObject::tr("Floor"), m_floor);
    field->addRow(QObject::tr("Height"), m_relief.widget);
    field->addRow(QObject::tr("Size"), m_size.widget);
    field->addRow(QObject::tr("Sharpness"), m_sharpness.widget);
    field->addRow(QObject::tr("Erosion"), m_erosion.widget);
    field->addRow(QObject::tr("Roughness"), m_detail.widget);
    field->addRow(QObject::tr("Wind"), m_wind.widget);
    field->addRow(QObject::tr("Detail"), m_finish);
    m_fieldGroup->setLayout(field);

    m_shelfGroup = new QGroupBox{QObject::tr("Shelves")};
    auto* shelf = new QFormLayout{};
    shelf->addRow(QObject::tr("Levels"), m_levels);
    shelf->addRow(QObject::tr("Riser height"), m_riser.widget);
    shelf->addRow(QObject::tr("Riser"), m_riserForm);
    shelf->addRow(QObject::tr("Breaks"), m_breaks.widget);
    shelf->addRow(QObject::tr("Cover"), m_cover.widget);
    m_shelfGroup->setLayout(shelf);

    auto* left = new QVBoxLayout{};
    left->addLayout(general);
    left->addWidget(m_oldGroup);
    left->addWidget(m_fieldGroup);
    left->addWidget(m_shelfGroup);
    left->addStretch(1);
    auto* right = new QVBoxLayout{};
    right->addWidget(m_preview);
    right->addWidget(m_readout);
    right->addStretch(1);
    right->addWidget(m_buttons);
    auto* layout = new QHBoxLayout{};
    layout->addLayout(left, 1);
    layout->addLayout(right);
    m_dialog.setLayout(layout);

    const auto onChange = [this]() { changed(); };
    QObject::connect(
      m_kind,
      QOverload<int>::of(&QComboBox::currentIndexChanged),
      &m_dialog,
      [this](int) { preset(); });
    for (auto* box :
         {m_rect[0],
          m_rect[1],
          m_rect[2],
          m_rect[3],
          m_originZ,
          m_base,
          m_seed,
          m_height,
          m_amplitude,
          m_wavelength,
          m_floor,
          m_levels,
          m_relief.spin,
          m_size.spin,
          m_wind.spin,
          m_riser.spin})
    {
      QObject::connect(
        box, QOverload<int>::of(&QSpinBox::valueChanged), &m_dialog, onChange);
    }
    for (auto* box :
         {m_roughness,
          m_sharpness.spin,
          m_erosion.spin,
          m_detail.spin,
          m_breaks.spin,
          m_cover.spin})
    {
      QObject::connect(
        box, QOverload<double>::of(&QDoubleSpinBox::valueChanged), &m_dialog, onChange);
    }
    for (auto* box : {m_step, m_finish, m_riserForm})
    {
      QObject::connect(
        box, QOverload<int>::of(&QComboBox::currentIndexChanged), &m_dialog, onChange);
    }
    for (auto* edit : {m_material, m_cliff})
    {
      QObject::connect(edit, &QLineEdit::editingFinished, &m_dialog, onChange);
    }
    QObject::connect(m_buttons, &QDialogButtonBox::accepted, &m_dialog, [this]() {
      if (commit())
      {
        m_dialog.accept();
      }
    });
    QObject::connect(m_buttons, &QDialogButtonBox::rejected, &m_dialog, &QDialog::reject);
  }

  // the settings into the widgets
  void fill()
  {
    m_filling = true;
    const auto& s = m_settings;
    m_kind->setCurrentIndex(m_kind->findData(int(s.kind)));
    m_rect[0]->setValue(s.tx0);
    m_rect[1]->setValue(s.ty0);
    m_rect[2]->setValue(s.tx1);
    m_rect[3]->setValue(s.ty1);
    m_step->setCurrentIndex(m_step->findData(int(s.step)));
    m_originZ->setValue(s.originZ);
    m_base->setValue(s.base);
    m_seed->setValue(s.seed);
    m_material->setText(QString::fromStdString(s.material));
    m_cliff->setText(QString::fromStdString(s.cliffMaterial));
    m_height->setValue(s.height);
    m_amplitude->setValue(s.amplitude);
    // LF1 item 5: the kernel reads cycles a 1024-unit tile, so the wavelength is 1024 /
    // frequency
    m_wavelength->setValue(int(std::lround(1024.0 / s.frequency)));
    m_roughness->setValue(s.roughness);
    m_floor->setValue(s.floor);
    m_relief.spin->setValue(s.relief);
    m_size.spin->setValue(s.size);
    m_sharpness.spin->setValue(s.sharpness);
    m_erosion.spin->setValue(s.erosion);
    m_detail.spin->setValue(s.detail);
    m_wind.spin->setValue(s.wind);
    m_finish->setCurrentIndex(m_finish->findData(int(s.finish)));
    m_levels->setValue(s.levels);
    m_riser.spin->setValue(s.riser);
    m_riserForm->setCurrentIndex(s.ramp ? 1 : 0);
    m_breaks.spin->setValue(s.breaks);
    m_cover.spin->setValue(s.cover);
    m_filling = false;
  }

  // the widgets into the settings
  void read()
  {
    auto& s = m_settings;
    s.kind = Kind(m_kind->currentData().toInt());
    s.tx0 = int16_t(std::min(m_rect[0]->value(), m_rect[2]->value()));
    s.tx1 = int16_t(std::max(m_rect[0]->value(), m_rect[2]->value()));
    s.ty0 = int16_t(std::min(m_rect[1]->value(), m_rect[3]->value()));
    s.ty1 = int16_t(std::max(m_rect[1]->value(), m_rect[3]->value()));
    s.step = uint16_t(m_step->currentData().toInt());
    s.originZ = m_originZ->value();
    s.base = m_base->value();
    s.seed = m_seed->value();
    s.material = m_material->text().trimmed().toStdString();
    s.cliffMaterial = m_cliff->text().trimmed().toStdString();
    s.height = m_height->value();
    s.amplitude = m_amplitude->value();
    s.frequency = 1024.0 / double(m_wavelength->value());
    s.roughness = m_roughness->value();
    s.floor = m_floor->value();
    s.relief = m_relief.spin->value();
    s.size = m_size.spin->value();
    s.sharpness = m_sharpness.spin->value();
    s.erosion = m_erosion.spin->value();
    s.detail = m_detail.spin->value();
    s.wind = m_wind.spin->value();
    s.finish = mdl::TerrainGeneratorDetail(m_finish->currentData().toInt());
    s.levels = m_levels->value();
    s.riser = m_riser.spin->value();
    s.ramp = m_riserForm->currentIndex() == 1;
    s.breaks = m_breaks.spin->value();
    s.cover = m_cover.spin->value();
  }

  // the step of the tiles that the rectangle's new tiles would share an edge with: 0
  // none, -1 two steps (DIAG_STEP, LF1 item 4)
  int touchedStep() const
  {
    const auto& s = m_settings;
    auto found = 0;
    const auto note = [&](const int tx, const int ty) {
      if (tx < INT16_MIN || tx > INT16_MAX || ty < INT16_MIN || ty > INT16_MAX)
      {
        return;
      }
      const auto it =
        m_existing->find(mdl::Terrain::makeTileId(int16_t(tx), int16_t(ty)));
      if (it != m_existing->end())
      {
        found = found == 0 || found == int(it->second) ? int(it->second) : -1;
      }
    };
    const auto count = size_t(s.tx1 - s.tx0 + 1) * size_t(s.ty1 - s.ty0 + 1);
    if (count > mdl::TerrainGeneratorMaxTiles)
    {
      return 0;
    }
    for (auto ty = int(s.ty0); ty <= s.ty1; ++ty)
    {
      for (auto tx = int(s.tx0); tx <= s.tx1; ++tx)
      {
        if (m_existing->contains(mdl::Terrain::makeTileId(int16_t(tx), int16_t(ty))))
        {
          continue;
        }
        note(tx + 1, ty);
        note(tx - 1, ty);
        note(tx, ty + 1);
        note(tx, ty - 1);
      }
    }
    return found;
  }

  // what the kind uses, the step that the touched terrain dictates (README 3.2, 3.4
  // ruling 2)
  void update()
  {
    m_filling = true;
    const auto kind = m_settings.kind;
    const auto landform = isLandform(kind);
    m_oldGroup->setEnabled(!landform);
    m_amplitude->setEnabled(kind == Kind::Noise);
    m_wavelength->setEnabled(kind == Kind::Noise);
    m_roughness->setEnabled(kind == Kind::Noise);
    m_fieldGroup->setEnabled(landform);
    const auto dunes = kind == Kind::Dunes;
    m_relief.widget->setEnabled(kind != Kind::Terraces);
    m_sharpness.widget->setEnabled(!dunes);
    m_erosion.widget->setEnabled(!dunes);
    m_detail.widget->setEnabled(!dunes);
    m_wind.widget->setEnabled(dunes);
    m_shelfGroup->setEnabled(kind == Kind::Mesa || kind == Kind::Terraces);
    m_breaks.widget->setEnabled(!m_settings.ramp);
    m_cover.widget->setEnabled(kind == Kind::Mesa);
    m_cliff->setEnabled(landform);

    const auto touched = touchedStep();
    m_step->setEnabled(touched <= 0);
    if (touched > 0)
    {
      m_step->setCurrentIndex(m_step->findData(touched));
      m_settings.step = uint16_t(touched);
      m_stepNote->setText(
        QObject::tr("Step %1: the step of the terrain the rectangle touches")
          .arg(touched));
    }
    else if (touched < 0)
    {
      m_stepNote->setText(QObject::tr("The rectangle touches tiles of both steps"));
    }
    else
    {
      m_stepNote->setText(
        kind == Kind::Ridges && m_settings.step == 256
          ? QObject::tr("Step 256: the rectangle touches no terrain")
          : QString{});
    }
    m_stepNote->setVisible(!m_stepNote->text().isEmpty());
    // LF1: the noise's shortest wavelength is 4 lattice steps (dunes 8)
    const auto minSize = mdl::terrainGeneratorMinSize(m_settings);
    m_size.slider->setMinimum(minSize);
    m_size.spin->setMinimum(minSize);
    m_settings.size = m_size.spin->value();
    m_wavelength->setMinimum(4 * m_settings.step);
    m_settings.frequency = 1024.0 / double(m_wavelength->value());
    m_filling = false;
  }

  // a kind: a landform's preset sliders; ridges on step 256 when they touch no terrain,
  // every other landform on step 128 (README 3.4 ruling 2)
  void preset()
  {
    if (m_filling)
    {
      return;
    }
    // fix round 2: setTerrainGeneratorPreset reads the kind being left from the settings
    const auto left = m_settings.kind;
    read();
    const auto kind = m_settings.kind;
    const auto touched = touchedStep();
    if (touched > 0)
    {
      m_settings.step = uint16_t(touched);
    }
    else if (isLandform(kind))
    {
      m_settings.step = kind == Kind::Ridges ? 256 : 128;
    }
    m_settings.kind = left;
    mdl::setTerrainGeneratorPreset(m_settings, kind);
    fill();
    changed();
  }

  void changed()
  {
    if (m_filling)
    {
      return;
    }
    read();
    update();
    ++m_serial;
    m_result.reset();
    // OK adds what the preview shows: off until this serial's result is in (show())
    m_buttons->button(QDialogButtonBox::Ok)->setEnabled(false);
    m_readout->setText(QObject::tr("Computing..."));
    m_debounce.start(150);
  }

  void start()
  {
    for (auto& job : m_jobs)
    {
      job.cancel->store(true);
    }
    auto cancel = std::make_shared<std::atomic<bool>>(false);
    auto future = std::async(
      std::launch::async,
      [existing = m_existing, borders = m_borders, settings = m_settings, cancel]() {
        auto generation =
          mdl::generateTerrain(*existing, settings, cancel.get(), borders.get());
        auto image = generation.refusal.empty() && !generation.cancelled
                       ? previewImage(generation)
                       : QImage{};
        return Result{std::move(generation), std::move(image)};
      });
    m_jobs.push_back(Job{std::move(cancel), std::move(future), m_serial});
    m_poll.start(40);
  }

  void poll()
  {
    for (auto it = m_jobs.begin(); it != m_jobs.end();)
    {
      if (it->future.wait_for(std::chrono::seconds{0}) != std::future_status::ready)
      {
        ++it;
        continue;
      }
      auto result = it->future.get();
      const auto serial = it->serial;
      it = m_jobs.erase(it);
      if (serial == m_serial && !result.generation.cancelled)
      {
        show(result);
        m_result = std::move(result);
        m_resultSerial = serial;
      }
    }
    if (m_jobs.empty())
    {
      m_poll.stop();
    }
  }

  // LF1 item 6, LF2 item 4: the readout
  void show(const Result& result)
  {
    const auto& g = result.generation;
    m_buttons->button(QDialogButtonBox::Ok)->setEnabled(g.refusal.empty());
    if (!g.refusal.empty())
    {
      m_readout->setText(QString{"<span style=\"color:#d04040\">%1</span>"}.arg(
        QString::fromStdString(g.refusal).toHtmlEscaped()));
      m_preview->setPixmap(QPixmap{});
      return;
    }
    auto text = fmt::format(
      "{} tiles to add{}<br>{} unique planes (these tiles alone)<br>tops z {} .. {}",
      g.tiles.size(),
      g.skipped ? fmt::format(" ({} positions hold a tile)", g.skipped) : std::string{},
      g.planes,
      g.zmin,
      g.zmax);
    if (!g.islands.empty())
    {
      auto floor = uint64_t(0);
      for (const auto caps : g.islands)
      {
        floor += caps;
      }
      text += fmt::format(
        "<br>walk islands {}: the largest holds {} % of the walkable floor",
        g.islands.size(),
        floor ? (200 * uint64_t(g.islands.front()) + floor) / (2 * floor) : 0);
      if (g.islands.size() > 1)
      {
        text += fmt::format(
          "<br><span style=\"color:#d08030\">{} {} no way in for walkers (more breaks, "
          "or "
          "ramps)</span>",
          g.islands.size() - 1,
          g.islands.size() == 2 ? "level part has" : "level parts have");
      }
    }
    // fix round 1 (F4): the seam against the existing terrain (a new landform beside another
    // is a cliff along their border until a way across is made)
    if (g.seamSteps > 0)
    {
      text += fmt::format(
        "<br><span style=\"color:#d08030\">border with existing terrain: {} of {} shared "
        "vertices step over {} u (worst {}): walkers cannot cross there</span>",
        g.seamSteps,
        g.seamVertices,
        terrainedit::PATH_STEP_HEIGHT,
        g.seamWorst);
    }
    else if (g.seamVertices > 0)
    {
      text += fmt::format(
        "<br>border with existing terrain: {} shared vertices, none steps over {} u",
        g.seamVertices,
        terrainedit::PATH_STEP_HEIGHT);
    }
    m_readout->setText(QString::fromStdString(text));
    m_preview->setPixmap(QPixmap::fromImage(result.image));
  }

  // OK adds what the preview shows: the finished generation of these settings (OK is off
  // until it is in, so the UI thread never waits for a job or generates)
  bool commit()
  {
    if (!m_result || m_resultSerial != m_serial)
    {
      return false;
    }
    auto result = std::move(m_result);
    m_result.reset();
    if (!result->generation.refusal.empty())
    {
      show(*result);
      return false;
    }
    mdl::addGeneratedTerrain(m_map, std::move(result->generation));
    lastSettings() = m_settings; // fix round 2: the next open starts from these
    return true;
  }
};

} // namespace

void showTerrainGeneratorDialog(QWidget* parent, mdl::Map& map)
{
  auto dialog = GeneratorDialog{parent, map};
  dialog.run();
}

} // namespace tb::ui
