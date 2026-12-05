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

#include "render/AasOverlayRenderer.h"

#include "gl/ActiveShader.h"
#include "gl/Camera.h"
#include "gl/GlInterface.h"
#include "gl/GlUtils.h"
#include "gl/IndexArray.h"
#include "gl/PrimType.h"
#include "gl/ShaderManager.h"
#include "gl/Shaders.h"
#include "gl/VertexAttributeType.h"
#include "gl/VertexType.h"
#include "mdl/AasOverlay.h"
#include "render/RenderBatch.h"
#include "render/RenderContext.h"
#include "render/Renderable.h"

#include "kd/contracts.h"

#include "vm/bbox.h"
#include "vm/plane.h"
#include "vm/vec.h"

#include <algorithm>
#include <chrono>
#include <initializer_list>
#include <cmath>
#include <utility>

namespace tb::render
{
namespace
{

using C4ub = gl::GLVertexAttributeColor<GL_UNSIGNED_BYTE, 4>;
using ColorVertex = gl::GLVertex<gl::VertexAttributeTypes::P3, C4ub>;
using PosVertex = gl::VertexTypes::P3::Vertex;

// floors are drawn this far above the AAS floor (which lies on the brush faces), so the
// fills do not fight the faces' depth
constexpr float FloorLift = 1.0f;
constexpr float HighlightLift = 2.0f;
// Phase 2C H4: the selected areas' fill above the type colours' (fills write no depth)
constexpr float SelectionLift = 1.5f;

AasRgba rgba(const int r, const int g, const int b, const int a = 255)
{
  return AasRgba{uint8_t(r), uint8_t(g), uint8_t(b), uint8_t(a)};
}

/** A colour from a hue in [0, 1) at full saturation: the palettes of ids. */
AasRgba hueColor(const float hue, const float value = 0.9f)
{
  const auto h = (hue - std::floor(hue)) * 6.0f;
  const auto i = int(h);
  const auto f = h - float(i);
  const auto s = 0.75f;
  const auto p = value * (1.0f - s);
  const auto q = value * (1.0f - s * f);
  const auto t = value * (1.0f - s * (1.0f - f));
  auto r = 0.0f, g = 0.0f, b = 0.0f;
  switch (i % 6)
  {
  case 0:
    r = value, g = t, b = p;
    break;
  case 1:
    r = q, g = value, b = p;
    break;
  case 2:
    r = p, g = value, b = t;
    break;
  case 3:
    r = p, g = q, b = value;
    break;
  case 4:
    r = t, g = p, b = value;
    break;
  default:
    r = value, g = p, b = q;
    break;
  }
  return rgba(int(r * 255.0f), int(g * 255.0f), int(b * 255.0f));
}

/** Neighbouring ids get far-apart hues (the golden ratio). */
AasRgba idColor(const uint64_t id)
{
  const auto hue = float(std::fmod(double(id) * 0.6180339887498949, 1.0));
  return hueColor(hue, 0.75f + 0.2f * float(id % 3) / 2.0f);
}

/** Blue (0) over green and yellow to red (1). */
AasRgba heatColor(const float t)
{
  const auto x = std::clamp(t, 0.0f, 1.0f);
  return hueColor((1.0f - x) * 0.66f, 0.95f);
}

mdl::AasComponentClass areaClass(const mdl::AasOverlayArea& area, const bool everyReach)
{
  return everyReach ? area.clsAll : area.cls;
}

/**
 * K5 fix2, one legend with the game's mode 5: main green (soft here, so the brushes stay
 * readable), entry only yellow, trap blue, island red.
 */
AasRgba classColor(const mdl::AasComponentClass cls)
{
  switch (cls)
  {
  case mdl::AasComponentClass::Main:
    return rgba(110, 160, 110);
  case mdl::AasComponentClass::Trap:
    return rgba(30, 144, 255);
  case mdl::AasComponentClass::EntryOnly:
    return rgba(230, 220, 40);
  case mdl::AasComponentClass::Island:
    return rgba(230, 40, 40);
  case mdl::AasComponentClass::None:
    break;
  }
  return rgba(70, 70, 90);
}

AasRgba areaColor(
  const mdl::AasOverlay& overlay, const uint32_t index, const AasColorOptions& options)
{
  const auto& area = overlay.areas[index];
  switch (options.mode)
  {
  case AasColorMode::Component:
    return classColor(areaClass(area, options.everyReach));
  case AasColorMode::OutDegree: {
    // the warning sits at 90 % of the 4,096 cap (3,686): above it magenta
    if (area.out >= 3686)
    {
      return rgba(255, 0, 255);
    }
    return heatColor(float(area.out) / 3686.0f);
  }
  case AasColorMode::AreaId:
    return idColor(index);
  case AasColorMode::Layer:
    return area.layer == 0 ? rgba(120, 190, 120) : idColor(area.layer * 7 + 3);
  case AasColorMode::Flags: {
    using namespace mdl::AasBits;
    if (area.flags & AreaLadder)
    {
      return rgba(0, 220, 220);
    }
    if (area.flags & AreaLiquid || area.contents & ContentsWater)
    {
      return rgba(40, 90, 255);
    }
    if (area.flags & AreaCrouch)
    {
      return rgba(170, 60, 230);
    }
    if (area.flags & AreaLedge)
    {
      return rgba(255, 140, 0);
    }
    if (area.flags & AreaGap)
    {
      return rgba(230, 220, 40);
    }
    return rgba(150, 150, 150);
  }
  case AasColorMode::Size: {
    // slivers red
    if (area.floor < 64.0f)
    {
      return rgba(230, 40, 40);
    }
    if (area.floor < 256.0f)
    {
      return rgba(255, 140, 0);
    }
    if (area.floor < 1024.0f)
    {
      return rgba(230, 220, 40);
    }
    return heatColor(0.0f);
  }
  case AasColorMode::Cluster:
    if (area.cluster < 0 || area.contents & mdl::AasBits::ContentsClusterPortal)
    {
      return rgba(255, 255, 255);
    }
    return idColor(uint64_t(area.cluster) + 11);
  }
  return rgba(150, 150, 150);
}

bool areaPassesFilters(
  const mdl::AasOverlayArea& area, const uint32_t index, const AasColorOptions& options)
{
  if (options.area != 0 && index != options.area)
  {
    return false;
  }
  if (options.cluster && area.cluster != *options.cluster)
  {
    return false;
  }
  const auto z = 0.5f * (area.zmin + area.zmax);
  if (options.zMin && z < *options.zMin)
  {
    return false;
  }
  if (options.zMax && z > *options.zMax)
  {
    return false;
  }
  return true;
}

/** The camera's culling planes: the four sides, and in 3D views the far plane (normals
 * out). */
struct Culling
{
  vm::plane3f planes[5];
  size_t count = 4;

