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
#include <QPushButton>
#include <QSpinBox>

#include "mdl/Map.h"
#include "mdl/Map_Terrain.h"
#include "mdl/Selection.h"
#include "ui/SliderWithLabel.h"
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
  m_notifierConnection +=
    m_tool.pathDidChangeNotifier.connect(this, &TerrainSculptToolPage::pathDidChange);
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
  m_mode->addItem(tr("Path"), int(TerrainSculptTool::Mode::Path));
  m_mode->setToolTip(
    tr("Ctrl lowers, Alt smooths, Ctrl+Alt paints, Shift+Alt fits for one "
       "drag; Shift on release skips AutoFit. Path: click points on the "
       "terrain, Enter applies"));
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
  m_material->setPlaceholderText(tr("material (paint, add, ramp)"));
  m_material->setText(QString::fromStdString(m_tool.material()));

  connect(m_mode, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
    m_tool.setMode(TerrainSculptTool::Mode(m_mode->currentData().toInt()));
    showModeControls();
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
  // LF3: the dab's controls in a box of their own, hidden in the path mode
  auto* sculpt = new QHBoxLayout{};
  sculpt->setContentsMargins(0, 0, 0, 0);
  sculpt->setSpacing(0);
  const auto add = [&](QHBoxLayout* row, const QString& label, QWidget* widget) {
    if (!label.isEmpty())
    {
      row->addWidget(new QLabel{label}, 0, Qt::AlignVCenter);
      row->addSpacing(LayoutConstants::NarrowHMargin);
    }
    row->addWidget(widget, 0, Qt::AlignVCenter);
    row->addSpacing(LayoutConstants::WideHMargin);
  };
  add(layout, tr("Terrain"), m_mode);
  add(sculpt, tr("Radius"), m_radius);
  add(sculpt, tr("Amount"), m_amount);
  add(sculpt, tr("Falloff"), m_falloff);
  add(sculpt, tr("Stamp"), m_stampHeight);
  add(sculpt, {}, m_stampBox);
  m_sculptControls = new QWidget{};
  m_sculptControls->setLayout(sculpt);
  layout->addWidget(m_sculptControls, 0, Qt::AlignVCenter);
  createPathControls();
  layout->addWidget(m_pathControls, 0, Qt::AlignVCenter);
  add(layout, tr("Material"), m_material);
  layout->addStretch(1);
  setLayout(layout);
  showModeControls();
}

void TerrainSculptToolPage::createPathControls()
{
  m_pathPreset = new QComboBox{};
  m_pathPreset->addItem(tr("Canyon"), int(terrainedit::PATH_CANYON));
  m_pathPreset->addItem(tr("Tunnel"), int(terrainedit::PATH_TUNNEL));
  m_pathPreset->addItem(tr("Cave"), int(terrainedit::PATH_CAVE));
  m_pathPreset->addItem(tr("Ramp"), int(terrainedit::PATH_RAMP));
  m_pathPreset->setToolTip(
    tr("Click points on the terrain (Shift+click inserts, drag moves); Enter applies, "
       "Backspace removes the last point, Esc clears"));
  const auto slider = [](const int minimum, const int maximum, const QString& tip) {
    auto* widget = new SliderWithLabel{minimum, maximum};
    widget->setFixedWidth(150);
    widget->setToolTip(tip);
    return widget;
  };
  // the ranges are the core's (TerrainPath.h, fix round 1 F3): one source for the bar and ClampPathSettings
  m_pathWidth = slider(
    terrainedit::PATH_WIDTH_MIN,
    terrainedit::PATH_WIDTH_MAX,
    tr("Half width of a canyon or a ramp, radius of a tunnel or a cave"));
  m_pathDepth = slider(
    0,
    terrainedit::PATH_DEPTH_MAX,
    tr("The floor below the clicked surface at the inner points; the ends stay on it"));
  m_pathRoof = slider(
    terrainedit::PATH_ROOF_MIN,
    terrainedit::PATH_ROOF_MAX,
    tr("Floor to ceiling on the axis"));
  m_pathTalus = slider(
    0,
    terrainedit::PATH_TALUS_MAX,
    tr("0: vertical walls; else the run of a slope beside the cut"));
  m_pathWander = slider(
    0, terrainedit::PATH_WANDER_MAX, tr("How far the axis meanders between two points"));
  m_pathMinRoof = slider(
    terrainedit::PATH_MINROOF_MIN,
    terrainedit::PATH_MINROOF_MAX,
    tr("Where less rock than this would stay over the cut, it opens to the sky"));
  m_pathVary = slider(
    0, terrainedit::PATH_VARY_MAX, tr("The cave's radius varies by up to this percent"));
  m_pathArch = new QCheckBox{tr("Arch")};
  m_pathArch->setToolTip(tr("An arched ceiling, else flat"));
  m_pathEnds = new QCheckBox{tr("Ends rise")};
  m_pathEnds->setToolTip(tr("The ends' floor meets the ground: a way in for the AI"));
  m_pathLevel = new QCheckBox{tr("Level floor")};
  m_pathLevel->setToolTip(
    tr("The floor runs straight between the first and the last point cut to depth (a "
       "river valley never runs uphill); the ends rise as set"));
  auto* apply = new QPushButton{tr("Apply")};
  apply->setToolTip(tr("Apply the path as one undo step (Enter)"));
  auto* clear = new QPushButton{tr("Clear")};
  clear->setToolTip(tr("Remove every point (Esc)"));

  connect(
    m_pathPreset, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
      if (!m_updatingPath)
      {
        m_tool.setPathPreset(uint8_t(m_pathPreset->currentData().toInt()));
      }
    });
  for (auto* widget :
       {m_pathWidth,
        m_pathDepth,
        m_pathRoof,
        m_pathTalus,
        m_pathWander,
        m_pathMinRoof,
        m_pathVary})
  {
    connect(widget, &SliderWithLabel::valueChanged, this, [this](int) {
      pathControlChanged();
    });
  }
  connect(m_pathArch, &QCheckBox::toggled, this, [this](bool) { pathControlChanged(); });
  connect(m_pathEnds, &QCheckBox::toggled, this, [this](bool) { pathControlChanged(); });
  connect(m_pathLevel, &QCheckBox::toggled, this, [this](bool) { pathControlChanged(); });
  connect(apply, &QPushButton::clicked, this, [this]() { m_tool.applyPath(); });
  connect(clear, &QPushButton::clicked, this, [this]() { m_tool.clearPath(); });

  auto* row = new QHBoxLayout{};
  row->setContentsMargins(0, 0, 0, 0);
  row->setSpacing(0);
  // a label and its control in a box, so a preset can hide what it does not use
  const auto box = [&](const QString& label, QWidget* widget) {
    auto* boxLayout = new QHBoxLayout{};
    boxLayout->setContentsMargins(0, 0, 0, 0);
    boxLayout->setSpacing(0);
    if (!label.isEmpty())
    {
      boxLayout->addWidget(new QLabel{label}, 0, Qt::AlignVCenter);
      boxLayout->addSpacing(LayoutConstants::NarrowHMargin);
    }
    boxLayout->addWidget(widget, 0, Qt::AlignVCenter);
    boxLayout->addSpacing(LayoutConstants::WideHMargin);
    auto* container = new QWidget{};
    container->setLayout(boxLayout);
    row->addWidget(container, 0, Qt::AlignVCenter);
    return container;
  };
  box(tr("Path"), m_pathPreset);
  box(tr("Width"), m_pathWidth);
  m_pathDepthBox = box(tr("Depth"), m_pathDepth);
  box({}, m_pathLevel);
  m_pathRoofBox = box(tr("Roof"), m_pathRoof);
  box(tr("Talus"), m_pathTalus);
  box(tr("Wander"), m_pathWander);
  m_pathMinRoofBox = box(tr("Min roof"), m_pathMinRoof);
  m_pathVaryBox = box(tr("Vary"), m_pathVary);
  box({}, m_pathArch);
  box({}, m_pathEnds);
  box({}, apply);
  box({}, clear);
  m_pathNote = new QLabel{};
  box({}, m_pathNote);
  m_pathControls = new QWidget{};
  m_pathControls->setLayout(row);
  pathDidChange();
}

