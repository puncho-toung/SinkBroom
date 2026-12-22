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

#include <QApplication>
#include <QComboBox>
#include <QImage>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QScrollBar>
#include <QSettings>
#include <QSplitter>
#include <QStackedLayout>
#include <QStackedWidget>
#include <QToolButton>
#include <QVariant>
#include <QWidget>

#include "SidebarTestUtils.h"
#include "gl/Material.h"
#include "gl/MaterialCollection.h"
#include "gl/MaterialManager.h"
#include "gl/Texture.h"
#include "gl/TextureResource.h"
#include "mdl/GameConfigFixture.h"
#include "mdl/Map.h"
#include "mdl/MapFormat.h"
#include "ui/CatchConfig.h"
#include "ui/CollapsibleBlade.h"
#include "ui/HotspotSheetEditorWidget.h"
#include "ui/MapDocument.h"
#include "ui/MaterialAssemblerPreviewWindow.h"
#include "ui/MaterialAssemblerWidget.h"
#include "ui/MaterialBrowser.h"
#include "ui/MaterialBrowserScope.h"
#include "ui/MaterialBrowserView.h"
#include "ui/Splitter.h"

#include "vm/bbox.h"

#include <algorithm>
#include <initializer_list>
#include <optional>
#include <utility>
#include <vector>

#include <catch2/catch_test_macros.hpp>

namespace tb::ui
{
namespace
{

class ScopedSettingsKeys
{
private:
  struct SavedKey
  {
    QString key;
    std::optional<QVariant> previousValue;
  };
  std::vector<SavedKey> m_saved;

public:
  explicit ScopedSettingsKeys(std::initializer_list<const char*> keys)
  {
    auto settings = QSettings{};
    for (const auto* rawKey : keys)
    {
      const auto key = QString::fromUtf8(rawKey);
      auto prev = std::optional<QVariant>{};
      if (settings.contains(key))
      {
        prev = settings.value(key);
      }
      m_saved.push_back(SavedKey{key, std::move(prev)});
      settings.remove(key);
    }
  }