  Culling(const gl::Camera& camera, const bool farPlane)
  {
    camera.frustumPlanes(planes[0], planes[1], planes[2], planes[3]);
    if (farPlane)
    {
      planes[4] = vm::plane3f{
        camera.position() + camera.direction() * camera.farPlane(), camera.direction()};
      count = 5;
    }
  }

  /** True if the bounds lie wholly outside one of the planes. */
  bool culled(const vm::bbox3f& bounds) const
  {
    for (size_t i = 0; i < count; ++i)
    {
      const auto& plane = planes[i];
      const auto corner = vm::vec3f{
        plane.normal.x() > 0.0f ? bounds.min.x() : bounds.max.x(),
        plane.normal.y() > 0.0f ? bounds.min.y() : bounds.max.y(),
        plane.normal.z() > 0.0f ? bounds.min.z() : bounds.max.z()};
      if (plane.point_distance(corner) > 0.0f)
      {
        return true;
      }
    }
    return false;
  }
};

float xyDistance(const vm::vec3f& a, const vm::vec3f& b)
{
  const auto dx = a.x() - b.x();
  const auto dy = a.y() - b.y();
  return std::sqrt(dx * dx + dy * dy);
}

/** The XY distance from a point to a box, 0 inside. */
float xyDistance(const vm::bbox3f& box, const vm::vec3f& p)
{
  const auto dx = std::max({box.min.x() - p.x(), 0.0f, p.x() - box.max.x()});
  const auto dy = std::max({box.min.y() - p.y(), 0.0f, p.y() - box.max.y()});
  return std::sqrt(dx * dx + dy * dy);
}

void addArrow(
  std::vector<ColorVertex>& vertices,
  const vm::vec3f& start,
  const vm::vec3f& end,
  const AasRgba& color)
{
  const auto delta = end - start;
  const auto length = vm::length(delta);
  if (length < 0.01f)
  {
    return;
  }
  const auto dir = delta / length;
  auto side = vm::cross(dir, vm::vec3f{0.0f, 0.0f, 1.0f});
  if (vm::squared_length(side) < 0.0001f)
  {
    side = vm::vec3f{1.0f, 0.0f, 0.0f};
  }
  side = vm::normalize(side);
  const auto head = std::min(16.0f, length / 3.0f);
  const auto back = end - dir * head;
  vertices.emplace_back(start, color);
  vertices.emplace_back(end, color);
  vertices.emplace_back(end, color);
  vertices.emplace_back(back + side * (head * 0.5f), color);
  vertices.emplace_back(end, color);
  vertices.emplace_back(back - side * (head * 0.5f), color);
}

/** The overlay's buffers for one view and frame: one shader set-up a pass. */
class AasOverlayBatch : public DirectRenderable
{
public:
  std::vector<std::shared_ptr<AasOverlayRenderer::ChunkDraw>> chunks;
  gl::VertexArray reaches;
  gl::VertexArray markers;
  gl::VertexArray highlight;
  gl::VertexArray edgeMarks; // Phase 2C H3
  // Phase 2C H4: the selected areas, the area under the mouse, the ghost brushes
  gl::VertexArray selectionFills;
  gl::VertexArray selectionLines;
  gl::VertexArray hover;
  gl::VertexArray ghostFills;
  gl::VertexArray ghostLines;
  Color edgeColor;
  bool edges = true;

