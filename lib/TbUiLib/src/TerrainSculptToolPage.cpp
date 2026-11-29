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

#include "ui/TerrainSculptToolPage.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QSpinBox>

#include "mdl/Map.h"
#include "mdl/Map_Terrain.h"
#include "mdl/Selection.h"
#include "ui/TerrainSculptTool.h"
#include "ui/ViewConstants.h"

#include <cmath>

namespace tb::ui
{

TerrainSculptToolPage::TerrainSculptToolPage(TerrainSculptTool& tool, QWidget* parent)
  : QWidget{parent}
  , m_tool{tool}
{
  createGui();
}

void TerrainSculptToolPage::createGui()
{
  m_mode = new QComboBox{};
  m_mode->addItem(tr("Raise"), int(TerrainSculptTool::Mode::Raise));
  m_mode->addItem(tr("Lower"), int(TerrainSculptTool::Mode::Lower));
  m_mode->addItem(tr("Smooth"), int(TerrainSculptTool::Mode::Smooth));
  m_mode->addItem(tr("Paint"), int(TerrainSculptTool::Mode::Paint));
  m_mode->addItem(tr("Fit"), int(TerrainSculptTool::Mode::Fit));
  m_mode->addItem(tr("Add"), int(TerrainSculptTool::Mode::Add));
  m_mode->addItem(tr("Carve"), int(TerrainSculptTool::Mode::Carve));
  m_mode->setToolTip(tr("Ctrl lowers, Alt smooths, Ctrl+Alt paints, Shift+Alt fits for one "
                        "drag; Shift on release skips AutoFit"));
  m_mode->setCurrentIndex(m_mode->findData(int(m_tool.mode())));

  m_radius = new QSpinBox{};
  m_radius->setRange(16, 4096);
  m_radius->setSingleStep(16);
  m_radius->setValue(m_tool.radius());

  m_amount = new QSpinBox{};
  m_amount->setRange(1, 256);
  m_amount->setValue(m_tool.amount());
  m_amount->setToolTip(tr("Units per dab (raise, lower); strength (smooth, paint)"));

  m_falloff = new QComboBox{};
  m_falloff->addItem(tr("Smooth"), 0);
  m_falloff->addItem(tr("Flat"), 1);
  m_falloff->addItem(tr("Linear"), 2);
  m_falloff->setCurrentIndex(int(m_tool.falloff()));

  m_stampHeight = new QSpinBox{};
  m_stampHeight->setRange(4, 4096);
  m_stampHeight->setSingleStep(8);
  m_stampHeight->setValue(m_tool.stampHeight());
  m_stampHeight->setToolTip(tr("Half height of the add and carve stamps"));

  m_stampBox = new QCheckBox{tr("Box")};
  m_stampBox->setChecked(m_tool.stampBox());
  m_stampBox->setToolTip(tr("Stamp a box instead of an ellipsoid"));

  m_material = new QLineEdit{};
  m_material->setPlaceholderText(tr("material (paint, add)"));
  m_material->setText(QString::fromStdString(m_tool.material()));

  connect(m_mode, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
    m_tool.setMode(TerrainSculptTool::Mode(m_mode->currentData().toInt()));
  });
  connect(m_radius, QOverload<int>::of(&QSpinBox::valueChanged), this, [this](int v) {
    m_tool.setRadius(v);
  });
  connect(m_amount, QOverload<int>::of(&QSpinBox::valueChanged), this, [this](int v) {
    m_tool.setAmount(v);
  });
  connect(m_falloff, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
    m_tool.setFalloff(uint8_t(m_falloff->currentData().toInt()));
  });
  connect(m_stampHeight, QOverload<int>::of(&QSpinBox::valueChanged), this, [this](int v) {
    m_tool.setStampHeight(v);
  });
  connect(m_stampBox, &QCheckBox::toggled, this, [this](bool b) { m_tool.setStampBox(b); });
  connect(m_material, &QLineEdit::editingFinished, this, [this]() {
    m_tool.setMaterial(m_material->text().trimmed().toStdString());
  });

  auto* layout = new QHBoxLayout{};
  layout->setContentsMargins(0, 0, 0, 0);
  layout->setSpacing(0);
  const auto add = [&](const QString& label, QWidget* widget) {
    if (!label.isEmpty())
    {
      layout->addWidget(new QLabel{label}, 0, Qt::AlignVCenter);
      layout->addSpacing(LayoutConstants::NarrowHMargin);
    }
    layout->addWidget(widget, 0, Qt::AlignVCenter);
    layout->addSpacing(LayoutConstants::WideHMargin);
  };
  add(tr("Terrain"), m_mode);
  add(tr("Radius"), m_radius);
  add(tr("Amount"), m_amount);
  add(tr("Falloff"), m_falloff);
  add(tr("Stamp"), m_stampHeight);
  add({}, m_stampBox);
  add(tr("Material"), m_material);
  layout->addStretch(1);
  setLayout(layout);
}

