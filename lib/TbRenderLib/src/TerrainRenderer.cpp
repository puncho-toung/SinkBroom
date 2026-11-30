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

#include "render/TerrainRenderer.h"

#include "base/PreferenceManager.h"
#include "gl/ActiveShader.h"
#include "gl/Camera.h"
#include "gl/GlInterface.h"
#include "gl/PrimType.h"
#include "gl/ShaderManager.h"
#include "gl/Shaders.h"
#include "gl/VertexType.h"
#include "mdl/EditorContext.h"
#include "mdl/Terrain.h"
#include "mdl/TerrainNode.h"
#include "prefs/Preferences.h"
#include "render/RenderBatch.h"
#include "render/RenderContext.h"
#include "render/Renderable.h"

#include "vm/bbox.h"
#include "vm/plane.h"
#include "vm/vec.h"

#include <algorithm>
#include <atomic>
#include <thread>
#include <utility>
#include <vector>

namespace tb::render
{
namespace
{

// role colours: top caps, bottom caps, sides (TC7 roles 0, 1, 2-4)
const auto TopColor = vm::vec4f{0.55f, 0.62f, 0.44f, 1.0f};
const auto BottomColor = vm::vec4f{0.42f, 0.40f, 0.46f, 1.0f};
const auto SideColor = vm::vec4f{0.58f, 0.49f, 0.39f, 1.0f};

vm::vec4f roleColor(const mdl::TerrainPreviewTriangle& triangle)
{
  const auto& base =
    triangle.role == 0 ? TopColor : (triangle.role == 1 ? BottomColor : SideColor);
  // a small brightness step per material slot so material borders read in the preview
  const auto shade = 0.9f + 0.1f * float(triangle.material % 3) / 2.0f;
  return vm::vec4f{base.x() * shade, base.y() * shade, base.z() * shade, 1.0f};
}

/** The side a neighbour on the given side of a tile sees that tile on (W E S N SW SE NW NE). */
constexpr size_t opposite(const size_t side)
{
  constexpr size_t table[8] = {1, 0, 3, 2, 7, 6, 5, 4};
  return table[side];
}

/** The camera's culling planes: the four sides, and in 3D views the far plane (normals out). */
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
  bool culled(const vm::bbox3d& bounds) const
  {
    const auto min = vm::vec3f{bounds.min};
    const auto max = vm::vec3f{bounds.max};
    for (size_t i = 0; i < count; ++i)
    {
      const auto& plane = planes[i];
      // the corner farthest against the outward normal
      const auto corner = vm::vec3f{
        plane.normal.x() > 0.0f ? min.x() : max.x(),
        plane.normal.y() > 0.0f ? min.y() : max.y(),
        plane.normal.z() > 0.0f ? min.z() : max.z()};
      if (plane.point_distance(corner) > 0.0f)
      {
        return true;
      }
    }
    return false;
  }
};

/** The shaded meshes of one renderer's visible tiles: one shader set-up, one draw a tile. */
class MeshBatch : public DirectRenderable
{
private:
  std::vector<gl::VertexArray> m_arrays;
  bool m_tint;
  Color m_tintColor;

public:
  MeshBatch(std::vector<gl::VertexArray> arrays, const bool tint, Color tintColor)
    : m_arrays{std::move(arrays)}
    , m_tint{tint}
    , m_tintColor{std::move(tintColor)}
  {
  }

  void prepare(gl::Gl& gl, gl::VboManager& vboManager) override
  {
    for (auto& array : m_arrays)
    {
      array.prepare(gl, vboManager);
    }
  }

  void render(RenderContext& renderContext) override
  {
    auto& gl = renderContext.gl();
    auto shader =
      gl::ActiveShader{gl, renderContext.shaderManager(), gl::Shaders::TriangleShader};
    shader.set("ApplyTinting", m_tint);
    shader.set("TintColor", m_tintColor);
    shader.set("UseColor", false);
    shader.set("Color", Color{});
    shader.set("CameraPosition", renderContext.camera().position());
    for (auto& array : m_arrays)
    {
      if (array.setup(gl, shader.program()))
      {
        array.render(gl, gl::PrimType::Triangles);
        array.cleanup(gl, shader.program());
      }
    }
  }
};

/**
 * The edges of one renderer's visible tiles (2D views), from the mesh buffers through the shared
 * line index array, as DirectEdgeRenderer drew them (width 1, no offset, depth tested).
 */
class EdgeBatch : public DirectRenderable
{
private:
  std::vector<gl::VertexArray> m_arrays;
  gl::IndexArray m_indices;
  Color m_color;

public:
  EdgeBatch(std::vector<gl::VertexArray> arrays, gl::IndexArray indices, Color color)
    : m_arrays{std::move(arrays)}
    , m_indices{std::move(indices)}
    , m_color{std::move(color)}
  {
  }

  void prepare(gl::Gl& gl, gl::VboManager& vboManager) override
  {
    for (auto& array : m_arrays)
    {
      array.prepare(gl, vboManager);
    }
    m_indices.prepare(gl, vboManager);
  }