  void prepare(gl::Gl& gl, gl::VboManager& vboManager) override;
  void render(RenderContext& renderContext) override;
};

} // namespace

struct AasOverlayRenderer::ChunkDraw
{
  gl::VertexArray vertices;
  gl::IndexArray fills; // triangles, a fan a floor
  size_t fillCount = 0;
  gl::IndexArray edges; // lines, a loop a floor
  size_t edgeCount = 0;
};

namespace
{

void AasOverlayBatch::prepare(gl::Gl& gl, gl::VboManager& vboManager)
{
  for (auto& chunk : chunks)
  {
    chunk->vertices.prepare(gl, vboManager);
    chunk->fills.prepare(gl, vboManager);
    if (edges)
    {
      chunk->edges.prepare(gl, vboManager);
    }
  }
  reaches.prepare(gl, vboManager);
  markers.prepare(gl, vboManager);
  highlight.prepare(gl, vboManager);
  edgeMarks.prepare(gl, vboManager);
  selectionFills.prepare(gl, vboManager);
  selectionLines.prepare(gl, vboManager);
  hover.prepare(gl, vboManager);
  ghostFills.prepare(gl, vboManager);
  ghostLines.prepare(gl, vboManager);
}

void AasOverlayBatch::render(RenderContext& renderContext)
{
  auto& gl = renderContext.gl();
  const auto dpi = renderContext.dpiScale();

  gl.pushAttrib(GL_POLYGON_BIT);
  gl.disable(GL_CULL_FACE);
  gl.polygonMode(GL_FRONT_AND_BACK, GL_FILL);

  // translucent fills: no depth writes, so the faces behind them and the other fills
  // show through
  if (!chunks.empty())
  {
    auto shader =
      gl::ActiveShader{gl, renderContext.shaderManager(), gl::Shaders::VaryingPCShader};
    shader.set("ApplyTinting", false);
    gl.depthMask(GL_FALSE);
    for (auto& chunk : chunks)
    {
      if (chunk->vertices.setup(gl, shader.program()))
      {
        if (chunk->fills.setup(gl))
        {
          chunk->fills.render(gl, gl::PrimType::Triangles, 0, chunk->fillCount);
          chunk->fills.cleanup(gl);
        }
        chunk->vertices.cleanup(gl, shader.program());
      }
    }
    gl.depthMask(GL_TRUE);
  }

  // the edges from the same buffers, in one colour
  if (edges && !chunks.empty())
  {
    auto shader = gl::ActiveShader{
      gl, renderContext.shaderManager(), gl::Shaders::VaryingPUniformCShader};
    shader.set("ApplyTinting", false);
    shader.set("Color", edgeColor);
    gl.lineWidth(dpi);
    for (auto& chunk : chunks)
    {
      if (chunk->vertices.setup(gl, shader.program()))
      {
        if (chunk->edges.setup(gl))
        {
          chunk->edges.render(gl, gl::PrimType::Lines, 0, chunk->edgeCount);
          chunk->edges.cleanup(gl);
        }
        chunk->vertices.cleanup(gl, shader.program());
      }
    }
  }

  {
    auto shader =
      gl::ActiveShader{gl, renderContext.shaderManager(), gl::Shaders::VaryingPCShader};
    shader.set("ApplyTinting", false);
    gl.lineWidth(2.0f * dpi);
    if (reaches.setup(gl, shader.program()))
    {
      reaches.render(gl, gl::PrimType::Lines);
      reaches.cleanup(gl, shader.program());
    }
    // the markers show through walls dimmed (as the trace's hidden part), then in full
    if (markers.setup(gl, shader.program()))
    {
      gl.disable(GL_DEPTH_TEST);
      shader.set("ApplyTinting", true);
      // VaryingPC.fragsh doubles rgb x tint x tint alpha: 0.5 x 0.35 x 2 = 0.35
      shader.set("TintColor", Color{RgbaF{0.5f, 0.5f, 0.5f, 0.35f}});
      markers.render(gl, gl::PrimType::Lines);
      gl.enable(GL_DEPTH_TEST);
      shader.set("ApplyTinting", false);
      markers.render(gl, gl::PrimType::Lines);
      markers.cleanup(gl, shader.program());
    }
  }

  // Phase 2C H4: the selected areas over the type colours, then the ghost brushes: the
  // faces translucent (no depth writes), the lines dimmed through walls, then in full
  {
    auto shader =
      gl::ActiveShader{gl, renderContext.shaderManager(), gl::Shaders::VaryingPCShader};
    shader.set("ApplyTinting", false);
    gl.lineWidth(2.0f * dpi);
    for (const auto& [fills, lines] :
         std::initializer_list<std::pair<gl::VertexArray*, gl::VertexArray*>>{
           {&selectionFills, &selectionLines},
           {&ghostFills, &ghostLines},
         })
    {
      if (fills->setup(gl, shader.program()))
      {
        gl.depthMask(GL_FALSE);
        fills->render(gl, gl::PrimType::Triangles);
        gl.depthMask(GL_TRUE);
        fills->cleanup(gl, shader.program());
      }
      if (lines->setup(gl, shader.program()))
      {
        gl.disable(GL_DEPTH_TEST);
        shader.set("ApplyTinting", true);
        // as the markers: VaryingPC.fragsh doubles rgb x tint x tint alpha
        shader.set("TintColor", Color{RgbaF{0.5f, 0.5f, 0.5f, 0.35f}});
        lines->render(gl, gl::PrimType::Lines);
        gl.enable(GL_DEPTH_TEST);
        shader.set("ApplyTinting", false);
        lines->render(gl, gl::PrimType::Lines);
        lines->cleanup(gl, shader.program());
      }
    }
  }

  {
    auto shader = gl::ActiveShader{
      gl, renderContext.shaderManager(), gl::Shaders::VaryingPUniformCShader};
    shader.set("ApplyTinting", false);
    shader.set("Color", Color{RgbaF{1.0f, 1.0f, 1.0f, 1.0f}});
    gl.lineWidth(3.0f * dpi);
    if (highlight.setup(gl, shader.program()))
    {
      gl.disable(GL_DEPTH_TEST);
      highlight.render(gl, gl::PrimType::Lines);
      gl.enable(GL_DEPTH_TEST);
      highlight.cleanup(gl, shader.program());
    }
  }

  // Phase 2C H3: the picked edge and the edge under the mouse, over everything
  {
    auto shader =
      gl::ActiveShader{gl, renderContext.shaderManager(), gl::Shaders::VaryingPCShader};
    shader.set("ApplyTinting", false);
    gl.lineWidth(4.0f * dpi);
    if (edgeMarks.setup(gl, shader.program()))
    {
      gl.disable(GL_DEPTH_TEST);
      edgeMarks.render(gl, gl::PrimType::Lines);
      gl.enable(GL_DEPTH_TEST);
      edgeMarks.cleanup(gl, shader.program());
    }
    // Phase 2C H4: the area a click would pick, over everything
    gl.lineWidth(2.0f * dpi);
    if (hover.setup(gl, shader.program()))
    {
      gl.disable(GL_DEPTH_TEST);
      hover.render(gl, gl::PrimType::Lines);
      gl.enable(GL_DEPTH_TEST);
      hover.cleanup(gl, shader.program());
    }
  }

  gl.lineWidth(dpi);
  gl.popAttrib();
}

} // namespace

std::vector<std::pair<AasColorMode, std::string>> aasColorModes()
{
  return {
    {AasColorMode::Component, "Component"},
    {AasColorMode::OutDegree, "Out-degree"},
    {AasColorMode::AreaId, "Area id"},
    {AasColorMode::Layer, "Layer"},
    {AasColorMode::Flags, "Flags"},
    {AasColorMode::Size, "Size"},
    {AasColorMode::Cluster, "Cluster"},
  };
}

std::vector<AasRgba> aasAreaColors(
  const mdl::AasOverlay& overlay, const AasColorOptions& options)
{
  auto colors = std::vector<AasRgba>(overlay.areas.size(), AasRgba{0, 0, 0, 0});
  for (uint32_t i = 1; i < uint32_t(overlay.areas.size()); ++i)
  {
    const auto& area = overlay.areas[i];
    if (area.floorCount > 0 && areaPassesFilters(area, i, options))
    {
      colors[i] = areaColor(overlay, i, options);
    }
  }
  return colors;
}

AasRgba aasProblemColor(const int32_t level)
{
  return level >= 2   ? rgba(255, 30, 30)
         : level == 1 ? rgba(255, 170, 0)
                      : rgba(110, 170, 255);
}

AasRgba aasReachColor(const uint32_t type)
{
  using namespace mdl::AasBits;
  if (type & TravelWalkOffLedge)
  {
    return rgba(255, 140, 0);
  }
  if (type & TravelBarrierJump)
  {
    return rgba(230, 220, 40);
  }
  if (type & TravelJump)
  {
    return rgba(255, 60, 200);
  }
  if (type & TravelLadder)
  {
    return rgba(0, 220, 220);
  }
  if (type & (TravelSwim | TravelWaterJump))
  {
    return rgba(40, 90, 255);
  }
  if (type & TravelTeleport)
  {
    return rgba(170, 60, 230);
  }
  if (type & TravelElevator)
  {
    return rgba(60, 220, 60);
  }
  if (type & TravelCrouch)
  {
    return rgba(200, 160, 255);
  }
  return rgba(220, 220, 220);
}

namespace
{

/** Phase 2C H4: a convex polygon into the mesh (a fan, a loop). */
template <typename Point>
void addPolygon(AasPolygonMesh& mesh, const size_t count, const Point& point)
{
  if (count < 3)
  {
    return;
  }
  for (size_t k = 0; k < count; ++k)
  {
    mesh.lines.push_back(point(k));
    mesh.lines.push_back(point((k + 1) % count));
  }
  for (size_t k = 1; k + 1 < count; ++k)
  {
    mesh.triangles.push_back(point(0));
    mesh.triangles.push_back(point(k));
    mesh.triangles.push_back(point(k + 1));
  }
}

/** Phase 2C H4: the mesh in one colour; the fills at the given alpha. */
void meshVertices(
  const AasPolygonMesh& mesh,
  const AasRgba& color,
  const uint8_t fillAlpha,
  std::vector<ColorVertex>& fills,
  std::vector<ColorVertex>& lines)
{
  auto fillColor = color;
  fillColor[3] = fillAlpha;
  fills.reserve(mesh.triangles.size());
  lines.reserve(mesh.lines.size());
  for (const auto& p : mesh.triangles)
  {
    fills.emplace_back(p, fillColor);
  }
  for (const auto& p : mesh.lines)
  {
    lines.emplace_back(p, color);
  }
}

} // namespace

AasPolygonMesh aasAreaFloorMesh(
  const mdl::AasOverlay& overlay, const std::vector<uint32_t>& areas, const float lift)
{
  auto mesh = AasPolygonMesh{};
  const auto up = vm::vec3f{0.0f, 0.0f, lift};
  // one allocation each: the exact count
  auto lines = size_t(0);
  auto triangles = size_t(0);
  for (const auto a : areas)
  {
    if (a == 0 || a >= overlay.areas.size())
    {
      continue;
    }
    const auto& area = overlay.areas[a];
    for (auto f = area.firstFloor; f < area.firstFloor + area.floorCount; ++f)
    {
      if (const auto count = overlay.floors[f].count; count >= 3)
      {
        lines += 2 * count;
        triangles += 3 * (count - 2);
      }
    }
  }
  mesh.lines.reserve(lines);
  mesh.triangles.reserve(triangles);
  for (const auto a : areas)
  {
    if (a == 0 || a >= overlay.areas.size())
    {
      continue;
    }
    const auto& area = overlay.areas[a];
    for (auto f = area.firstFloor; f < area.firstFloor + area.floorCount; ++f)
    {
      const auto& floor = overlay.floors[f];
      addPolygon(mesh, floor.count, [&](const size_t k) {
        return overlay.vertices[overlay.floorVertexIndices[floor.first + k]] + up;
      });
    }
  }
  return mesh;
}

AasPolygonMesh aasPolygonMesh(const std::vector<std::vector<vm::vec3f>>& polygons)
{
  auto mesh = AasPolygonMesh{};
  for (const auto& polygon : polygons)
  {
    addPolygon(mesh, polygon.size(), [&](const size_t k) { return polygon[k]; });
  }
  return mesh;
}

AasOverlayRenderer::AasOverlayRenderer(std::shared_ptr<const mdl::AasOverlay> overlay)
  : m_overlay{std::move(overlay)}
{
  contract_pre(m_overlay != nullptr);
  m_chunks.resize(m_overlay->chunks.size());
}

AasOverlayRenderer::~AasOverlayRenderer() = default;

const mdl::AasOverlay& AasOverlayRenderer::overlay() const
{
  return *m_overlay;
}

const std::shared_ptr<const mdl::AasOverlay>& AasOverlayRenderer::sharedOverlay() const
{
  return m_overlay;
}

void AasOverlayRenderer::setAreaColors(std::vector<AasRgba> colors)
{
  contract_pre(colors.size() == m_overlay->areas.size());
  m_colors = std::move(colors);
  invalidateChunks();
  m_reachesValid = false;
  m_highlightValid = false;
}

void AasOverlayRenderer::setStyle(const AasOverlayStyle& style)
{
  // the edges are drawn from the fills' buffers: showing them rebuilds nothing
  const auto chunksChange =
    style.alpha != m_style.alpha || style.filterRadius != m_style.filterRadius;
  const auto reachesChange = style.showReaches != m_style.showReaches
                             || style.reachRadius != m_style.reachRadius
                             || style.everyReach != m_style.everyReach
                             || style.filterRadius != m_style.filterRadius;
  m_style = style;
  if (chunksChange)
  {
    invalidateChunks();
  }
  if (reachesChange)
  {
    m_reachesValid = false;
  }
}

const AasOverlayStyle& AasOverlayRenderer::style() const
{
  return m_style;
}

void AasOverlayRenderer::setFocus(const vm::vec3f& focus)
{
  m_focus = focus;
  if (
    m_style.filterRadius > 0.0f
    && (!m_filterFocus || vm::distance(*m_filterFocus, focus) > m_style.filterRadius / 8.0f))
  {
    invalidateChunks();
  }
  if (
    m_style.showReaches
    && (!m_reachFocus || vm::distance(*m_reachFocus, focus) > m_style.reachRadius / 8.0f))
  {
    m_reachesValid = false;
  }
}

void AasOverlayRenderer::setHighlightedArea(const uint32_t area)
{
  if (area != m_highlightedArea)
  {
    m_highlightedArea = area;
    m_highlightValid = false;
  }
}

void AasOverlayRenderer::setSelectedProblem(const int index)
{
  if (index != m_selectedProblem)
  {
    m_selectedProblem = index;
    m_markersValid = false;
  }
}

bool AasOverlayRenderer::setPickedEdge(std::optional<std::pair<vm::vec3f, vm::vec3f>> edge)
{
  if (edge == m_pickedEdge)
  {
    return false;
  }
  m_pickedEdge = std::move(edge);
  m_edgeMarksValid = false;
  return true;
}

bool AasOverlayRenderer::setHoverEdge(std::optional<std::pair<vm::vec3f, vm::vec3f>> edge)
{
  if (edge == m_hoverEdge)
  {
    return false;
  }
  m_hoverEdge = std::move(edge);
  m_edgeMarksValid = false;
  return true;
}

void AasOverlayRenderer::setSelectedAreas(std::vector<uint32_t> areas)
{
  std::ranges::sort(areas);
  const auto [first, last] = std::ranges::unique(areas);
  areas.erase(first, last);
  if (areas != m_selectedAreas)
  {
    m_selectedAreas = std::move(areas);
    m_selectionValid = false;
  }
}

const std::vector<uint32_t>& AasOverlayRenderer::selectedAreas() const
{
  return m_selectedAreas;
}

bool AasOverlayRenderer::setHoverArea(const uint32_t area)
{
  if (area == m_hoverArea)
  {
    return false;
  }
  m_hoverArea = area;
  m_hoverValid = false;
  return true;
}

uint32_t AasOverlayRenderer::hoverArea() const
{
  return m_hoverArea;
}

void AasOverlayRenderer::setGhost(std::shared_ptr<const AasGhost> ghost)
{
  // H4 fix 1: the same ghost again needs no new buffers
  if (ghost != m_ghost)
  {
    m_ghost = std::move(ghost);
    m_ghostValid = false;
  }
}

const std::shared_ptr<const AasGhost>& AasOverlayRenderer::ghost() const
{
  return m_ghost;
}

const AasOverlayRenderer::Stats& AasOverlayRenderer::stats() const
{
  return m_stats;
}

void AasOverlayRenderer::invalidateChunks()
{
  for (auto& chunk : m_chunks)
  {
    if (chunk.draw)
    {
      m_stats.vertexBytes -= chunk.draw->vertices.sizeInBytes()
                             + chunk.draw->fills.sizeInBytes()
                             + chunk.draw->edges.sizeInBytes();
    }
    chunk = Chunk{};
  }
  m_filterFocus = m_focus;
}

bool AasOverlayRenderer::floorShown(const uint32_t floorIndex) const
{
  const auto& floor = m_overlay->floors[floorIndex];
  if (floor.area >= m_colors.size() || m_colors[floor.area][3] == 0)
  {
    return false;
  }
  if (m_style.filterRadius > 0.0f)
  {
    return m_filterFocus
           && xyDistance(m_overlay->areas[floor.area].center, *m_filterFocus)
                <= m_style.filterRadius;
  }
  return true;
}

void AasOverlayRenderer::buildChunk(const size_t index)
{
  const auto& overlay = *m_overlay;
  const auto& source = overlay.chunks[index];
  const auto alpha = std::clamp(m_style.alpha, 0.0f, 1.0f);
  const auto lift = vm::vec3f{0.0f, 0.0f, FloorLift};

  // one allocation of the exact size each: the buffers are released on upload, and a
  // vector grown by doubling would leave its smaller blocks committed in the heap
  auto vertexCount = size_t(0);
  auto fillCount = size_t(0);
  for (const auto floorIndex : source.floors)
  {
    const auto& floor = overlay.floors[floorIndex];
    if (floor.count >= 3 && floorShown(floorIndex))
    {
      vertexCount += floor.count;
      fillCount += 3 * (floor.count - 2);
    }
  }
  auto vertices = std::vector<ColorVertex>{};
  auto fills = std::vector<GLuint>{};
  auto edges = std::vector<GLuint>{};
  vertices.reserve(vertexCount);
  fills.reserve(fillCount);
  edges.reserve(2 * vertexCount);
  for (const auto floorIndex : source.floors)
  {
    const auto& floor = overlay.floors[floorIndex];
    if (floor.count < 3 || !floorShown(floorIndex))
    {
      continue;
    }
    auto color = m_colors[floor.area];
    color[3] = uint8_t(float(color[3]) * alpha);
    const auto base = GLuint(vertices.size());
    for (uint32_t k = 0; k < floor.count; ++k)
    {
      vertices.emplace_back(
        overlay.vertices[overlay.floorVertexIndices[floor.first + k]] + lift, color);
      edges.push_back(base + k);
      edges.push_back(base + (k + 1) % floor.count);
    }
    for (uint32_t k = 1; k + 1 < floor.count; ++k)
    {
      fills.push_back(base);
      fills.push_back(base + k);
      fills.push_back(base + k + 1);
    }
  }

  auto& chunk = m_chunks[index];
  chunk.built = true;
  if (!vertices.empty())
  {
    auto draw = std::make_shared<ChunkDraw>();
    draw->fillCount = fills.size();
    draw->edgeCount = edges.size();
    draw->vertices = gl::VertexArray::move(std::move(vertices));
    draw->fills = gl::IndexArray::move(std::move(fills));
    draw->edges = gl::IndexArray::move(std::move(edges));
    m_stats.vertexBytes += draw->vertices.sizeInBytes() + draw->fills.sizeInBytes()
                           + draw->edges.sizeInBytes();
    chunk.draw = std::move(draw);
  }
  ++m_stats.chunksBuilt;
}

void AasOverlayRenderer::buildReaches()
{
  const auto& overlay = *m_overlay;
  auto vertices = std::vector<ColorVertex>{};
  m_reachFocus = m_focus;
  if (m_style.showReaches && m_focus && !m_colors.empty())
  {
    const auto radius = m_style.reachRadius;
    const auto shown = [&](const uint32_t area) {
      return area < m_colors.size() && m_colors[area][3] != 0;
    };
    const auto intoTrap = [&](const uint32_t from, const uint32_t to) {
      const auto cf = areaClass(overlay.areas[from], m_style.everyReach);
      const auto ct = areaClass(overlay.areas[to], m_style.everyReach);
      return cf == mdl::AasComponentClass::Main && ct == mdl::AasComponentClass::Trap;
    };
    const auto red = rgba(255, 30, 30);

    // the special reaches: ledge drops, barrier jumps, jumps, ladders, swims, teleports
    for (const auto& reach : overlay.reaches)
    {
      if (
        (shown(reach.from) || shown(reach.to))
        && vm::distance(reach.start, *m_focus) <= radius)
      {
        const auto color =
          intoTrap(reach.from, reach.to) ? red : aasReachColor(reach.type);
        addArrow(vertices, reach.start, reach.end, color);
      }
    }

    // the walk reaches: into a trap (red), and every one of a single shown area
    auto single = uint32_t(0);
    auto shownCount = size_t(0);
    for (uint32_t a = 1; a < uint32_t(m_colors.size()) && shownCount < 2; ++a)
    {
      if (m_colors[a][3] != 0)
      {
        single = a;
        ++shownCount;
      }
    }
    if (shownCount != 1)
    {
      single = 0;
    }
    const auto lift = vm::vec3f{0.0f, 0.0f, 8.0f};
    for (uint32_t from = 1; from + 1 < uint32_t(overlay.walkFirst.size()); ++from)
    {
      const auto& area = overlay.areas[from];
      if (
        (from != single && !shown(from)) || vm::distance(area.center, *m_focus) > radius)
      {
        continue;
      }
      for (auto i = overlay.walkFirst[from]; i < overlay.walkFirst[from + 1]; ++i)
      {
        const auto to = overlay.walkTargets[i];
        if (from == single || to == single)
        {
          addArrow(
            vertices,
            area.center + lift,
            overlay.areas[to].center + lift,
            rgba(240, 240, 240));
        }
        else if (intoTrap(from, to))
        {
          addArrow(vertices, area.center + lift, overlay.areas[to].center + lift, red);
        }
      }
    }
  }
  m_reaches = gl::VertexArray::move(std::move(vertices));
  m_reachesValid = true;
  ++m_stats.reachBuilds;
}

void AasOverlayRenderer::buildMarkers()
{
  const auto& overlay = *m_overlay;
  auto vertices = std::vector<ColorVertex>{};
  if (m_style.showProblems)
  {
    vertices.reserve(overlay.problems.size() * 6);
    for (size_t i = 0; i < overlay.problems.size(); ++i)
    {
      const auto& problem = overlay.problems[i];
      const auto selected = int(i) == m_selectedProblem;
      const auto color = selected ? rgba(255, 255, 255) : aasProblemColor(problem.level);
      const auto height = selected ? 256.0f : 64.0f;
      const auto size = selected ? 48.0f : 16.0f;
      const auto& p = problem.place;
      vertices.emplace_back(p, color);
      vertices.emplace_back(p + vm::vec3f{0.0f, 0.0f, height}, color);
      vertices.emplace_back(p + vm::vec3f{-size, -size, 1.0f}, color);
      vertices.emplace_back(p + vm::vec3f{size, size, 1.0f}, color);
      vertices.emplace_back(p + vm::vec3f{-size, size, 1.0f}, color);
      vertices.emplace_back(p + vm::vec3f{size, -size, 1.0f}, color);

      // a problem area without floor (over the cap, an air leaf): its box, which rbdmap
      // writes for non-floor areas, sorted by area
      const auto box = std::ranges::lower_bound(
        overlay.boxes, problem.area, {}, [](const auto& entry) { return entry.first; });
      if (box != overlay.boxes.end() && box->first == problem.area)
      {
        const auto& b = box->second;
        const auto corner = [&](const size_t k) {
          return vm::vec3f{
            k & 1 ? b.max.x() : b.min.x(),
            k & 2 ? b.max.y() : b.min.y(),
            k & 4 ? b.max.z() : b.min.z()};
        };
        for (const auto& [from, to] : std::initializer_list<std::pair<size_t, size_t>>{
               {0, 1},
               {2, 3},
               {4, 5},
               {6, 7},
               {0, 2},
               {1, 3},
               {4, 6},
               {5, 7},
               {0, 4},
               {1, 5},
               {2, 6},
               {3, 7}})
        {
          vertices.emplace_back(corner(from), color);
          vertices.emplace_back(corner(to), color);
        }
      }
    }
  }
  m_markers = gl::VertexArray::move(std::move(vertices));
  m_markersValid = true;
}

void AasOverlayRenderer::buildHighlight()
{
  const auto& overlay = *m_overlay;
  auto vertices = std::vector<PosVertex>{};
  if (m_highlightedArea > 0 && m_highlightedArea < overlay.areas.size())
  {
    const auto& area = overlay.areas[m_highlightedArea];
    const auto lift = vm::vec3f{0.0f, 0.0f, HighlightLift};
    for (auto f = area.firstFloor; f < area.firstFloor + area.floorCount; ++f)
    {
      const auto& floor = overlay.floors[f];
      for (uint32_t k = 0; k < floor.count; ++k)
      {
        const auto a = overlay.floorVertexIndices[floor.first + k];
        const auto b = overlay.floorVertexIndices[floor.first + (k + 1) % floor.count];
        vertices.emplace_back(overlay.vertices[a] + lift);
        vertices.emplace_back(overlay.vertices[b] + lift);
      }
    }
  }
  m_highlight = gl::VertexArray::move(std::move(vertices));
  m_highlightValid = true;
}

void AasOverlayRenderer::buildEdgeMarks()
{
  // Phase 2C H3: the picked edge magenta with ticks at its ends (one shows where it stops),
  // the edge under the mouse yellow; both a little above the highlight
  auto vertices = std::vector<ColorVertex>{};
  const auto lift = vm::vec3f{0.0f, 0.0f, HighlightLift + 1.0f};
  if (m_hoverEdge && m_hoverEdge != m_pickedEdge)
  {
    const auto yellow = rgba(255, 230, 40);
    vertices.emplace_back(m_hoverEdge->first + lift, yellow);
    vertices.emplace_back(m_hoverEdge->second + lift, yellow);
  }
  if (m_pickedEdge)
  {
    const auto magenta = rgba(255, 40, 255);
    const auto& [a, b] = *m_pickedEdge;
    vertices.emplace_back(a + lift, magenta);
    vertices.emplace_back(b + lift, magenta);
    const auto tick = vm::vec3f{0.0f, 0.0f, 16.0f};
    vertices.emplace_back(a + lift, magenta);
    vertices.emplace_back(a + lift + tick, magenta);
    vertices.emplace_back(b + lift, magenta);
    vertices.emplace_back(b + lift + tick, magenta);
  }
  m_edgeMarks = gl::VertexArray::move(std::move(vertices));
  m_edgeMarksValid = true;
}

void AasOverlayRenderer::buildSelection()
{
  // Phase 2C H4: orange over the type colours (whose palettes keep orange for ledges and
  // ledge drops only), the outline lighter
  const auto start = std::chrono::steady_clock::now();
  auto fills = std::vector<ColorVertex>{};
  auto lines = std::vector<ColorVertex>{};
  meshVertices(
    aasAreaFloorMesh(*m_overlay, m_selectedAreas, SelectionLift),
    rgba(255, 150, 0),
    150,
    fills,
    lines);
  m_stats.selectionVertices = fills.size() + lines.size();
  m_selectionFills = gl::VertexArray::move(std::move(fills));
  m_selectionLines = gl::VertexArray::move(std::move(lines));
  m_selectionValid = true;
  ++m_stats.selectionBuilds;
  m_stats.selectionMilliseconds =
    std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start)
      .count();
}

