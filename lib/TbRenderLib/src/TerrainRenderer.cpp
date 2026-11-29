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

#include "gl/Camera.h"
#include "gl/PrimType.h"
#include "gl/VertexArray.h"
#include "gl/VertexType.h"
#include "mdl/EditorContext.h"
#include "mdl/Terrain.h"
#include "mdl/TerrainNode.h"
#include "render/RenderBatch.h"
#include "render/RenderContext.h"

#include "vm/bbox.h"
#include "vm/plane.h"
#include "vm/vec.h"

#include <algorithm>
#include <atomic>
#include <thread>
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

/** True if the bounds lie wholly outside one of the camera's four side planes (normals out). */
bool culled(const gl::Camera& camera, const vm::bbox3d& bounds)
{
  vm::plane3f planes[4];
  camera.frustumPlanes(planes[0], planes[1], planes[2], planes[3]);
  const auto min = vm::vec3f{bounds.min};
  const auto max = vm::vec3f{bounds.max};
  for (const auto& plane : planes)
  {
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

} // namespace

TerrainRenderer::TerrainRenderer(const mdl::EditorContext& editorContext)
  : m_editorContext{editorContext}
{
}

void TerrainRenderer::addTile(mdl::TerrainNode& terrainNode)
{
  m_tiles[&terrainNode] = Tile{};
}

void TerrainRenderer::removeTile(mdl::TerrainNode& terrainNode)
{
  m_tiles.erase(&terrainNode);
}

void TerrainRenderer::invalidateTile(mdl::TerrainNode& terrainNode)
{
  if (auto it = m_tiles.find(&terrainNode); it != m_tiles.end())
  {
    it->second.valid = false;
  }
}

void TerrainRenderer::invalidate()
{
  for (auto& [node, tile] : m_tiles)
  {
    tile.valid = false;
  }
}

void TerrainRenderer::clear()
{
  m_tiles.clear();
}

void TerrainRenderer::setNeighbours(
  std::function<mdl::TerrainNeighbours(const mdl::Terrain&)> neighbours)
{
  m_neighbours = std::move(neighbours);
  invalidate();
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
  struct Job
  {
    const mdl::TerrainNode* node;
    Tile* tile;
    mdl::TerrainNeighbours neighbours;
    Source source;
    Tile built; // filled on a worker; swapped in on this thread, which frees the old buffers
  };

  const auto& camera = renderContext.camera();
  auto visible = std::vector<Tile*>{};
  auto jobs = std::vector<Job>{};
  for (auto& [node, tile] : m_tiles)
  {
    if (!m_editorContext.visible(*node) || culled(camera, node->logicalBounds()))
    {
      continue;
    }
    // the neighbour lookup may rebuild the tile index: on this thread only
    auto neighbours = mdl::TerrainNeighbours{};
    const auto current = source(*node, neighbours);
    if (!tile.valid || tile.builtFrom != current)
    {
      jobs.push_back(Job{node, &tile, neighbours, current, Tile{}});
    }
    visible.push_back(&tile);
  }

  // the dirty tiles' meshes on worker threads: CPU work on immutable terrains and private
  // vertex arrays; nothing touches GL until the batch prepares them on this thread
  const auto workers = std::min<size_t>(
    jobs.size(), std::max<size_t>(1, std::thread::hardware_concurrency()));
  if (workers <= 1)
  {
    for (auto& job : jobs)
    {
      validate(*job.node, job.neighbours, job.source, job.built);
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
          validate(*jobs[i].node, jobs[i].neighbours, jobs[i].source, jobs[i].built);
        }
      });
    }
    for (auto& thread : threads)
    {
      thread.join();
    }
  }

  // the old vertex arrays release their buffers through the VboManager: on this thread
  for (auto& job : jobs)
  {
    *job.tile = std::move(job.built);
  }

  for (auto* tilePtr : visible)
  {
    auto& tile = *tilePtr;
    if (renderContext.render3D())
    {
      tile.mesh.setApplyTinting(m_tint);
      tile.mesh.setTintColor(m_tintColor);
      renderBatch.add(&tile.mesh);
    }
    else
    {
      tile.edges.render(renderBatch, m_edgeColor);
    }
  }
}

size_t TerrainRenderer::tileCount() const
{
  return m_tiles.size();
}

TerrainRenderer::Source TerrainRenderer::source(
  const mdl::TerrainNode& terrainNode, mdl::TerrainNeighbours& neighbours) const
{
  auto result = Source{};
  result[0] = &terrainNode.terrain();
  if (m_neighbours)
  {
    neighbours = m_neighbours(terrainNode.terrain());
    for (size_t i = 0; i < neighbours.size(); ++i)
    {
      result[i + 1] = neighbours[i];
    }
  }
  return result;
}

void TerrainRenderer::validate(
  const mdl::TerrainNode& terrainNode,
  const mdl::TerrainNeighbours& neighbours,
  const Source& source,
  Tile& tile) const
{
  using MeshVertex = gl::VertexTypes::P3NC4::Vertex;
  using EdgeVertex = gl::VertexTypes::P3::Vertex;

  const auto triangles = mdl::buildTerrainPreview(terrainNode.terrain(), neighbours);
  auto meshVertices = std::vector<MeshVertex>{};
  auto edgeVertices = std::vector<EdgeVertex>{};
  meshVertices.reserve(triangles.size() * 3);
  edgeVertices.reserve(triangles.size() * 6);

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
    for (size_t k = 0; k < 3; ++k)
    {
      edgeVertices.emplace_back(triangle.p[k]);
      edgeVertices.emplace_back(triangle.p[(k + 1) % 3]);
    }
  }

  tile.mesh = TriangleRenderer{
    gl::VertexArray::move(std::move(meshVertices)), gl::PrimType::Triangles};
  tile.edges = DirectEdgeRenderer{
    gl::VertexArray::move(std::move(edgeVertices)), gl::PrimType::Lines};
  tile.builtFrom = source;
  tile.valid = true;
}

} // namespace tb::render
