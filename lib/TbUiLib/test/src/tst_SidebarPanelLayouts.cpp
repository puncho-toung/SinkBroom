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

#include <QAbstractButton>
#include <QAbstractSpinBox>
#include <QApplication>
#include <QComboBox>
#include <QDockWidget>
#include <QLabel>
#include <QLayout>
#include <QLineEdit>
#include <QMainWindow>
#include <QPoint>
#include <QScrollBar>
#include <QSlider>
#include <QVBoxLayout>
#include <QWidget>

#include "SidebarTestUtils.h"
#include "mdl/Entity.h"
#include "mdl/EntityNode.h"
#include "mdl/Map.h"
#include "mdl/MapFixture.h"
#include "mdl/Map_Nodes.h"
#include "mdl/Map_Selection.h"
#include "ui/AasPanel.h"
#include "ui/CatchConfig.h"
#include "ui/EntityInspector.h"
#include "ui/FaceInspector.h"
#include "ui/FitWidthScrollArea.h"
#include "ui/HotspotInspector.h"
#include "ui/LightEditorPanel.h"
#include "ui/MapDocument.h"
#include "ui/PrefabPanel.h"
#include "ui/RenderView.h"
#include "ui/TabBar.h"
#include "ui/TabBook.h"
#include "ui/TerrainPanel.h"

#ifdef TB_ENABLE_LIT_PREVIEW
#include "ui/LitPreviewPanel.h"
#endif

#include <algorithm>
#include <string>
#include <vector>

#include <catch2/catch_test_macros.hpp>