void AasOverlayRenderer::buildHover()
{
  // Phase 2C H4: the area a click would pick, yellow as H3's hover edge
  auto vertices = std::vector<ColorVertex>{};
  if (m_hoverArea != 0)
  {
    const auto yellow = rgba(255, 230, 40);
    for (const auto& p :
         aasAreaFloorMesh(*m_overlay, {m_hoverArea}, HighlightLift + 1.0f).lines)
    {
      vertices.emplace_back(p, yellow);
    }
  }
  m_hover = gl::VertexArray::move(std::move(vertices));
  m_hoverValid = true;
}

void AasOverlayRenderer::buildGhost()
{
  // Phase 2C H4: a Delete's brushes red, a Merge's blue
  const auto start = std::chrono::steady_clock::now();
  auto fills = std::vector<ColorVertex>{};
  auto lines = std::vector<ColorVertex>{};
  if (m_ghost)
  {
    const auto color =
      m_ghost->kind == AasGhost::Kind::Delete ? rgba(255, 50, 50) : rgba(40, 160, 255);
    meshVertices(aasPolygonMesh(m_ghost->faces), color, 80, fills, lines);
    // the predicted floors a little above the floors drawn, white; the marked places as
    // posts with a cross at their foot
    const auto white = rgba(255, 255, 255);
    const auto lift = vm::vec3f{0.0f, 0.0f, HighlightLift};
    for (const auto& p : aasPolygonMesh(m_ghost->floors).lines)
    {
      lines.emplace_back(p + lift, white);
    }
    for (const auto& p : m_ghost->marks)
    {
      lines.emplace_back(p, color);
      lines.emplace_back(p + vm::vec3f{0.0f, 0.0f, 96.0f}, color);
      lines.emplace_back(p + vm::vec3f{-16.0f, -16.0f, 1.0f}, color);
      lines.emplace_back(p + vm::vec3f{16.0f, 16.0f, 1.0f}, color);
      lines.emplace_back(p + vm::vec3f{-16.0f, 16.0f, 1.0f}, color);
      lines.emplace_back(p + vm::vec3f{16.0f, -16.0f, 1.0f}, color);
    }
  }
  m_ghostFills = gl::VertexArray::move(std::move(fills));
  m_ghostLines = gl::VertexArray::move(std::move(lines));
  m_ghostValid = true;
  ++m_stats.ghostBuilds;
  m_stats.ghostMilliseconds =
    std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start)
      .count();
}

