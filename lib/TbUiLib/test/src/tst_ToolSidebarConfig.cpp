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

#include "ui/CatchConfig.h"
#include "ui/ToolSidebarConfig.h"

#include <catch2/catch_test_macros.hpp>

namespace tb::ui
{

TEST_CASE("ToolSidebarConfig")
{
  SECTION("defaultToolSidebarLayout has 3 islands and topToolbarPanelIds matches moved panels")
  {
    const auto def = defaultToolSidebarLayout();
    REQUIRE(def.islands.size() == 3u);
    CHECK(
      def.islands[0]
      == std::vector<QString>{
        QStringLiteral("Terrain"),
        QStringLiteral("Prefabs"),
        QStringLiteral("EntityInspector"),
        QString::fromLatin1(EntityEditorSidebarEntryId),
      });
    CHECK(
      def.islands[1]
      == std::vector<QString>{
        QStringLiteral("FaceInspector"),
        QStringLiteral("HotspotInspector"),
        QString::fromLatin1(TextureDocSidebarEntryId),
      });
    CHECK(
      def.islands[2]
      == std::vector<QString>{
        QStringLiteral("LightEditor"),
        QStringLiteral("AAS"),
      });

    CHECK(isTopToolbarPanelId(QStringLiteral("MapInspector")));
#ifdef TB_ENABLE_LIT_PREVIEW
    CHECK(isTopToolbarPanelId(QStringLiteral("LitPreview")));
#else
    CHECK_FALSE(isTopToolbarPanelId(QStringLiteral("LitPreview")));
#endif
    CHECK(isTopToolbarPanelId(QStringLiteral("Issues")));
    CHECK(isTopToolbarPanelId(QStringLiteral("Console")));
    CHECK_FALSE(isTopToolbarPanelId(QStringLiteral("Terrain")));
    CHECK_FALSE(isTopToolbarPanelId(QStringLiteral("EntityInspector")));
  }

  SECTION("parseToolSidebarLayout and serializeToolSidebarLayout handle valid and corrupt inputs")
  {
    const auto custom = ToolSidebarLayoutConfig{{
      {QStringLiteral("AAS"), QStringLiteral("Terrain")},
      {QStringLiteral("Prefabs")},
    }};
    const auto json = serializeToolSidebarLayout(custom);
    CHECK(parseToolSidebarLayout(json) == custom);

    // Empty, malformed, non-object, empty islands -> fallback to default
    CHECK(parseToolSidebarLayout("") == defaultToolSidebarLayout());
    CHECK(parseToolSidebarLayout("{not json") == defaultToolSidebarLayout());
    CHECK(parseToolSidebarLayout("[]") == defaultToolSidebarLayout());
    CHECK(parseToolSidebarLayout(R"({"version":1,"islands":[]})") == defaultToolSidebarLayout());
    CHECK(
      parseToolSidebarLayout(R"({"version":1,"islands":[[], [""], ["  "]]})")
      == defaultToolSidebarLayout());

    // Duplicate IDs and whitespace trimmed
    const auto deduped = parseToolSidebarLayout(
      R"({"version":1,"islands":[[" Terrain ","Terrain","Prefabs"],[],["Prefabs","AAS"]]})");
    CHECK(
      deduped
      == ToolSidebarLayoutConfig{{
        {QStringLiteral("Terrain"), QStringLiteral("Prefabs")},
        {QStringLiteral("AAS")},
      }});
  }

  SECTION("reconcileToolSidebarLayout drops stale IDs, prunes empties, and appends new IDs")
  {
    const auto saved = ToolSidebarLayoutConfig{{
      {QStringLiteral("Stale1")},
      {QStringLiteral("Prefabs"), QStringLiteral("Stale2"), QStringLiteral("Terrain")},
    }};
    const auto registered = std::vector<QString>{
      QStringLiteral("Terrain"),
      QStringLiteral("Prefabs"),
      QStringLiteral("NewPanel"),
    };
    const auto reconciled = reconcileToolSidebarLayout(saved, registered);
    CHECK(
      reconciled
      == ToolSidebarLayoutConfig{{
        {QStringLiteral("Prefabs"), QStringLiteral("Terrain"), QStringLiteral("NewPanel")},
      }});
  }

  SECTION("reconcileToolSidebarLayout anchors EntityEditor right after EntityInspector")
  {
    const auto saved = ToolSidebarLayoutConfig{{
      {QStringLiteral("Terrain"), QStringLiteral("Prefabs"), QStringLiteral("EntityInspector")},
      {QStringLiteral("FaceInspector"), QStringLiteral("HotspotInspector")},
      {QStringLiteral("LightEditor"), QStringLiteral("AAS")},
    }};
    const auto registered = std::vector<QString>{
      QStringLiteral("Terrain"),
      QStringLiteral("Prefabs"),
      QStringLiteral("EntityInspector"),
      QString::fromLatin1(EntityEditorSidebarEntryId),
      QStringLiteral("FaceInspector"),
      QStringLiteral("HotspotInspector"),
      QStringLiteral("LightEditor"),
      QStringLiteral("AAS"),
    };
    const auto reconciled = reconcileToolSidebarLayout(saved, registered);
    CHECK(
      reconciled
      == ToolSidebarLayoutConfig{{
        {QStringLiteral("Terrain"),
         QStringLiteral("Prefabs"),
         QStringLiteral("EntityInspector"),
         QString::fromLatin1(EntityEditorSidebarEntryId)},
        {QStringLiteral("FaceInspector"), QStringLiteral("HotspotInspector")},
        {QStringLiteral("LightEditor"), QStringLiteral("AAS")},
      }});
  }

  SECTION("moveToolSidebarEntry handles backward, forward, self, cross-island, and pruning")
  {
    const auto base = ToolSidebarLayoutConfig{{
      {QStringLiteral("A"), QStringLiteral("B"), QStringLiteral("C")},
      {QStringLiteral("D")},
    }};

    // Backward within same island (C -> slot 0)
    CHECK(
      moveToolSidebarEntry(base, QStringLiteral("C"), 0u, 0u)
      == ToolSidebarLayoutConfig{{
        {QStringLiteral("C"), QStringLiteral("A"), QStringLiteral("B")},
        {QStringLiteral("D")},
      }});

    // Forward within same island using pre-removal gap slot (A -> slot 2 puts A after B)
    CHECK(
      moveToolSidebarEntry(base, QStringLiteral("A"), 0u, 2u)
      == ToolSidebarLayoutConfig{{
        {QStringLiteral("B"), QStringLiteral("A"), QStringLiteral("C")},
        {QStringLiteral("D")},
      }});

    // Self-drop (A -> slot 0 or slot 1) is a no-op
    CHECK(moveToolSidebarEntry(base, QStringLiteral("A"), 0u, 0u) == base);
    CHECK(moveToolSidebarEntry(base, QStringLiteral("A"), 0u, 1u) == base);

    // Cross-island move pruning empty source island
    CHECK(
      moveToolSidebarEntry(base, QStringLiteral("D"), 0u, 1u)
      == ToolSidebarLayoutConfig{{
        {QStringLiteral("A"), QStringLiteral("D"), QStringLiteral("B"), QStringLiteral("C")},
      }});
  }

  SECTION("moveToolSidebarEntryToNewIsland handles 1-item islands and boundary indices")
  {
    const auto base = ToolSidebarLayoutConfig{{
      {QStringLiteral("A")},
      {QStringLiteral("B"), QStringLiteral("C")},
    }};

    // Moving sole item A to index 0 or 1 stays at index 0
    CHECK(moveToolSidebarEntryToNewIsland(base, QStringLiteral("A"), 0u) == base);
    CHECK(moveToolSidebarEntryToNewIsland(base, QStringLiteral("A"), 1u) == base);

    // Moving sole item A to end (index 2) moves its island after {B, C}
    CHECK(
      moveToolSidebarEntryToNewIsland(base, QStringLiteral("A"), 2u)
      == ToolSidebarLayoutConfig{{
        {QStringLiteral("B"), QStringLiteral("C")},
        {QStringLiteral("A")},
      }});

    // Splitting B out of {B, C} to index 0
    CHECK(
      moveToolSidebarEntryToNewIsland(base, QStringLiteral("B"), 0u)
      == ToolSidebarLayoutConfig{{
        {QStringLiteral("B")},
        {QStringLiteral("A")},
        {QStringLiteral("C")},
      }});
  }

  SECTION("reconcileToolSidebarLayout recovers 3-island default when saved IDs are disjoint")
  {
    const auto disjointSaved = ToolSidebarLayoutConfig{{
      {QStringLiteral("UnknownA")},
      {QStringLiteral("UnknownB")},
    }};
    const auto catalog = defaultToolSidebarEntryCatalog();
    auto allDefaultIds = std::vector<QString>{};
    for (const auto& meta : catalog)
    {
      allDefaultIds.push_back(meta.id);
    }
    CHECK(
      reconcileToolSidebarLayout(disjointSaved, allDefaultIds)
      == defaultToolSidebarLayout());
  }

  SECTION("computeTopToolbarViewportSpacerWidth handles exact alignment, overflow, and clamping")
  {
    // Exact alignment when room permits: viewport at 400, left ends at 250 -> 150
    CHECK(
      computeTopToolbarViewportSpacerWidth(400, 1200, 250, false, 160, 4, 4) == 150);
    // Viewport left already behind left content -> 0
    CHECK(computeTopToolbarViewportSpacerWidth(200, 1200, 250, false, 160, 4, 4) == 0);
    // Any left overflow collapses spacer to 0
    CHECK(computeTopToolbarViewportSpacerWidth(400, 1200, 250, true, 160, 4, 4) == 0);
    // Narrow toolbar clamps spacer so right group is never pushed offscreen
    CHECK(
      computeTopToolbarViewportSpacerWidth(500, 600, 250, false, 200, 4, 4)
      == (600 - 250 - 4 - 200 - 4 - 2));
    // Zero width or empty left content -> 0
    CHECK(computeTopToolbarViewportSpacerWidth(400, 0, 250, false, 160, 4, 4) == 0);
    CHECK(computeTopToolbarViewportSpacerWidth(400, 1200, 0, false, 160, 4, 4) == 0);
  }

  SECTION("ToolSidebarLayoutConfig hiddenIds round-trip and reconciliation")
  {
    auto layout = defaultToolSidebarLayout();
    CHECK_FALSE(isToolSidebarEntryHidden(layout, QStringLiteral("AAS")));
    layout = setToolSidebarEntryHidden(std::move(layout), QStringLiteral("AAS"), true);
    CHECK(isToolSidebarEntryHidden(layout, QStringLiteral("AAS")));

    const auto json = serializeToolSidebarLayout(layout);
    const auto parsed = parseToolSidebarLayout(json);
    CHECK(parsed == layout);
    CHECK(isToolSidebarEntryHidden(parsed, QStringLiteral("AAS")));

    // Reconcile drops unknown hidden IDs
    auto withStale = setToolSidebarEntryHidden(parsed, QStringLiteral("NonExistent"), true);
    const auto reconciled = reconcileToolSidebarLayout(
      withStale, {QStringLiteral("Terrain"), QStringLiteral("AAS")});
    CHECK(isToolSidebarEntryHidden(reconciled, QStringLiteral("AAS")));
    CHECK_FALSE(isToolSidebarEntryHidden(reconciled, QStringLiteral("NonExistent")));
  }

  SECTION("TopToolbarLayoutConfig defaults, serialization, reorder, and hide")
  {
    const auto def = defaultTopToolbarLayout();
    CHECK_FALSE(def.order.empty());
    CHECK_FALSE(isTopToolbarEntryHidden(def, QStringLiteral("default_tool")));
    CHECK_FALSE(isTopToolbarEntryHidden(def, QStringLiteral("brush_tool")));
    CHECK(isTopToolbarEntryHidden(def, QStringLiteral("sweep_tool")));

    auto custom = setTopToolbarEntryHidden(def, QStringLiteral("sweep_tool"), false);
    custom = moveTopToolbarEntry(std::move(custom), QStringLiteral("sweep_tool"), 1u);
    CHECK(custom.order[1] == QStringLiteral("sweep_tool"));
    CHECK_FALSE(isTopToolbarEntryHidden(custom, QStringLiteral("sweep_tool")));

    const auto json = serializeTopToolbarLayout(custom);
    CHECK(parseTopToolbarLayout(json) == custom);
    CHECK(parseTopToolbarLayout("") == def);
    CHECK(parseTopToolbarLayout("{bad") == def);

    // Toggling a default-hidden entry ON then OFF preserves canonical equality with defaults
    auto roundTrip = setTopToolbarEntryHidden(def, QStringLiteral("sweep_tool"), false);
    roundTrip = setTopToolbarEntryHidden(std::move(roundTrip), QStringLiteral("sweep_tool"), true);
    CHECK(roundTrip == def);
  }
}

} // namespace tb::ui