  void render(RenderContext& renderContext) override
  {
    auto& gl = renderContext.gl();
    gl.lineWidth(renderContext.dpiScale());
    {
      auto shader =
        gl::ActiveShader{gl, renderContext.shaderManager(), gl::Shaders::EdgeShader};
      shader.set("ShowSoftMapBounds", !renderContext.softMapBounds().is_empty());
      shader.set("SoftMapBoundsMin", renderContext.softMapBounds().min);
      shader.set("SoftMapBoundsMax", renderContext.softMapBounds().max);
      shader.set(
        "SoftMapBoundsColor",
        RgbaF{pref(Preferences::SoftMapBoundsColor).to<RgbF>(), 0.33f});
      shader.set("UseUniformColor", true);
      shader.set("Color", m_color);
      if (m_indices.setup(gl))
      {
        for (auto& array : m_arrays)
        {
          if (array.setup(gl, shader.program()))
          {
            // two line indices for each vertex: three edges a triangle
            m_indices.render(gl, gl::PrimType::Lines, 0, array.vertexCount() * 2);
            array.cleanup(gl, shader.program());
          }
        }
        m_indices.cleanup(gl);
      }
    }
    gl.lineWidth(renderContext.dpiScale());
  }
};

/** The tile's mesh as the batches draw it: the preview triangles reversed, in role colours. */
gl::VertexArray buildMesh(
  const mdl::TerrainNode& terrainNode, const mdl::TerrainNeighbours& neighbours)
{
  using MeshVertex = gl::VertexTypes::P3NC4::Vertex;

  const auto triangles = mdl::buildTerrainPreview(terrainNode.terrain(), neighbours);
  auto meshVertices = std::vector<MeshVertex>{};
  meshVertices.reserve(triangles.size() * 3);
  for (const auto& triangle : triangles)
  {
    const auto color = roleColor(triangle);
    // the triangles are counter-clockwise seen from outside, and the map batch culls with
    // glFrontFace(GL_CW), the order BrushRendererBrushCache gives brush faces: emit them
    // reversed (review F3)
    for (const auto k : {size_t(0), size_t(2), size_t(1)})
    {
      meshVertices.emplace_back(triangle.p[k], triangle.n[k], color);
    }
  }
  return gl::VertexArray::move(std::move(meshVertices));
}

} // namespace

// ---- TerrainMeshes ---------------------------------------------------------------------------

TerrainMeshes::TerrainMeshes() = default;

TerrainMeshes::~TerrainMeshes() = default;

void TerrainMeshes::setNeighbours(
  std::function<mdl::TerrainNeighbours(const mdl::Terrain&)> neighbours)
{
  m_neighbours = std::move(neighbours);
  m_meshes.clear();
}

void TerrainMeshes::invalidate()
{
  ++m_epoch;
}

void TerrainMeshes::remove(const mdl::TerrainNode& terrainNode)
{
  m_meshes.erase(&terrainNode);
}

void TerrainMeshes::clear()
{
  m_meshes.clear();
}

void TerrainMeshes::update(const std::vector<const mdl::TerrainNode*>& tiles)
{
  struct Job
  {
    const mdl::TerrainNode* node = nullptr;
    Mesh* mesh = nullptr;
    mdl::TerrainNeighbours neighbours{};
    Key key;
    bool build = true;
    gl::VertexArray built; // filled on a worker; swapped in on this thread
  };

  // this thread: the revisions (the neighbour lookup may rebuild the tile index); a tile whose
  // keys were compared since the last terrain change is skipped at once
  auto jobs = std::vector<Job>{};
  for (const auto* node : tiles)
  {
    auto& mesh = m_meshes[node];
    if (mesh.key.revision != 0 && mesh.epoch == m_epoch)
    {
      continue;
    }
    mesh.epoch = m_epoch;
    ++m_stats.verified;

    auto job = Job{};
    job.node = node;
    job.mesh = &mesh;
    if (m_neighbours)
    {
      job.neighbours = m_neighbours(node->terrain());
    }
    job.key.revision = node->terrain().revision();
    for (size_t i = 0; i < 8; ++i)
    {
      job.key.neighbourRevisions[i] = job.neighbours[i] ? job.neighbours[i]->revision() : 0;
    }
    if (
      job.key.revision == mesh.key.revision
      && job.key.neighbourRevisions == mesh.key.neighbourRevisions)
    {
      continue;
    }
    jobs.push_back(std::move(job));
  }

  // workers: the neighbours' border keys, then the meshes whose keys changed; CPU work on
  // immutable terrains and private vertex arrays, no GL
  const auto work = [](Job& job) {
    for (size_t i = 0; i < 8; ++i)
    {
      job.key.borders[i] =
        job.neighbours[i] ? job.neighbours[i]->previewBorderKey(opposite(i)) : 0;
    }
    job.build =
      job.key.revision != job.mesh->key.revision || job.key.borders != job.mesh->key.borders;
    if (job.build)
    {
      job.built = buildMesh(*job.node, job.neighbours);
    }
  };
  const auto workers = std::min<size_t>(
    jobs.size(), std::max<size_t>(1, std::thread::hardware_concurrency()));
  if (workers <= 1)
  {
    for (auto& job : jobs)
    {
      work(job);
    }
  }
  else
  {
    auto next = std::atomic<size_t>{0};
    auto threads = std::vector<std::thread>{};
    threads.reserve(workers);
    for (size_t w = 0; w < workers; ++w)
    {
      threads.emplace_back([&]() {
        for (auto i = next++; i < jobs.size(); i = next++)
        {
          work(jobs[i]);
        }
      });
    }
    for (auto& thread : threads)
    {
      thread.join();
    }
  }

  // this thread: the old vertex arrays release their buffers through the VboManager
  for (auto& job : jobs)
  {
    if (job.build)
    {
      job.mesh->triangles = job.built.vertexCount() / 3;
      job.mesh->vertices = std::move(job.built);
      ++m_stats.built;
    }
    else
    {
      ++m_stats.kept;
    }
    job.mesh->key = job.key;
  }
}