namespace tb::ui
{
namespace
{

bool isInternalSubControl(const QWidget* widget, const QWidget* root)
{
  for (const auto* p = widget->parentWidget(); p && p != root; p = p->parentWidget())
  {
    if (
      qobject_cast<const QAbstractSpinBox*>(p) || qobject_cast<const QComboBox*>(p)
      || qobject_cast<const QLineEdit*>(p) || qobject_cast<const QScrollBar*>(p))
    {
      return true;
    }
  }
  return false;
}

FitWidthScrollArea* enclosingFitScrollArea(const QWidget* widget, const QWidget* root)
{
  for (auto* p = widget->parentWidget(); p && p != root; p = p->parentWidget())
  {
    if (auto* sa = qobject_cast<FitWidthScrollArea*>(p))
    {
      return sa;
    }
  }
  return nullptr;
}

void hideRenderViews(QWidget& root)
{
  for (auto* view : root.findChildren<RenderView*>())
  {
    view->hide();
  }
}

void verifyDockedPanelLayout(
  QWidget* panel,
  const bool checkCompactMinWidth,
  const std::string& label)
{
  CAPTURE(label);
  REQUIRE(panel != nullptr);

  auto window = QMainWindow{};
  window.setAttribute(Qt::WA_DontShowOnScreen);
  window.setCentralWidget(new QWidget{});
  window.resize(1280, 900);

  auto* dock = new QDockWidget{&window};
  dock->setAllowedAreas(Qt::LeftDockWidgetArea | Qt::RightDockWidgetArea);
  dock->setWidget(panel);
  window.addDockWidget(Qt::LeftDockWidgetArea, dock);

  hideRenderViews(*panel);
  window.show();
  dock->show();
  QApplication::processEvents();

  const auto minDockWidth = std::max(panel->minimumWidth(), dock->minimumSizeHint().width());
  if (checkCompactMinWidth)
  {
    const auto maxCompactWidth =
      std::max(340, panel->fontMetrics().horizontalAdvance(QString(48, QLatin1Char('n'))));
    CAPTURE(panel->minimumSizeHint().width(), maxCompactWidth);
    CHECK(panel->minimumSizeHint().width() <= maxCompactWidth);
  }

  window.resizeDocks({dock}, {minDockWidth}, Qt::Horizontal);
  QApplication::processEvents();

  for (auto* scrollArea : panel->findChildren<FitWidthScrollArea*>())
  {
    if (!scrollArea->isVisibleTo(panel) || !scrollArea->widget())
    {
      continue;
    }
    CAPTURE(scrollArea->objectName().toStdString());
    CAPTURE(scrollArea->viewport()->width());
    CAPTURE(scrollArea->widget()->width());
    CHECK(scrollArea->viewport()->width() >= scrollArea->widget()->width());
  }

  for (auto* child : panel->findChildren<QWidget*>())
  {
    const auto isInteractive =
      qobject_cast<QAbstractButton*>(child) != nullptr
      || qobject_cast<QAbstractSpinBox*>(child) != nullptr
      || qobject_cast<QComboBox*>(child) != nullptr
      || qobject_cast<QSlider*>(child) != nullptr
      || qobject_cast<QLineEdit*>(child) != nullptr;
    if (!isInteractive || !child->isVisibleTo(panel) || isInternalSubControl(child, panel))
    {
      continue;
    }

    CAPTURE(child->metaObject()->className());
    CAPTURE(child->objectName().toStdString());
    CHECK(child->width() > 0);

    const QWidget* container = panel;
    if (const auto* sa = enclosingFitScrollArea(child, panel); sa && sa->viewport())
    {
      container = sa->viewport();
    }
    const auto rightEdge = child->mapTo(container, QPoint{child->width() - 1, 0}).x();
    CAPTURE(rightEdge);
    CAPTURE(container->width());
    CHECK(rightEdge <= container->width() + 1);
  }
}

} // namespace

TEST_CASE("FitWidthScrollArea")
{
  auto scrollArea = FitWidthScrollArea{};
  auto* content = new QWidget{};
  auto* layout = new QVBoxLayout{content};
  auto* spacer = new QWidget{};
  spacer->setMinimumWidth(200);
  layout->addWidget(spacer);

  scrollArea.setWidget(content);
  const auto initialMinW = scrollArea.minimumSizeHint().width();
  CHECK(initialMinW >= 200);

  spacer->setMinimumWidth(260);
  content->updateGeometry();
  QApplication::processEvents();
  CHECK(scrollArea.minimumSizeHint().width() >= initialMinW + 50);

  scrollArea.setExtraMinimumContentWidth(310);
  CHECK(scrollArea.minimumSizeHint().width() >= 310);
}

TEST_CASE("SidebarPanelLayouts")
{
  auto fixture = SidebarContextFixture{mdl::Doom3BFGFixtureConfig};
  const auto context = fixture.context();

  SECTION("TerrainPanel")
  {
    auto* panel = new TerrainPanel{context};
    verifyDockedPanelLayout(panel, true, "TerrainPanel");
  }

  SECTION("AasPanel")
  {
    auto* panel = new AasPanel{context};
    verifyDockedPanelLayout(panel, true, "AasPanel");
  }

  SECTION("LightEditorPanel")
  {
    auto& map = fixture.document().map();
    auto* lightNode = new mdl::EntityNode{mdl::Entity{{
      {"classname", "light"},
      {"name", "long_projector_light_01"},
      {"origin", "0 0 64"},
      {"light_radius", "300 300 300"},
      {"texture",
       "lights/very_long_directory_name/sub_folder/custom_projector_material_with_long_name"},
    }}};
    REQUIRE(!mdl::addNodes(map, {{&mdl::parentForNodes(map), {lightNode}}}).empty());
    mdl::deselectAll(map);
    mdl::selectNodes(map, {lightNode});
    QApplication::processEvents();

    auto* selectedPanel = new LightEditorPanel{context};
    verifyDockedPanelLayout(selectedPanel, true, "LightEditorPanel_Selected");

    auto* presetsPanel = new LightEditorPanel{context};
    if (auto* modeTabs = presetsPanel->findChild<TabBook*>("LightEditorPanel_ModeTabs"))
    {
      modeTabs->switchToPage(1);
      QApplication::processEvents();
    }
    verifyDockedPanelLayout(presetsPanel, true, "LightEditorPanel_Presets");
  }

  SECTION("PrefabPanel")
  {
    auto* panel = new PrefabPanel{context};
    verifyDockedPanelLayout(panel, true, "PrefabPanel");
  }

  SECTION("EntityInspector")
  {
    auto* panel = new EntityInspector{context.appController, context.document};
    CHECK(panel->minimumWidth() == 350);
    verifyDockedPanelLayout(panel, false, "EntityInspector");
  }

  SECTION("FaceInspector")
  {
    auto* panel = new FaceInspector{context.appController, context.document};
    CHECK(panel->minimumWidth() == 350);
    verifyDockedPanelLayout(panel, false, "FaceInspector");
  }

  SECTION("HotspotInspector")
  {
    auto* panel = new HotspotInspector{context};
    verifyDockedPanelLayout(panel, false, "HotspotInspector");
  }

#ifdef TB_ENABLE_LIT_PREVIEW
  SECTION("LitPreviewPanel")
  {
    auto* panel = new LitPreviewPanel{context};
    verifyDockedPanelLayout(panel, false, "LitPreviewPanel");
  }
#endif
}

} // namespace tb::ui
