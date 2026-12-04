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
};

} // namespace render
} // namespace tb