const gl::VertexArray* TerrainMeshes::vertices(const mdl::TerrainNode& terrainNode) const
{
  const auto it = m_meshes.find(&terrainNode);
  return it != m_meshes.end() && it->second.key.revision != 0 ? &it->second.vertices
                                                              : nullptr;
}

size_t TerrainMeshes::triangles(const mdl::TerrainNode& terrainNode) const
{
  const auto it = m_meshes.find(&terrainNode);
  return it != m_meshes.end() ? it->second.triangles : 0;
}

gl::IndexArray TerrainMeshes::edgeIndices(const size_t triangles)
{
  if (triangles > m_edgeIndexTriangles)
  {
    const auto count = std::max({triangles, m_edgeIndexTriangles * 2, size_t(1024)});
    auto indices = std::vector<GLuint>{};
    indices.reserve(count * 6);
    for (size_t t = 0; t < count; ++t)
    {
      const auto v = GLuint(t * 3);
      for (const auto i : {v, v + 1, v + 1, v + 2, v + 2, v})
      {
        indices.push_back(i);
      }
    }
    m_edgeIndices = gl::IndexArray::move(std::move(indices));
    m_edgeIndexTriangles = count;
  }
  return m_edgeIndices;
}

const TerrainMeshes::Stats& TerrainMeshes::stats() const
{
  return m_stats;
}

size_t TerrainMeshes::size() const
{
  return m_meshes.size();
}

// ---- TerrainRenderer -------------------------------------------------------------------------

TerrainRenderer::TerrainRenderer(const mdl::EditorContext& editorContext)
  : m_editorContext{editorContext}
{
}

void TerrainRenderer::addTile(mdl::TerrainNode& terrainNode)
{
  m_tiles.insert(&terrainNode);
}

void TerrainRenderer::removeTile(mdl::TerrainNode& terrainNode)
{
  m_tiles.erase(&terrainNode);
}

void TerrainRenderer::invalidateTile(mdl::TerrainNode&)
{
  // the mesh is keyed by the terrains it reads, which a change replaces (review F6)
}

void TerrainRenderer::invalidate()
{
  // the meshes read nothing that materials, preferences or the editor context change
}

void TerrainRenderer::clear()
{
  m_tiles.clear();
}

void TerrainRenderer::setMeshes(std::shared_ptr<TerrainMeshes> meshes)
{
  m_meshes = std::move(meshes);
}

void TerrainRenderer::setTint(const bool tint)
{
  m_tint = tint;
}

void TerrainRenderer::setTintColor(const Color& tintColor)
{
  m_tintColor = tintColor;
}

void TerrainRenderer::setEdgeColor(const Color& edgeColor)
{
  m_edgeColor = edgeColor;
}

void TerrainRenderer::render(RenderContext& renderContext, RenderBatch& renderBatch)
{
  if (!m_meshes || m_tiles.empty())
  {
    return;
  }

  const auto culling = Culling{renderContext.camera(), renderContext.render3D()};
  auto visible = std::vector<const mdl::TerrainNode*>{};
  for (const auto* node : m_tiles)
  {
    if (m_editorContext.visible(*node) && !culling.culled(node->logicalBounds()))
    {
      visible.push_back(node);
    }
  }
  if (visible.empty())
  {
    return;
  }
  m_meshes->update(visible);

  auto arrays = std::vector<gl::VertexArray>{};
  arrays.reserve(visible.size());
  auto maxTriangles = size_t(0);
  for (const auto* node : visible)
  {
    if (const auto* vertices = m_meshes->vertices(*node); vertices && !vertices->empty())
    {
      arrays.push_back(*vertices);
      maxTriangles = std::max(maxTriangles, m_meshes->triangles(*node));
    }
  }
  if (arrays.empty())
  {
    return;
  }

  if (renderContext.render3D())
  {
    renderBatch.addOneShot(new MeshBatch{std::move(arrays), m_tint, m_tintColor});
  }
  else
  {
    renderBatch.addOneShot(
      new EdgeBatch{std::move(arrays), m_meshes->edgeIndices(maxTriangles), m_edgeColor});
  }
}

size_t TerrainRenderer::tileCount() const
{
  return m_tiles.size();
}

} // namespace tb::render