void TerrainSculptToolPage::showModeControls()
{
  const auto path = m_tool.mode() == TerrainSculptTool::Mode::Path;
  m_sculptControls->setVisible(!path);
  m_pathControls->setVisible(path);
  m_tool.refreshViews();
}

void TerrainSculptToolPage::pathDidChange()
{
  // the tool's preset and sliders into the controls (after a preset switch or an undo
  // that brought a path back)
  const auto& settings = m_tool.pathSettings();
  m_updatingPath = true;
  m_pathPreset->setCurrentIndex(m_pathPreset->findData(int(settings.preset)));
  m_pathWidth->setValue(settings.width);
  m_pathDepth->setValue(settings.depth);
  m_pathLevel->setChecked(settings.levelFloor);
  m_pathLevel->setVisible(settings.preset == terrainedit::PATH_CANYON);
  m_pathRoof->setValue(settings.roof);
  m_pathTalus->setValue(settings.talus);
  m_pathWander->setValue(settings.wander);
  m_pathMinRoof->setValue(settings.minRoof);
  m_pathVary->setValue(settings.vary);
  m_pathArch->setChecked(settings.arch);
  m_pathEnds->setChecked(settings.risenEnds);
  const auto roofed = settings.preset == terrainedit::PATH_TUNNEL
                      || settings.preset == terrainedit::PATH_CAVE;
  m_pathDepthBox->setVisible(settings.preset != terrainedit::PATH_RAMP);
  m_pathRoofBox->setVisible(roofed);
  m_pathMinRoofBox->setVisible(roofed);
  m_pathVaryBox->setVisible(settings.preset == terrainedit::PATH_CAVE);
  m_pathArch->setVisible(roofed);
  m_pathEnds->setVisible(settings.preset == terrainedit::PATH_CANYON);
  m_updatingPath = false;
  // fix round 2: why Depth changes nothing (a canyon of two risen ends)
  const auto* note = terrainedit::PathDepthNote(settings, m_tool.pathPoints().size());
  m_pathNote->setText(
    note ? QString{"<span style=\"color:#d08030\">Depth unused: %1</span>"}.arg(
             QString::fromUtf8(note).toHtmlEscaped())
         : QString{});
  m_pathNote->setVisible(note != nullptr);
}

void TerrainSculptToolPage::pathControlChanged()
{
  if (m_updatingPath)
  {
    return;
  }
  auto settings = m_tool.pathSettings();
  settings.width = m_pathWidth->value();
  settings.depth = m_pathDepth->value();
  settings.roof = m_pathRoof->value();
  settings.talus = m_pathTalus->value();
  settings.wander = m_pathWander->value();
  settings.minRoof = m_pathMinRoof->value();
  settings.vary = m_pathVary->value();
  settings.arch = m_pathArch->isChecked();
  settings.risenEnds = m_pathEnds->isChecked();
  settings.levelFloor = m_pathLevel->isChecked();
  m_tool.setPathSettings(settings);
}

} // namespace tb::ui