void showTerrainGeneratorDialog(QWidget* parent, mdl::Map& map)
{
  auto dialog = QDialog{parent};
  dialog.setWindowTitle(QObject::tr("Generate Terrain"));

  // the rectangle: the selection's bounds in tiles, else four tiles around the origin
  auto settings = mdl::TerrainGeneratorSettings{};
  settings.tx0 = -2;
  settings.ty0 = -2;
  settings.tx1 = 1;
  settings.ty1 = 1;
  if (const auto bounds = map.selectionBounds())
  {
    const auto tile = [](const double v) {
      return int16_t(std::clamp(std::floor(v / 1024.0), -127.0, 126.0));
    };
    settings.tx0 = tile(bounds->min.x());
    settings.ty0 = tile(bounds->min.y());
    settings.tx1 = tile(bounds->max.x() - 1.0);
    settings.ty1 = tile(bounds->max.y() - 1.0);
  }

  const auto spin = [](const int lo, const int hi, const int value) {
    auto* box = new QSpinBox{};
    box->setRange(lo, hi);
    box->setValue(value);
    return box;
  };
  auto* tx0 = spin(-127, 126, settings.tx0);
  auto* ty0 = spin(-127, 126, settings.ty0);
  auto* tx1 = spin(-127, 126, settings.tx1);
  auto* ty1 = spin(-127, 126, settings.ty1);
  auto* step = new QComboBox{};
  step->addItem("128", 128);
  step->addItem("256", 256);
  auto* noise = new QCheckBox{QObject::tr("Voronoi noise (else flat)")};
  noise->setChecked(settings.noise);
  auto* originZ = spin(-32768, 32768, settings.originZ);
  auto* base = spin(-16384, 16384, settings.base);
  auto* height = spin(4, 16384, settings.height);
  auto* amplitude = spin(0, 16384, settings.amplitude);
  auto* wavelength = spin(64, 65536, int(std::lround(1.0 / settings.frequency)));
  auto* roughness = new QDoubleSpinBox{};
  roughness->setRange(0.0, 1.0);
  roughness->setSingleStep(0.05);
  roughness->setValue(settings.roughness);
  auto* seed = spin(0, 1 << 30, settings.seed);
  auto* material = new QLineEdit{QString::fromStdString(settings.material)};

  auto* form = new QFormLayout{};
  auto* rect = new QHBoxLayout{};
  for (auto* box : {tx0, ty0, tx1, ty1})
  {
    rect->addWidget(box);
  }
  form->addRow(QObject::tr("Tiles (x0 y0 x1 y1)"), rect);
  form->addRow(QObject::tr("Step"), step);
  form->addRow({}, noise);
  form->addRow(QObject::tr("Origin z"), originZ);
  form->addRow(QObject::tr("Base"), base);
  form->addRow(QObject::tr("Height"), height);
  form->addRow(QObject::tr("Amplitude"), amplitude);
  form->addRow(QObject::tr("Wavelength"), wavelength);
  form->addRow(QObject::tr("Roughness"), roughness);
  form->addRow(QObject::tr("Seed"), seed);
  form->addRow(QObject::tr("Material"), material);
  auto* buttons = new QDialogButtonBox{QDialogButtonBox::Ok | QDialogButtonBox::Cancel};
  QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
  QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
  form->addRow(buttons);
  dialog.setLayout(form);

  if (dialog.exec() != QDialog::Accepted)
  {
    return;
  }
  settings.tx0 = int16_t(std::min(tx0->value(), tx1->value()));
  settings.tx1 = int16_t(std::max(tx0->value(), tx1->value()));
  settings.ty0 = int16_t(std::min(ty0->value(), ty1->value()));
  settings.ty1 = int16_t(std::max(ty0->value(), ty1->value()));
  settings.step = uint16_t(step->currentData().toInt());
  settings.noise = noise->isChecked();
  settings.originZ = originZ->value();
  settings.base = base->value();
  settings.height = height->value();
  settings.amplitude = amplitude->value();
  settings.frequency = 1.0 / double(wavelength->value());
  settings.roughness = roughness->value();
  settings.seed = seed->value();
  settings.material = material->text().trimmed().toStdString();
  mdl::generateTerrainTiles(map, settings);
}

} // namespace tb::ui
