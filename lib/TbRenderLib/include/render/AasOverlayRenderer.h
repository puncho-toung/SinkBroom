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

#pragma once

#include "base/Color.h"
#include "gl/VertexArray.h"

#include "vm/vec.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace tb
{
namespace mdl
{
class AasOverlay;
} // namespace mdl

namespace render
{
class RenderBatch;
class RenderContext;

/** An area's colour: RGBA bytes; alpha 0 hides the area. */
using AasRgba = vm::vec<uint8_t, 4>;

enum class AasColorMode
{
  Component,
  OutDegree,
  AreaId,
  Layer,
  Flags,
  Size,
  Cluster,
};

/** The colour modes in the panel's order, with their names. */
std::vector<std::pair<AasColorMode, std::string>> aasColorModes();

/** What the panel shows: the colour mode and the filters that hide areas. */
struct AasColorOptions
{
  AasColorMode mode = AasColorMode::Component;
  // components under every non-fly reach instead of the walking monsters' walk + air
  bool everyReach = false;
  std::optional<float> zMin; // height band on the floor's mid height
  std::optional<float> zMax;
  std::optional<int32_t> cluster; // only this cluster's areas
  uint32_t area = 0;              // only this area (0: every area)
};

/** One colour per area (index = area number) for the given options. */
std::vector<AasRgba> aasAreaColors(
  const mdl::AasOverlay& overlay, const AasColorOptions& options);

/** The colour a problem of the given level is marked with. */
AasRgba aasProblemColor(int32_t level);

/** The colour a reach of the given travel type is drawn with. */
AasRgba aasReachColor(uint32_t type);

struct AasOverlayStyle
{
  float alpha = 0.5f; // of the floor fills
  Color edgeColor = RgbaF{0.0f, 0.0f, 0.0f, 0.5f};
  bool showEdges = true;
  bool showReaches = true;     // ledge drops, jumps, ladders ... as arrows near the focus
  float reachRadius = 2048.0f; // around the focus
  float filterRadius = 0.0f; // > 0: only the floors within this XY distance of the focus
  bool everyReach = false;   // the components the arrows into traps are judged by
  bool showProblems = true;
};

/**
 * Phase 2C H4: the brushes a Delete or a Merge would write, as the AAS panel previews
 * them before the write (the ghost): each face a convex polygon in map coordinates; the
 * floors the next compile should remove or make, outlined; places the panel names (the
 * largest lift, a refusal, a warning), marked with a post.
 */
struct AasGhost
{
  enum class Kind
  {
    Delete,
    Merge,
  };
  Kind kind = Kind::Delete;
  std::vector<std::vector<vm::vec3f>> faces;
  std::vector<std::vector<vm::vec3f>> floors;
  std::vector<vm::vec3f> marks;
};

/**
 * Phase 2C H4: polygons as the renderer draws them: three points a triangle (a fan a
 * polygon) and two points a line (a loop a polygon).
 */
struct AasPolygonMesh
{
  std::vector<vm::vec3f> triangles;
  std::vector<vm::vec3f> lines;
};

/**
 * Phase 2C H4: the floor polygons of the given areas (numbers out of range or without a
 * floor are skipped), lifted by the given height.
 */
AasPolygonMesh aasAreaFloorMesh(
  const mdl::AasOverlay& overlay, const std::vector<uint32_t>& areas, float lift);

/** Phase 2C H4: convex polygons (fewer than three points are skipped). */
AasPolygonMesh aasPolygonMesh(const std::vector<std::vector<vm::vec3f>>& polygons);

/**
 * Draws one AAS overlay (Phase 2C K5) in every map view: the floors filled in their
 * areas' colours, in vertex buffers per 4,096 x 4,096 cell of the overlay culled against
 * the camera's frustum, as TerrainRenderer culls its tiles; the special reaches near the
 * 3D camera as arrows; the problems as markers; the area under the crosshair outlined. A
 * colour or filter change rebuilds the floor buffers from the overlay (no CPU copy is
 * kept); a cell is built when it is first seen. Owned by the document while the AAS panel
 * has an overlay loaded; without one nothing is drawn and nothing costs.
 */
class AasOverlayRenderer
{
public:
  struct Stats
  {
    uint64_t chunksBuilt = 0;
    uint64_t reachBuilds = 0;
    size_t vertexBytes = 0; // of the buffers built now
    // Phase 2C H4: the selection's and the ghost's builds, the last one's time
    uint64_t selectionBuilds = 0;
    double selectionMilliseconds = 0.0;
    size_t selectionVertices = 0;
    uint64_t ghostBuilds = 0;
    double ghostMilliseconds = 0.0;
  };

private:
public:
  /**
   * A cell's shown floors: their polygons' vertices one after the other (P3 C4ub), drawn
   * through two index buffers, triangles for the fills and lines for the edges.
   */
  struct ChunkDraw;

private:
  struct Chunk
  {
    bool built = false;
    std::shared_ptr<ChunkDraw> draw; // null: nothing shown in the cell
  };

  std::shared_ptr<const mdl::AasOverlay> m_overlay;
  std::vector<AasRgba> m_colors;
  AasOverlayStyle m_style;
  std::vector<Chunk> m_chunks;

  std::optional<vm::vec3f> m_focus;
  std::optional<vm::vec3f> m_filterFocus; // where the radius filter was last applied
  std::optional<vm::vec3f> m_reachFocus;  // where the arrows were last built
  gl::VertexArray m_reaches;
  bool m_reachesValid = false;

  gl::VertexArray m_markers;
  bool m_markersValid = false;
  int m_selectedProblem = -1;

  uint32_t m_highlightedArea = 0;
  gl::VertexArray m_highlight;
  bool m_highlightValid = false;

  // Phase 2C H3: the edge the AAS panel names, and the one a click would pick now
  std::optional<std::pair<vm::vec3f, vm::vec3f>> m_pickedEdge;
  std::optional<std::pair<vm::vec3f, vm::vec3f>> m_hoverEdge;
  gl::VertexArray m_edgeMarks;
  bool m_edgeMarksValid = false;

  // Phase 2C H4: the AAS panel's selected areas (ascending), the area under the mouse in
  // the area pick mode, and the ghost of the brushes a Delete or a Merge would write
  std::vector<uint32_t> m_selectedAreas;
  gl::VertexArray m_selectionFills;
  gl::VertexArray m_selectionLines;
  bool m_selectionValid = false;
  uint32_t m_hoverArea = 0;
  gl::VertexArray m_hover;
  bool m_hoverValid = false;
  std::shared_ptr<const AasGhost> m_ghost; // H4 fix 1: the panel's, not a copy
  gl::VertexArray m_ghostFills;
  gl::VertexArray m_ghostLines;
  bool m_ghostValid = false;

  Stats m_stats;

public:
  explicit AasOverlayRenderer(std::shared_ptr<const mdl::AasOverlay> overlay);
  ~AasOverlayRenderer();

  const mdl::AasOverlay& overlay() const;
  const std::shared_ptr<const mdl::AasOverlay>& sharedOverlay() const;

  /** One colour per area (index = area number); alpha 0 hides it. */
  void setAreaColors(std::vector<AasRgba> colors);
  void setStyle(const AasOverlayStyle& style);
  const AasOverlayStyle& style() const;
  /**
   * The 3D camera's position: the radius filter and the arrows are taken around it. A
   * move shorter than an eighth of the radius keeps the buffers.
   */
  void setFocus(const vm::vec3f& focus);
  void setHighlightedArea(uint32_t area);
  void setSelectedProblem(int index);
  /**
   * Phase 2C H3: the picked floor edge (drawn thick over everything) and the edge under
   * the mouse in the edge pick mode (drawn thin); nullopt: none. True if it changed.
   */
  bool setPickedEdge(std::optional<std::pair<vm::vec3f, vm::vec3f>> edge);
  bool setHoverEdge(std::optional<std::pair<vm::vec3f, vm::vec3f>> edge);
  /**
   * Phase 2C H4: the areas the AAS panel holds selected: their floors filled and outlined
   * in the selection colour over the type colours in every view, whatever the colour
   * filters hide, the outline dimmed through walls; built again only when the set
   * changes.
   */
  void setSelectedAreas(std::vector<uint32_t> areas);
  const std::vector<uint32_t>& selectedAreas() const;
  /** Phase 2C H4: the area under the mouse in the pick mode (0: none); true if changed. */
  bool setHoverArea(uint32_t area);
  uint32_t hoverArea() const;
  /**
   * Phase 2C H4: the ghost of the brushes a Delete (red) or a Merge (blue) would write:
   * translucent faces and their edges, the edges dimmed through walls; null: none. H4
   * fix 1: held, not copied (the AAS panel keeps the same ghost for its plan).
   */
  void setGhost(std::shared_ptr<const AasGhost> ghost);
  const std::shared_ptr<const AasGhost>& ghost() const;
  /** Whether the floor is drawn now (its area's colour and the radius filter). */
  bool floorShown(uint32_t floorIndex) const;

  void render(RenderContext& renderContext, RenderBatch& renderBatch);

  const Stats& stats() const;

private:
  void invalidateChunks();
  void buildChunk(size_t index);
  void buildReaches();
  void buildMarkers();
  void buildHighlight();
  void buildEdgeMarks();
  void buildSelection(); // Phase 2C H4
  void buildHover();
  void buildGhost();
};

} // namespace render
} // namespace tb