void AasOverlayRenderer::render(RenderContext& renderContext, RenderBatch& renderBatch)
{
  if (m_colors.empty())
  {
    return;
  }

  auto batch = std::make_unique<AasOverlayBatch>();
  batch->edgeColor = m_style.edgeColor;
  batch->edges = m_style.showEdges;

  const auto culling = Culling{renderContext.camera(), renderContext.render3D()};
  const auto& overlay = *m_overlay;
  for (size_t i = 0; i < m_chunks.size(); ++i)
  {
    const auto& bounds = overlay.chunks[i].bounds;
    if (overlay.chunks[i].floors.empty() || culling.culled(bounds))
    {
      continue;
    }
    if (
      m_style.filterRadius > 0.0f
      && (!m_filterFocus || xyDistance(bounds, *m_filterFocus) > m_style.filterRadius))
    {
      continue;
    }
    if (!m_chunks[i].built)
    {
      buildChunk(i);
    }
    if (m_chunks[i].draw)
    {
      batch->chunks.push_back(m_chunks[i].draw);
    }
  }

  if (!m_reachesValid)
  {
    buildReaches();
  }
  if (!m_markersValid)
  {
    buildMarkers();
  }
  if (!m_highlightValid)
  {
    buildHighlight();
  }
  if (!m_edgeMarksValid)
  {
    buildEdgeMarks();
  }
  if (!m_selectionValid)
  {
    buildSelection();
  }
  if (!m_hoverValid)
  {
    buildHover();
  }
  if (!m_ghostValid)
  {
    buildGhost();
  }
  batch->reaches = m_reaches;
  batch->markers = m_markers;
  batch->highlight = m_highlight;
  batch->edgeMarks = m_edgeMarks;
  batch->selectionFills = m_selectionFills;
  batch->selectionLines = m_selectionLines;
  batch->hover = m_hover;
  batch->ghostFills = m_ghostFills;
  batch->ghostLines = m_ghostLines;

  renderBatch.addOneShot(batch.release());
}

} // namespace tb::render
