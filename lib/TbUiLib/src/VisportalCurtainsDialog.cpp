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

#include "ui/VisportalCurtainsDialog.h"

#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QRadioButton>
#include <QSpinBox>

#include "mdl/Map.h"
#include "mdl/Map_VisportalCurtains.h"
#include "mdl/Selection.h"

#include "vm/bbox.h"

#include <fmt/format.h>

#include <algorithm>
#include <cmath>
#include <optional>
#include <string>
#include <variant>

namespace tb::ui
{

void showVisportalCurtainsDialog(QWidget* parent, mdl::Map& map)
{
  const auto title = QObject::tr("Create Visportal Curtains");
  auto dialog = QDialog{parent};
  dialog.setWindowTitle(title);

  // The grid's lines: inside the selected brushes, else the whole hull; its curtains run
  // across the hull, wall to wall. Both come from the editor's reading of the map, and the
  // mapper can correct the hull.
  const auto bounds = mdl::findCurtainBounds(map);
  const auto region = mdl::defaultCurtainRegion(map, bounds);
  const auto fromSelection = !map.selection().brushes.empty();
  // the selected brushes' own bounds: cut to the hull as the mapper leaves it
  const auto selected = fromSelection ? map.selectionBounds() : std::nullopt;
  const auto hull = bounds.interior ? bounds.interior : bounds.world;
  const auto polyline = mdl::curtainPolylineFromSelection(map);

  const auto regionText =
    !region          ? std::string{"none: select brushes, or add world brushes"}
    : fromSelection  ? fmt::format(
                        "lines inside the selected brushes, x {} to {}, y {} to {}",
                        std::floor(region->min.x()),
                        std::ceil(region->max.x()),
                        std::floor(region->min.y()),
                        std::ceil(region->max.y()))
    : bounds.interior ? std::string{"lines over the whole hull"}
                      : std::string{"lines over the world brushes (no hull found)"};
  const auto lineText =
    polyline.is_success()
      ? fmt::format(
          "{} points{}",
          polyline.value().points.size(),
          polyline.value().closed ? ", closed" : "")
      : std::visit([](const auto& e) { return e.msg; }, polyline.error());

  auto* gridButton = new QRadioButton{QObject::tr("Grid")};
  auto* lineButton =
    new QRadioButton{QObject::tr("Line through the selected point entities")};
  gridButton->setEnabled(region.has_value());
  lineButton->setEnabled(polyline.is_success());
  const auto lineFirst =
    polyline.is_success() && (polyline.value().linked || !region.has_value());
  (lineFirst ? lineButton : gridButton)->setChecked(true);

  const auto spin = [](const int lo, const int hi, const int value) {
    auto* box = new QSpinBox{};
    box->setRange(lo, hi);
    box->setValue(value);
    return box;
  };
  auto* spacing = spin(int(mdl::CurtainMinSpacing), 65536, 4096);
  spacing->setSingleStep(256);
  auto* originX = spin(-131072, 131072, 0);
  auto* originY = spin(-131072, 131072, 0);
  // The inside of the hull, which the curtains cross (whole units; wider than the world, so
  // that a value past its edge shows as it is, and the model refuses it).
  const auto edge = [&](const double v, const bool up) {
    return int(std::clamp(up ? std::ceil(v) : std::floor(v), -262144.0, 262144.0));
  };
  auto* hullX0 = spin(-262144, 262144, hull ? edge(hull->min.x(), false) : 0);
  auto* hullY0 = spin(-262144, 262144, hull ? edge(hull->min.y(), false) : 0);
  auto* hullX1 = spin(-262144, 262144, hull ? edge(hull->max.x(), true) : 0);
  auto* hullY1 = spin(-262144, 262144, hull ? edge(hull->max.y(), true) : 0);
  const auto hullText =
    bounds.interior ? std::string{"found inside the walls; correct it if it is wrong"}
                    : std::string{"no hull found: the world brushes' bounds; check it"};

  // From 32 units inside the floor to 32 units inside the sky; else the world's bottom and
  // top, for the mapper to check.
  const auto found = bounds.floorTop && bounds.skyBottom;
  const auto bottomZ = found ? *bounds.floorTop - mdl::CurtainOverlap
                       : region ? region->min.z()
                                : 0.0;
  const auto topZ = found ? *bounds.skyBottom + mdl::CurtainOverlap
                    : region ? region->max.z()
                             : 0.0;
  auto* bottom = spin(-262144, 262144, int(std::lround(bottomZ)));
  auto* top = spin(-262144, 262144, int(std::lround(topZ)));
  const auto heightText =
    found ? fmt::format(
              "floor top {} (the lowest flat top under the sky), sky bottom {}: 32 units into "
              "each; raise the bottom if it reaches into rooms below the hull",
              *bounds.floorTop,
              *bounds.skyBottom)
          : std::string{"no floor and sky brushes found: check the heights"};
  // the current material when it can make posts, else caulk
  const auto& current = map.currentMaterialName();
  auto* material = new QLineEdit{QString::fromStdString(
    mdl::curtainPostMaterialProblem(map, current) ? mdl::CurtainFallbackPostMaterial
                                                  : current)};

  // The settings the fields describe.
  const auto settingsNow = [&]() {
    auto settings = mdl::VisportalCurtainSettings{};
    if (lineButton->isChecked() && polyline.is_success())
    {
      settings.layout = mdl::CurtainLayout::Polyline;
      settings.points = polyline.value().points;
      settings.closed = polyline.value().closed;
    }
    else
    {
      settings.layout = mdl::CurtainLayout::Grid;
      settings.span = vm::bbox3d{
        {double(std::min(hullX0->value(), hullX1->value())),
         double(std::min(hullY0->value(), hullY1->value())),
         bottomZ},
        {double(std::max(hullX0->value(), hullX1->value())),
         double(std::max(hullY0->value(), hullY1->value())),
         topZ}};
      settings.region = settings.span;
      if (selected)
      {
        // the selection's x and y cut to the hull (an empty cut is refused by the grid)
        const auto x0 = std::max(selected->min.x(), settings.span->min.x());
        const auto y0 = std::max(selected->min.y(), settings.span->min.y());
        settings.region = vm::bbox3d{
          {x0, y0, selected->min.z()},
          {std::max(x0, std::min(selected->max.x(), settings.span->max.x())),
           std::max(y0, std::min(selected->max.y(), settings.span->max.y())),
           selected->max.z()}};
      }
      settings.spacing = double(spacing->value());
      settings.originX = double(originX->value());
      settings.originY = double(originY->value());
    }
    settings.bottomZ = double(bottom->value());
    settings.topZ = double(top->value());
    settings.postMaterial = material->text().trimmed().toStdString();
    return settings;
  };

  // What OK would make, or why it would be refused (OK only when it would make something).
  auto* counts = new QLabel{};
  counts->setWordWrap(true);
  auto* buttons = new QDialogButtonBox{QDialogButtonBox::Ok | QDialogButtonBox::Cancel};
  const auto updateCounts = [&]() {
    const auto grid = gridButton->isChecked();
    for (auto* box : {spacing, originX, originY, hullX0, hullY0, hullX1, hullY1})
    {
      box->setEnabled(grid);
    }
    const auto predicted = mdl::predictVisportalCurtains(settingsNow());
    buttons->button(QDialogButtonBox::Ok)
      ->setEnabled(
        (region.has_value() || polyline.is_success()) && predicted.is_success());
    if (predicted.is_error())
    {
      counts->setText(QString::fromStdString(
        std::visit([](const auto& e) { return e.msg; }, predicted.error())));
      return;
    }
    const auto& c = predicted.value();
    counts->setText(QString::fromStdString(
      c.areas > 0
        ? fmt::format(
            "{} curtains and {} posts: {} areas in an empty hull, {} PVS portals (the game's "
            "limit {})",
            c.curtains,
            c.posts,
            c.areas,
            c.pvsPortals,
            mdl::CurtainMaxPvsPortals)
        : fmt::format(
            "{} curtains and {} posts, {} PVS portals", c.curtains, c.posts, c.pvsPortals)));
  };
  for (auto* box :
       {spacing, originX, originY, hullX0, hullY0, hullX1, hullY1, bottom, top})
  {
    QObject::connect(box, &QSpinBox::valueChanged, &dialog, updateCounts);
  }
  QObject::connect(gridButton, &QRadioButton::toggled, &dialog, updateCounts);
  updateCounts();

  auto* form = new QFormLayout{};
  form->addRow(gridButton, new QLabel{QString::fromStdString(regionText)});
  form->addRow(QObject::tr("Spacing"), spacing);
  auto* origin = new QHBoxLayout{};
  origin->addWidget(originX);
  origin->addWidget(originY);
  form->addRow(QObject::tr("Grid origin (x y)"), origin);
  auto* hullRow = new QHBoxLayout{};
  for (auto* box : {hullX0, hullY0, hullX1, hullY1})
  {
    hullRow->addWidget(box);
  }
  form->addRow(QObject::tr("Inside the hull (x0 y0 x1 y1)"), hullRow);
  form->addRow({}, new QLabel{QString::fromStdString(hullText)});
  form->addRow(lineButton);
  form->addRow({}, new QLabel{QString::fromStdString(lineText)});
  form->addRow(QObject::tr("Bottom z"), bottom);
  form->addRow(QObject::tr("Top z"), top);
  form->addRow({}, new QLabel{QString::fromStdString(heightText)});
  form->addRow(QObject::tr("Post material (opaque)"), material);
  form->addRow(
    {},
    new QLabel{QObject::tr(
      "Posts are solid. common/caulk makes them invisible: players and monsters bump into "
      "them.")});
  form->addRow(counts);
  QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
  QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
  form->addRow(buttons);
  dialog.setLayout(form);

  if (dialog.exec() != QDialog::Accepted)
  {
    return;
  }

  const auto report = mdl::createVisportalCurtains(map, settingsNow());
  if (report.committed && !report.warning.empty())
  {
    QMessageBox::warning(parent, title, QString::fromStdString(report.warning));
  }
  if (!report.committed)
  {
    QMessageBox::warning(
      parent,
      title,
      QString::fromStdString(
        report.error.empty() ? std::string{"No curtain was created."} : report.error));
  }
}

} // namespace tb::ui
