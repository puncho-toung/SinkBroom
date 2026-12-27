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

#include <QColor>
#include <QComboBox>
#include <QPalette>
#include <QTest>
#include <QTextBlock>
#include <QTextCharFormat>
#include <QTextDocument>
#include <QTextEdit>
#include <QVariant>

#include "SidebarTestUtils.h"
#include "base/Logger.h"
#include "ui/CatchConfig.h"
#include "ui/Console.h"
#include "ui/ProblemCategories.h"

#include <catch2/catch_test_macros.hpp>

namespace tb::ui
{
namespace
{

int findFilterComboIndex(const QComboBox& combo, const ConsoleFilter filter)
{
  return combo.findData(QVariant{static_cast<int>(filter)}, Qt::UserRole);
}

QString expectedFilterLabel(const ConsoleFilter filter, const size_t count)
{
  const auto label = consoleFilterLabel(filter);
  return QStringLiteral("%1 (%2)")
    .arg(QString::fromUtf8(label.data(), static_cast<qsizetype>(label.size())))
    .arg(static_cast<qulonglong>(count));
}

} // namespace

TEST_CASE("Console")
{
  auto panel = Console{};

  SECTION("panelId")
  {
    // keys the dock's place in the saved window state
    CHECK(panel.panelId() == "Console");
    CHECK(panel.panelId() == Console::PanelId);
  }

  SECTION("title")
  {
    CHECK(panel.title() == "Console");
  }

  SECTION("iconPath")
  {
    CHECK(panel.iconPath() == "Console.svg");
    checkGreyscaleIcon(panel.iconPath());
  }

  SECTION("shownByDefault")
  {
    CHECK(panel.shownByDefault());
  }

  SECTION("defaultArea")
  {
    // where the info panel was, under the map views
    CHECK(panel.defaultArea() == Qt::BottomDockWidgetArea);
  }

  SECTION("minimumHeight")
  {
    // as tall as the info panel that held the page
    CHECK(panel.minimumHeight() == 100);
  }

  SECTION("log")
  {
    auto* textView = panel.findChild<QTextEdit*>();
    REQUIRE(textView != nullptr);

    // the panel is a logger; it shows the messages that it collects on its next tick
    Logger& logger = panel;
    logger.info() << "a line for the console";
    CHECK(QTest::qWaitFor(
      [&] { return textView->toPlainText().contains("a line for the console"); }));
  }

  SECTION("the log does not wrap")
  {
    auto* textView = panel.findChild<QTextEdit*>();
    REQUIRE(textView != nullptr);

    // neither words nor lines: a log laid out to the view's width would be laid out
    // again on every width change
    CHECK(textView->wordWrapMode() == QTextOption::NoWrap);
    CHECK(textView->lineWrapMode() == QTextEdit::NoWrap);
    CHECK_FALSE(textView->isUndoRedoEnabled());
  }

  SECTION("compact minimum width when docked narrow")
  {
    const auto maxCompactWidth =
      std::max(340, panel.fontMetrics().horizontalAdvance(QString(48, QLatin1Char('n'))));
    CAPTURE(panel.minimumSizeHint().width(), maxCompactWidth);
    CHECK(panel.minimumSizeHint().width() <= maxCompactWidth);
  }

  SECTION("category dropdown exists and starts at All Messages (0)")
  {
    auto* combo = panel.findChild<QComboBox*>("Console_CategoryCombo");
    REQUIRE(combo != nullptr);
    CHECK(panel.activeFilter() == ConsoleFilter::AllMessages);
    CHECK(combo->currentText() == "All Messages (0)");
    CHECK(combo->count() == 10);
    CHECK_FALSE(combo->itemData(2, Qt::UserRole).isValid());
  }

  SECTION("mixed logs update live counts and filter accurately")
  {
    auto* textView = panel.findChild<QTextEdit*>();
    auto* combo = panel.findChild<QComboBox*>("Console_CategoryCombo");
    REQUIRE(textView != nullptr);
    REQUIRE(combo != nullptr);

    Logger& logger = panel;
    logger.info() << "Loaded material 'textures/base/brick' info line";
    logger.debug() << "Debug shader trace line";
    logger.warn() << "Could not load material 'textures/base/missing_wall'";
    logger.error() << "Failed to parse shader 'textures/common/bad_shader'";
    logger.warn() << "Could not load model 'models/props/crate.lwo'";

#ifdef NDEBUG
    constexpr size_t expectedTotal = 4;
#else
    constexpr size_t expectedTotal = 5;
#endif

    REQUIRE(
      QTest::qWaitFor([&] { return panel.categoryCounts().totalMessages == expectedTotal; }));

    const auto& counts = panel.categoryCounts();
    CHECK(counts.totalMessages == expectedTotal);
    CHECK(counts.totalProblems == 3);
    CHECK(counts.byCategory[static_cast<size_t>(ConsoleCategory::MaterialsAndShaders)] == 2);
    CHECK(counts.byCategory[static_cast<size_t>(ConsoleCategory::ModelsAndSkins)] == 1);

    CHECK(
      combo->itemText(findFilterComboIndex(*combo, ConsoleFilter::AllMessages))
      == expectedFilterLabel(ConsoleFilter::AllMessages, expectedTotal));
    CHECK(
      combo->itemText(findFilterComboIndex(*combo, ConsoleFilter::AllWarningsAndErrors))
      == "All Warnings & Errors (3)");
    CHECK(
      combo->itemText(findFilterComboIndex(*combo, ConsoleFilter::MaterialsAndShaders))
      == expectedFilterLabel(ConsoleFilter::MaterialsAndShaders, 2));
    CHECK(
      combo->itemText(findFilterComboIndex(*combo, ConsoleFilter::ModelsAndSkins))
      == expectedFilterLabel(ConsoleFilter::ModelsAndSkins, 1));

    // Selecting Materials & Shaders leaves only Warn/Error lines of that category
    const auto matIndex =
      findFilterComboIndex(*combo, ConsoleFilter::MaterialsAndShaders);
    REQUIRE(matIndex >= 0);
    combo->setCurrentIndex(matIndex);
    CHECK(panel.activeFilter() == ConsoleFilter::MaterialsAndShaders);

    const auto matText = textView->toPlainText();
    CHECK(matText.contains("missing_wall"));
    CHECK(matText.contains("bad_shader"));
    CHECK_FALSE(matText.contains("info line"));
    CHECK_FALSE(matText.contains("Debug shader trace"));
    CHECK_FALSE(matText.contains("crate.lwo"));

    // Selecting All Warnings & Errors shows all Warn/Error lines and excludes Info/Debug
    const auto allWarnIndex =
      findFilterComboIndex(*combo, ConsoleFilter::AllWarningsAndErrors);
    REQUIRE(allWarnIndex >= 0);
    combo->setCurrentIndex(allWarnIndex);
    CHECK(panel.activeFilter() == ConsoleFilter::AllWarningsAndErrors);

    const auto warnText = textView->toPlainText();
    CHECK(warnText.contains("missing_wall"));
    CHECK(warnText.contains("bad_shader"));
    CHECK(warnText.contains("crate.lwo"));
    CHECK_FALSE(warnText.contains("info line"));
    CHECK_FALSE(warnText.contains("Debug shader trace"));

    // Selecting All Messages restores the full log including Info (and Debug in Debug builds)
    const auto allIndex = findFilterComboIndex(*combo, ConsoleFilter::AllMessages);
    REQUIRE(allIndex >= 0);
    combo->setCurrentIndex(allIndex);
    CHECK(panel.activeFilter() == ConsoleFilter::AllMessages);

    const auto allText = textView->toPlainText();
    CHECK(allText.contains("info line"));
#ifndef NDEBUG
    CHECK(allText.contains("Debug shader trace"));
#endif
    CHECK(allText.contains("missing_wall"));
    CHECK(allText.contains("bad_shader"));
    CHECK(allText.contains("crate.lwo"));
  }

  SECTION("live incoming messages while filtered")
  {
    auto* textView = panel.findChild<QTextEdit*>();
    auto* combo = panel.findChild<QComboBox*>("Console_CategoryCombo");
    REQUIRE(textView != nullptr);
    REQUIRE(combo != nullptr);

    panel.setActiveFilter(ConsoleFilter::MaterialsAndShaders);
    CHECK(
      combo->currentIndex()
      == findFilterComboIndex(*combo, ConsoleFilter::MaterialsAndShaders));

    Logger& logger = panel;
    logger.warn() << "Could not load material 'textures/live/mat_warn'";
    logger.warn() << "Could not load model 'models/live/model_warn.lwo'";
    logger.info() << "Live info mentioning material 'textures/live/mat_info'";

    REQUIRE(QTest::qWaitFor([&] { return panel.categoryCounts().totalMessages == 3; }));

    const auto text = textView->toPlainText();
    CHECK(text.contains("mat_warn"));
    CHECK_FALSE(text.contains("model_warn.lwo"));
    CHECK_FALSE(text.contains("mat_info"));

    CHECK(
      combo->itemText(findFilterComboIndex(*combo, ConsoleFilter::AllMessages))
      == "All Messages (3)");
    CHECK(
      combo->itemText(findFilterComboIndex(*combo, ConsoleFilter::AllWarningsAndErrors))
      == "All Warnings & Errors (2)");
    CHECK(
      combo->itemText(findFilterComboIndex(*combo, ConsoleFilter::MaterialsAndShaders))
      == expectedFilterLabel(ConsoleFilter::MaterialsAndShaders, 1));
    CHECK(
      combo->itemText(findFilterComboIndex(*combo, ConsoleFilter::ModelsAndSkins))
      == expectedFilterLabel(ConsoleFilter::ModelsAndSkins, 1));
  }

  SECTION("clear resets text, counts, and stays empty across category switches")
  {
    auto* textView = panel.findChild<QTextEdit*>();
    auto* combo = panel.findChild<QComboBox*>("Console_CategoryCombo");
    REQUIRE(textView != nullptr);
    REQUIRE(combo != nullptr);

    Logger& logger = panel;
    logger.info() << "Info line before clear";
    logger.warn() << "Could not load material 'textures/clear/mat'";
    logger.error() << "Could not load model 'models/clear/mesh.md5mesh'";

    REQUIRE(QTest::qWaitFor([&] { return panel.categoryCounts().totalMessages == 3; }));

    panel.clear();

    CHECK(textView->toPlainText().isEmpty());
    CHECK(panel.categoryCounts() == ConsoleCategoryCounts{});
    CHECK(
      combo->itemText(findFilterComboIndex(*combo, ConsoleFilter::AllMessages))
      == "All Messages (0)");
    CHECK(
      combo->itemText(findFilterComboIndex(*combo, ConsoleFilter::AllWarningsAndErrors))
      == "All Warnings & Errors (0)");
    CHECK(
      combo->itemText(findFilterComboIndex(*combo, ConsoleFilter::MaterialsAndShaders))
      == expectedFilterLabel(ConsoleFilter::MaterialsAndShaders, 0));

    panel.setActiveFilter(ConsoleFilter::MaterialsAndShaders);
    CHECK(textView->toPlainText().isEmpty());
    panel.setActiveFilter(ConsoleFilter::AllWarningsAndErrors);
    CHECK(textView->toPlainText().isEmpty());
    panel.setActiveFilter(ConsoleFilter::AllMessages);
    CHECK(textView->toPlainText().isEmpty());
  }

  SECTION("bounded eviction keeps counts exact and evicts visible warnings while filtered")
  {
    auto boundedPanel = Console{nullptr, 4};
    auto* textView = boundedPanel.findChild<QTextEdit*>();
    auto* combo = boundedPanel.findChild<QComboBox*>("Console_CategoryCombo");
    REQUIRE(textView != nullptr);
    REQUIRE(combo != nullptr);

    Logger& logger = boundedPanel;
    logger.warn() << "Could not load material 'textures/evict/old_mat'";
    logger.warn() << "Could not load model 'models/evict/old_model.lwo'";

    REQUIRE(
      QTest::qWaitFor([&] { return boundedPanel.categoryCounts().totalMessages == 2; }));

    boundedPanel.setActiveFilter(ConsoleFilter::MaterialsAndShaders);
    REQUIRE(textView->toPlainText().contains("old_mat"));
    REQUIRE_FALSE(textView->toPlainText().contains("old_model.lwo"));

    // Fill to capacity (4 entries total) with a second visible material warning
    logger.info() << "Eviction filler info 1";
    logger.warn() << "Could not load material 'textures/evict/new_mat'";

    REQUIRE(QTest::qWaitFor([&] {
      const auto text = textView->toPlainText();
      return boundedPanel.categoryCounts().totalMessages == 4 && text.contains("old_mat")
             && text.contains("new_mat");
    }));

    // Push 2 more mixed entries (6 total) so old_mat & old_model are evicted
    // incrementally while staying filtered to Materials & Shaders
    logger.info() << "Eviction filler info 2";
    logger.warn() << "Could not load model 'models/evict/new_model.lwo'";

    REQUIRE(QTest::qWaitFor([&] {
      const auto text = textView->toPlainText();
      return text.contains("new_mat") && !text.contains("old_mat");
    }));

    const auto& counts = boundedPanel.categoryCounts();
    CHECK(counts.totalMessages == 4);
    CHECK(counts.totalProblems == 2);
    CHECK(
      counts.byCategory[static_cast<size_t>(ConsoleCategory::MaterialsAndShaders)] == 1);
    CHECK(counts.byCategory[static_cast<size_t>(ConsoleCategory::ModelsAndSkins)] == 1);
    CHECK(
      combo->itemText(findFilterComboIndex(*combo, ConsoleFilter::AllMessages))
      == "All Messages (4)");
    CHECK(
      combo->itemText(findFilterComboIndex(*combo, ConsoleFilter::AllWarningsAndErrors))
      == "All Warnings & Errors (2)");
    CHECK(
      combo->itemText(findFilterComboIndex(*combo, ConsoleFilter::MaterialsAndShaders))
      == expectedFilterLabel(ConsoleFilter::MaterialsAndShaders, 1));
    CHECK_FALSE(textView->toPlainText().contains("new_model.lwo"));

    // Push 2 more info messages to evict new_mat incrementally while staying filtered
    logger.info() << "Eviction filler info 3";
    logger.info() << "Eviction filler info 4";

    REQUIRE(QTest::qWaitFor([&] { return textView->toPlainText().isEmpty(); }));
    CHECK(boundedPanel.categoryCounts().totalMessages == 4);
    CHECK(boundedPanel.categoryCounts().totalProblems == 1);
    CHECK(
      boundedPanel.categoryCounts()
        .byCategory[static_cast<size_t>(ConsoleCategory::MaterialsAndShaders)]
      == 0);
    CHECK(
      boundedPanel.categoryCounts()
        .byCategory[static_cast<size_t>(ConsoleCategory::ModelsAndSkins)]
      == 1);
  }

  SECTION("true incremental top-only eviction removes only evicted visible prefix")
  {
    auto boundedPanel = Console{nullptr, 4};
    auto* textView = boundedPanel.findChild<QTextEdit*>();
    REQUIRE(textView != nullptr);

    Logger& logger = boundedPanel;
    logger.warn() << "Could not load material 'textures/inc/mat_first'";
    logger.warn() << "Could not load material 'textures/inc/mat_second'";
    logger.info() << "Incremental filler 1";
    logger.info() << "Incremental filler 2";

    REQUIRE(
      QTest::qWaitFor([&] { return boundedPanel.categoryCounts().totalMessages == 4; }));

    boundedPanel.setActiveFilter(ConsoleFilter::MaterialsAndShaders);
    REQUIRE(textView->document()->blockCount() == 3);
    REQUIRE(textView->toPlainText().contains("mat_first"));
    REQUIRE(textView->toPlainText().contains("mat_second"));

    // One non-matching entry evicts only mat_first (1 of 2 visible blocks)
    logger.info() << "Incremental filler 3";

    REQUIRE(QTest::qWaitFor(
      [&] { return !textView->toPlainText().contains("mat_first"); }));

    CHECK(
      textView->toPlainText() == "Could not load material 'textures/inc/mat_second'\n");
    CHECK(textView->document()->blockCount() == 2);
    CHECK(boundedPanel.categoryCounts().totalMessages == 4);
    CHECK(boundedPanel.categoryCounts().totalProblems == 1);
    CHECK(
      boundedPanel.categoryCounts()
        .byCategory[static_cast<size_t>(ConsoleCategory::MaterialsAndShaders)]
      == 1);
  }

  SECTION("multiline LF, CRLF, CR, U+2029, and U+FDD0/U+FDD1 eviction leaves zero stale blocks")
  {
    auto boundedPanel = Console{nullptr, 2};
    auto* textView = boundedPanel.findChild<QTextEdit*>();
    REQUIRE(textView != nullptr);

    Logger& logger = boundedPanel;
    logger.warn()
      << "Could not load material 'm1'\nline_lf\r\nline_crlf\rline_cr\xE2\x80\xA9line_ps\xEF\xB7\x90\xEF\xB7\x91";
    logger.warn() << "Could not load material 'm2'";

    REQUIRE(
      QTest::qWaitFor([&] { return boundedPanel.categoryCounts().totalMessages == 2; }));

    // 5 normalized blocks for m1 + 1 block for m2 + 1 trailing empty block = 7
    CHECK(textView->document()->blockCount() == 7);

    // Push a 3rd entry to evict m1 incrementally (5 evicted < 6 rendered blocks)
    logger.warn() << "Could not load material 'm3'";

    REQUIRE(
      QTest::qWaitFor([&] { return textView->toPlainText().contains("m3"); }));

    const auto text = textView->toPlainText();
    CHECK_FALSE(text.contains("m1"));
    CHECK_FALSE(text.contains("line_lf"));
    CHECK_FALSE(text.contains("line_crlf"));
    CHECK_FALSE(text.contains("line_cr"));
    CHECK_FALSE(text.contains("line_ps"));
    CHECK(
      text == "Could not load material 'm2'\nCould not load material 'm3'\n");
    CHECK(textView->document()->blockCount() == 3);
  }

  SECTION("maxStoredEntries == 0 stores nothing and does not crash")
  {
    auto zeroPanel = Console{nullptr, 0};
    auto* textView = zeroPanel.findChild<QTextEdit*>();
    REQUIRE(textView != nullptr);

    Logger& logger = zeroPanel;
    logger.info() << "Zero capacity info";
    logger.warn() << "Could not load material 'textures/zero/ignored'";
    logger.error() << "Could not load model 'models/zero/ignored.lwo'";

    QTest::qWait(120);

    CHECK(zeroPanel.categoryCounts() == ConsoleCategoryCounts{});
    CHECK(textView->toPlainText().isEmpty());
  }

  SECTION("single burst larger than maxStoredEntries keeps exact tail and counts")
  {
    auto burstPanel = Console{nullptr, 3};
    auto* textView = burstPanel.findChild<QTextEdit*>();
    REQUIRE(textView != nullptr);

    Logger& logger = burstPanel;
    logger.info() << "Burst dropped_0";
    logger.warn() << "Could not load material 'textures/burst/dropped_1'";
    logger.error() << "Could not load model 'models/burst/dropped_2.lwo'";
    logger.warn() << "Failed to parse shader 'textures/burst/dropped_3'";
    logger.info() << "Burst dropped_4";
    logger.warn() << "Could not load material 'textures/burst/kept_5'";
    logger.info() << "Burst kept_6";
    logger.error() << "Could not load model 'models/burst/kept_7.lwo'";

    REQUIRE(
      QTest::qWaitFor([&] { return textView->toPlainText().contains("kept_7"); }));

    const auto& counts = burstPanel.categoryCounts();
    CHECK(counts.totalMessages == 3);
    CHECK(counts.totalProblems == 2);
    CHECK(
      counts.byCategory[static_cast<size_t>(ConsoleCategory::MaterialsAndShaders)] == 1);
    CHECK(counts.byCategory[static_cast<size_t>(ConsoleCategory::ModelsAndSkins)] == 1);

    const auto text = textView->toPlainText();
    CHECK_FALSE(text.contains("dropped_0"));
    CHECK_FALSE(text.contains("dropped_1"));
    CHECK_FALSE(text.contains("dropped_2"));
    CHECK_FALSE(text.contains("dropped_3"));
    CHECK_FALSE(text.contains("dropped_4"));
    CHECK(text.contains("kept_5"));
    CHECK(text.contains("kept_6"));
    CHECK(text.contains("kept_7"));
    CHECK(textView->document()->blockCount() == 4);
  }

  SECTION("clear drains pending cache so pre-clear messages do not resurrect")
  {
    auto* textView = panel.findChild<QTextEdit*>();
    REQUIRE(textView != nullptr);

    Logger& logger = panel;
    logger.warn() << "Could not load material 'textures/race/ephemeral'";
    panel.clear();

    QTest::qWait(120);

    CHECK(textView->toPlainText().isEmpty());
    CHECK(panel.categoryCounts() == ConsoleCategoryCounts{});
  }

  SECTION("palette change on Console updates text view format colors")
  {
    auto* textView = panel.findChild<QTextEdit*>();
    REQUIRE(textView != nullptr);

    const auto firstFragmentColor = [&]() -> QColor {
      const auto block = textView->document()->begin();
      const auto it = block.begin();
      return it.atEnd() ? QColor{} : it.fragment().charFormat().foreground().color();
    };

    Logger& logger = panel;
    logger.warn() << "Could not load material 'textures/palette/test'";
    REQUIRE(QTest::qWaitFor([&] { return panel.categoryCounts().totalMessages == 1; }));

    auto darkPalette = panel.palette();
    darkPalette.setColor(QPalette::Base, QColor{30, 30, 30});
    panel.setPalette(darkPalette);
    CHECK(QTest::qWaitFor([&] { return firstFragmentColor() == QColor{245, 190, 65}; }));

    auto lightPalette = panel.palette();
    lightPalette.setColor(QPalette::Base, QColor{218, 210, 194});
    panel.setPalette(lightPalette);
    CHECK(QTest::qWaitFor([&] { return firstFragmentColor() == QColor{122, 69, 0}; }));
  }
}

} // namespace tb::ui