  ~ScopedSettingsKeys()
  {
    auto settings = QSettings{};
    for (const auto& entry : m_saved)
    {
      if (entry.previousValue.has_value())
      {
        settings.setValue(entry.key, *entry.previousValue);
      }
      else
      {
        settings.remove(entry.key);
      }
    }
  }
};

bool hasAnyOpaquePixel(const QImage& image)
{
  for (int y = 0; y < image.height(); ++y)
  {
    for (int x = 0; x < image.width(); ++x)
    {
      if (qAlpha(image.pixel(x, y)) > 0)
      {
        return true;
      }
    }
  }
  return false;
}

} // namespace

TEST_CASE("CollapsibleBlade")
{
  SECTION("VerticalBladeStrip supports Left and Right edges, pinned width, rendering, and clicks")
  {
    auto defaultStrip = VerticalBladeStrip{QStringLiteral("Default")};
    CHECK(defaultStrip.edge() == BladeEdge::Left);

    auto leftStrip = VerticalBladeStrip{QStringLiteral("Channels"), nullptr, BladeEdge::Left};
    auto rightStrip =
      VerticalBladeStrip{QStringLiteral("Properties"), nullptr, BladeEdge::Right};

    CHECK(leftStrip.edge() == BladeEdge::Left);
    CHECK(rightStrip.edge() == BladeEdge::Right);

    const int expectedLeftW = std::max(14, leftStrip.fontMetrics().height() + 4);
    const int expectedRightW = std::max(14, rightStrip.fontMetrics().height() + 4);
    CHECK(leftStrip.bladeWidth() == expectedLeftW);
    CHECK(rightStrip.bladeWidth() == expectedRightW);
    CHECK(leftStrip.sizeHint().width() == expectedLeftW);
    CHECK(leftStrip.minimumSizeHint().width() == expectedLeftW);
    CHECK(rightStrip.sizeHint().width() == expectedRightW);
    CHECK(rightStrip.minimumSizeHint().width() == expectedRightW);

    auto leftImg =
      QImage{QSize{expectedLeftW, 260}, QImage::Format_ARGB32_Premultiplied};
    leftImg.fill(Qt::transparent);
    leftStrip.resize(expectedLeftW, 260);
    leftStrip.render(&leftImg);
    CHECK_FALSE(leftImg.isNull());
    CHECK(hasAnyOpaquePixel(leftImg));

    auto rightImg =
      QImage{QSize{expectedRightW, 260}, QImage::Format_ARGB32_Premultiplied};
    rightImg.fill(Qt::transparent);
    rightStrip.resize(expectedRightW, 260);
    rightStrip.render(&rightImg);
    CHECK_FALSE(rightImg.isNull());
    CHECK(hasAnyOpaquePixel(rightImg));

    int leftClicks = 0;
    int rightClicks = 0;
    QObject::connect(&leftStrip, &QAbstractButton::clicked, [&]() { ++leftClicks; });
    QObject::connect(&rightStrip, &QAbstractButton::clicked, [&]() { ++rightClicks; });

    leftStrip.click();
    rightStrip.click();
    CHECK(leftClicks == 1);
    CHECK(rightClicks == 1);

    rightStrip.setEdge(BladeEdge::Left);
    CHECK(rightStrip.edge() == BladeEdge::Left);
  }

  SECTION("CollapsibleBladePane transfers splitter width, enforces collapsible guard, and persists state")
  {
    const auto settingsGuard = ScopedSettingsKeys{
      "Test/CollapsibleBlade/Left",
      "Test/CollapsibleBlade/Left_ExpandedWidth",
    };

    // Left-edge pane
    {
      auto splitter = QSplitter{Qt::Horizontal};
      auto* content = new QWidget{};
      auto* pane = new CollapsibleBladePane{
        QStringLiteral("Left"), content, BladeEdge::Left, 180, &splitter};
      auto* neighbor = new QWidget{&splitter};
      neighbor->setMinimumWidth(200);

      splitter.addWidget(pane);
      splitter.addWidget(neighbor);
      pane->attachToSplitter(
        &splitter, 0, 1, 240, QStringLiteral("Test/CollapsibleBlade/Left"));

      CHECK(pane->contentWidget() == content);
      CHECK(pane->expandedMinWidth() == 180);
      REQUIRE(pane->bladeStrip() != nullptr);
      REQUIRE(pane->collapseButton() != nullptr);
      CHECK(pane->bladeStrip()->edge() == BladeEdge::Left);
      CHECK(pane->collapseButton()->objectName() == "CollapsibleBladePane_collapseButton");
      CHECK(pane->collapseButton()->arrowType() == Qt::LeftArrow);
      CHECK(pane->findChild<QStackedLayout*>() != nullptr);
      CHECK(pane->findChild<QStackedWidget*>() == nullptr);

      splitter.resize(900, 400);
      splitter.setSizes({260, 634});
      splitter.show();
      QApplication::processEvents();

      const auto initialSizes = splitter.sizes();
      REQUIRE(initialSizes.size() == 2);
      const int initialNeighborW = initialSizes[1];

      int signalCount = 0;
      bool lastSignalVal = false;
      QObject::connect(
        pane,
        &CollapsibleBladePane::collapsedChanged,
        [&](const bool collapsed) {
          ++signalCount;
          lastSignalVal = collapsed;
        });

      pane->collapseButton()->click();
      QApplication::processEvents();
      CHECK(pane->isCollapsed());
      CHECK(signalCount == 1);
      CHECK(lastSignalVal);
      CHECK(pane->minimumWidth() == pane->collapsedWidth());
      CHECK(pane->maximumWidth() == pane->collapsedWidth());
      CHECK(splitter.sizes()[0] == pane->collapsedWidth());
      CHECK(splitter.sizes()[1] > initialNeighborW);

      // setCollapsible(false) auto-expands and disables/hides the collapse button
      pane->setCollapsible(false);
      QApplication::processEvents();
      CHECK_FALSE(pane->isCollapsible());
      CHECK_FALSE(pane->isCollapsed());
      CHECK(signalCount == 2);
      CHECK_FALSE(lastSignalVal);
      CHECK_FALSE(pane->collapseButton()->isEnabled());
      CHECK(pane->collapseButton()->isHidden());
      CHECK(pane->minimumWidth() == 180);
      CHECK(pane->maximumWidth() == QWIDGETSIZE_MAX);

      pane->setCollapsed(true);
      CHECK_FALSE(pane->isCollapsed());

      pane->setCollapsible(true);
      CHECK(pane->isCollapsible());
      CHECK(pane->collapseButton()->isEnabled());
      CHECK_FALSE(pane->collapseButton()->isHidden());

      // Dragging splitter while expanded and calling saveCollapsedState() persists live width
      splitter.setSizes({310, 584});
      QApplication::processEvents();
      pane->saveCollapsedState();
      {
        const auto checkSettings = QSettings{};
        CHECK(
          checkSettings.value("Test/CollapsibleBlade/Left_ExpandedWidth").toInt()
          == splitter.sizes()[0]);
      }

      // Collapse again and persist state to QSettings
      pane->collapseButton()->click();
      QApplication::processEvents();
      REQUIRE(pane->isCollapsed());
      pane->saveCollapsedState();
    }

    // QSettings round-trip restore into a fresh splitter/pane
    {
      auto splitter = QSplitter{Qt::Horizontal};
      auto* content = new QWidget{};
      auto* pane = new CollapsibleBladePane{
        QStringLiteral("Left"), content, BladeEdge::Left, 180, &splitter};
      auto* neighbor = new QWidget{&splitter};
      neighbor->setMinimumWidth(200);

      splitter.addWidget(pane);
      splitter.addWidget(neighbor);
      pane->attachToSplitter(
        &splitter, 0, 1, 240, QStringLiteral("Test/CollapsibleBlade/Left"));

      splitter.resize(900, 400);
      splitter.setSizes({260, 634});
      splitter.show();
      QApplication::processEvents();

      pane->restoreCollapsedState();
      QApplication::processEvents();
      CHECK(pane->isCollapsed());
      CHECK(splitter.sizes()[0] == pane->collapsedWidth());

      const int neighborWhileCollapsed = splitter.sizes()[1];
      pane->bladeStrip()->click();
      QApplication::processEvents();
      CHECK_FALSE(pane->isCollapsed());
      CHECK(pane->minimumWidth() == 180);
      CHECK(splitter.sizes()[0] >= 180);
      CHECK(splitter.sizes()[1] < neighborWhileCollapsed);
    }

    // Right-edge pane
    {
      auto splitter = QSplitter{Qt::Horizontal};
      auto* canvas = new QWidget{&splitter};
      canvas->setMinimumWidth(200);
      auto* content = new QWidget{};
      auto* pane = new CollapsibleBladePane{
        QStringLiteral("Right"), content, BladeEdge::Right, 220, &splitter};

      splitter.addWidget(canvas);
      splitter.addWidget(pane);
      pane->attachToSplitter(&splitter, 1, 0, 260);

      REQUIRE(pane->bladeStrip() != nullptr);
      REQUIRE(pane->collapseButton() != nullptr);
      CHECK(pane->bladeStrip()->edge() == BladeEdge::Right);
      CHECK(pane->collapseButton()->arrowType() == Qt::RightArrow);

      splitter.resize(900, 400);
      splitter.setSizes({620, 274});
      splitter.show();
      QApplication::processEvents();

      const int initialCanvasW = splitter.sizes()[0];

      pane->collapseButton()->click();
      QApplication::processEvents();
      CHECK(pane->isCollapsed());
      CHECK(splitter.sizes()[1] == pane->collapsedWidth());
      CHECK(splitter.sizes()[0] > initialCanvasW);

      const int canvasWhileCollapsed = splitter.sizes()[0];
      pane->bladeStrip()->click();
      QApplication::processEvents();
      CHECK_FALSE(pane->isCollapsed());
      CHECK(splitter.sizes()[1] >= 220);
      CHECK(splitter.sizes()[0] < canvasWhileCollapsed);
    }
  }

  SECTION("MaterialAssemblerWidget left and right blades respect docked and undocked preview")
  {
    const auto settingsGuard = ScopedSettingsKeys{
      "MaterialAssembler/LeftBladeCollapsed",
      "MaterialAssembler/LeftBladeCollapsed_ExpandedWidth",
      "MaterialAssembler/RightBladeCollapsed",
      "MaterialAssembler/RightBladeCollapsed_ExpandedWidth",
      "Windows/MaterialAssembler_Splitter/State",
      "Windows/MaterialAssemblerPreview_Splitter/State",
    };

    auto fixture = SidebarContextFixture{};
    const auto context = fixture.context();

    auto ma = MaterialAssemblerWidget{context.appController, context.document};
    auto dockHost = MaterialAssemblerPreviewWindow{};
    ma.setPreviewDockHost(&dockHost);
    ma.resize(1280, 760);
    ma.show();
    QApplication::processEvents();

    auto* leftBlade = ma.leftBladePane();
    auto* rightBlade = ma.rightBladePane();
    auto* mainSplitter = ma.findChild<QSplitter*>("MaterialAssembler_Splitter");
    auto* previewSplitter = ma.findChild<QSplitter*>("MaterialAssemblerPreview_Splitter");

    REQUIRE(leftBlade != nullptr);
    REQUIRE(rightBlade != nullptr);
    REQUIRE(mainSplitter != nullptr);
    REQUIRE(previewSplitter != nullptr);

    CHECK(leftBlade->edge() == BladeEdge::Left);
    CHECK(rightBlade->edge() == BladeEdge::Right);
    CHECK(ma.isPreviewDocked());
    CHECK(leftBlade->isCollapsible());
    CHECK_FALSE(leftBlade->isCollapsed());
    CHECK_FALSE(rightBlade->isCollapsed());

    // Existing named child widgets remain discoverable
    CHECK(ma.findChild<QLineEdit*>("MaterialAssembler_NameEdit") != nullptr);
    CHECK(ma.findChild<QComboBox*>("MaterialAssembler_SurfaceTypeCombo") != nullptr);
    CHECK(ma.findChild<QPlainTextEdit*>("MaterialAssembler_MtrPreview") != nullptr);

    // Collapse left blade while docked
    const int initialPreviewW = mainSplitter->sizes()[1];
    leftBlade->collapseButton()->click();
    QApplication::processEvents();
    CHECK(leftBlade->isCollapsed());
    CHECK(mainSplitter->sizes()[0] == leftBlade->collapsedWidth());
    CHECK(mainSplitter->sizes()[1] > initialPreviewW);

    // Undocking preview auto-expands left blade and disables collapsing it
    ma.setPreviewDocked(false);
    QApplication::processEvents();
    CHECK_FALSE(ma.isPreviewDocked());
    CHECK_FALSE(leftBlade->isCollapsible());
    CHECK_FALSE(leftBlade->isCollapsed());
    CHECK_FALSE(leftBlade->collapseButton()->isEnabled());
    CHECK(leftBlade->collapseButton()->isHidden());

    leftBlade->setCollapsed(true);
    CHECK_FALSE(leftBlade->isCollapsed());

    // Re-docking preview re-enables left blade collapsing
    ma.setPreviewDocked(true);
    QApplication::processEvents();
    CHECK(ma.isPreviewDocked());
    CHECK(leftBlade->isCollapsible());
    CHECK(leftBlade->collapseButton()->isEnabled());

    // Collapse and expand right blade in MaterialAssemblerPreview_Splitter
    const int initialPreviewColW = previewSplitter->sizes()[0];
    rightBlade->collapseButton()->click();
    QApplication::processEvents();
    CHECK(rightBlade->isCollapsed());
    CHECK(previewSplitter->sizes()[1] == rightBlade->collapsedWidth());
    CHECK(previewSplitter->sizes()[0] > initialPreviewColW);

    rightBlade->bladeStrip()->click();
    QApplication::processEvents();
    CHECK_FALSE(rightBlade->isCollapsed());
    CHECK(previewSplitter->sizes()[1] >= rightBlade->expandedMinWidth());
  }

  SECTION("HotspotSheetEditorWidget right blade collapses inspector to expand canvas")
  {
    const auto settingsGuard = ScopedSettingsKeys{
      "HotspotSheetEditor/RightBladeCollapsed",
      "HotspotSheetEditor/RightBladeCollapsed_ExpandedWidth",
      "Windows/HotspotSheetEditor_Splitter/State",
    };

    auto fixture = SidebarContextFixture{};
    const auto context = fixture.context();

    // Never-shown HotspotSheetEditorWidget must not overwrite existing QSettings on destroy
    {
      auto settings = QSettings{};
      settings.setValue("HotspotSheetEditor/RightBladeCollapsed", true);
      settings.setValue("HotspotSheetEditor/RightBladeCollapsed_ExpandedWidth", 345);
    }
    {
      auto neverShown =
        HotspotSheetEditorWidget{context.appController, context.document, nullptr};
      CHECK_FALSE(neverShown.isVisible());
    }
    {
      const auto settings = QSettings{};
      CHECK(settings.value("HotspotSheetEditor/RightBladeCollapsed").toBool());
      CHECK(
        settings.value("HotspotSheetEditor/RightBladeCollapsed_ExpandedWidth").toInt()
        == 345);
    }
    {
      auto settings = QSettings{};
      settings.remove("HotspotSheetEditor/RightBladeCollapsed");
      settings.remove("HotspotSheetEditor/RightBladeCollapsed_ExpandedWidth");
    }

    auto editor = HotspotSheetEditorWidget{context.appController, context.document, nullptr};
    auto* splitter = editor.findChild<QSplitter*>("HotspotSheetEditor_Splitter");
    auto* rightBlade = editor.rightBladePane();
    REQUIRE(splitter != nullptr);
    REQUIRE(rightBlade != nullptr);

    CHECK(rightBlade->edge() == BladeEdge::Right);
    CHECK(rightBlade->expandedMinWidth() == 290);
    CHECK_FALSE(rightBlade->isCollapsed());

    editor.resize(1100, 700);
    editor.show();
    QApplication::processEvents();

    const int initialCanvasW = splitter->sizes()[0];
    rightBlade->collapseButton()->click();
    QApplication::processEvents();
    CHECK(rightBlade->isCollapsed());
    CHECK(splitter->sizes()[1] == rightBlade->collapsedWidth());
    CHECK(splitter->sizes()[0] > initialCanvasW);

    rightBlade->bladeStrip()->click();
    QApplication::processEvents();
    CHECK_FALSE(rightBlade->isCollapsed());
    CHECK(splitter->sizes()[1] >= rightBlade->expandedMinWidth());
  }

  SECTION("MaterialBrowser left blade collapses in Doom 3 and stays zero-width in Quake")
  {
    auto fixture = SidebarContextFixture{};
    const auto context = fixture.context();

    // Quake: no shader files -> blade hidden and splitter sizes()[0] == 0
    REQUIRE(context.document.create(
      context.appController.environmentConfig(),
      mdl::QuakeGameInfo,
      mdl::MapFormat::Valve,
      vm::bbox3d{8192.0}));
    {
      auto quakeBrowser = MaterialBrowser{context.appController, context.document};
      const auto* splitter =
        quakeBrowser.findChild<Splitter*>("MaterialBrowser_Splitter");
      const auto* blade = quakeBrowser.fileBladePane();
      REQUIRE(splitter != nullptr);
      REQUIRE(blade != nullptr);
      REQUIRE(splitter->sizes().size() == 2);
      CHECK(splitter->sizes()[0] == 0);
      CHECK(blade->isHidden());
      CHECK_FALSE(blade->isCollapsible());
    }

    // Doom 3: shader files present -> blade expanded by default (sizes()[0] > 0) and collapsible
    static const auto doom3GameInfo = [] {
      auto result = mdl::Doom3BFGGameInfo;
      result.gameConfig.materialConfig.root = "no_materials";
      return result;
    }();
    REQUIRE(context.document.create(
      context.appController.environmentConfig(),
      doom3GameInfo,
      mdl::MapFormat::Doom3_Valve,
      vm::bbox3d{8192.0}));

    auto mats = std::vector<gl::Material>{};
    {
      auto m1 =
        gl::Material{"base/wall1", gl::createTextureResource(gl::Texture{4, 4})};
      m1.setDeclFile("materials/alpha_wall.mtr");
      mats.push_back(std::move(m1));
    }
    auto cols = std::vector<gl::MaterialCollection>{};
    cols.emplace_back("textures/base", std::move(mats));
    context.document.map().materialManager().setMaterialCollections(std::move(cols));

    auto doom3Browser = MaterialBrowser{
      context.appController, context.document, MaterialBrowserScope::Regular};
    auto* splitter = doom3Browser.findChild<Splitter*>("MaterialBrowser_Splitter");
    auto* blade = doom3Browser.fileBladePane();
    auto* view = doom3Browser.findChild<MaterialBrowserView*>();
    REQUIRE(splitter != nullptr);
    REQUIRE(blade != nullptr);
    REQUIRE(view != nullptr);
    REQUIRE(view->parentWidget()->findChild<QScrollBar*>() != nullptr);

    REQUIRE(splitter->sizes().size() == 2);
    CHECK(splitter->sizes()[0] > 0);
    CHECK_FALSE(blade->isHidden());
    CHECK_FALSE(blade->isCollapsed());
    CHECK(blade->isCollapsible());
    CHECK(blade->edge() == BladeEdge::Left);

    doom3Browser.resize(800, 500);
    doom3Browser.show();
    QApplication::processEvents();

    const int initialViewW = splitter->sizes()[1];
    blade->collapseButton()->click();
    QApplication::processEvents();
    CHECK(blade->isCollapsed());
    CHECK(splitter->sizes()[0] == blade->collapsedWidth());
    CHECK(splitter->sizes()[1] > initialViewW);

    blade->bladeStrip()->click();
    QApplication::processEvents();
    CHECK_FALSE(blade->isCollapsed());
    CHECK(splitter->sizes()[0] > blade->collapsedWidth());
  }
}

} // namespace tb::ui
