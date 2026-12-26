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

#include "lit/SinkBridgeBackend.h"

#include "lit/EngineGeometry.h"
#include "lit/LitDepthReprojection.h"
#include "sink_render_bridge.h"

#include "vm/vec.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace tb::lit
{
namespace
{

constexpr double kWorldChunkSize = 512.0;

constexpr srb_handle_t kHandleWorldChunkBase = 0x1000000000000000ull;
constexpr srb_handle_t kHandleEntityMeshBase = 0x2000000000000000ull;
constexpr srb_handle_t kHandleObjectBase = 0x3000000000000000ull;
constexpr srb_handle_t kHandleCustomMeshBase = 0x4000000000000000ull;

std::string toLowerAscii(const std::string_view s)
{
  std::string out;
  out.reserve(s.size());
  for (const char ch : s)
  {
    out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
  }
  return out;
}

bool equalsIgnoreCase(const std::string_view a, const std::string_view b)
{
  if (a.size() != b.size())
  {
    return false;
  }
  for (std::size_t i = 0; i < a.size(); ++i)
  {
    if (
      std::tolower(static_cast<unsigned char>(a[i]))
      != std::tolower(static_cast<unsigned char>(b[i])))
    {
      return false;
    }
  }
  return true;
}

bool startsWithIgnoreCase(const std::string_view s, const std::string_view prefix)
{
  if (s.size() < prefix.size())
  {
    return false;
  }
  return equalsIgnoreCase(s.substr(0, prefix.size()), prefix);
}

bool isOriginMaterial(const std::string_view normalizedMaterial)
{
  return equalsIgnoreCase(normalizedMaterial, "textures/common/origin");
}

bool isNonRenderableToolMaterial(const std::string_view normalizedMaterial)
{
  static constexpr std::array<std::string_view, 11> kSkip = {
    "textures/common/origin",
    "textures/common/clip",
    "textures/common/playerclip",
    "textures/common/monsterclip",
    "textures/common/visportal",
    "textures/common/areaportal",
    "textures/common/aassolid",
    "textures/common/aasobstacle",
    "textures/common/trigger",
    "textures/common/nodraw",
    "textures/common/nodrawsolid",
  };
  for (const auto m : kSkip)
  {
    if (equalsIgnoreCase(normalizedMaterial, m))
    {
      return true;
    }
  }
  return false;
}

bool parseVec3(const std::string_view text, vm::vec3f& out)
{
  std::string buf{text};
  float x = 0.0f;
  float y = 0.0f;
  float z = 0.0f;
  if (std::sscanf(buf.c_str(), "%f %f %f", &x, &y, &z) == 3)
  {
    out = vm::vec3f{x, y, z};
    return true;
  }
  return false;
}

std::string formatVec3(const vm::vec3f& v)
{
  char buf[96];
  std::snprintf(buf, sizeof(buf), "%.4f %.4f %.4f", v.x(), v.y(), v.z());
  return std::string{buf};
}

vm::vec3f normalizeSafe(const vm::vec3f& v, const vm::vec3f& fallback)
{
  const float lenSq = v.x() * v.x() + v.y() * v.y() + v.z() * v.z();
  if (lenSq <= 1e-12f || !std::isfinite(lenSq))
  {
    return fallback;
  }
  const float invLen = 1.0f / std::sqrt(lenSq);
  return vm::vec3f{v.x() * invLen, v.y() * invLen, v.z() * invLen};
}

struct CellCoord
{
  int x = 0;
  int y = 0;
  int z = 0;

  bool operator==(const CellCoord& o) const = default;
};

struct CellCoordHash
{
  std::size_t operator()(const CellCoord& c) const noexcept
  {
    std::size_t h = static_cast<std::size_t>(static_cast<std::uint32_t>(c.x)) * 73856093u;
    h ^= static_cast<std::size_t>(static_cast<std::uint32_t>(c.y)) * 19349663u;
    h ^= static_cast<std::size_t>(static_cast<std::uint32_t>(c.z)) * 83492791u;
    return h;
  }
};

CellCoord chunkForPoint(const vm::vec3d& p)
{
  return CellCoord{
    static_cast<int>(std::floor(p.x() / kWorldChunkSize)),
    static_cast<int>(std::floor(p.y() / kWorldChunkSize)),
    static_cast<int>(std::floor(p.z() / kWorldChunkSize)),
  };
}

struct StoredEntity
{
  PreviewId id = NoPreviewId;
  std::string classname;
  std::vector<std::pair<std::string, std::string>> keys;
  bool visible = true;
  bool hasPointNode = false;
  bool isLightNode = false;

  std::optional<std::string_view> findKey(const std::string_view key) const
  {
    // Doom 3 idDict semantics: case-insensitive, last entry wins.
    for (auto it = keys.rbegin(); it != keys.rend(); ++it)
    {
      if (equalsIgnoreCase(it->first, key))
      {
        return std::string_view{it->second};
      }
    }
    return std::nullopt;
  }
};

struct StoredFace
{
  std::string material;
  std::vector<vm::vec3d> polygon;
  vm::vec3f normal{0.0f, 0.0f, 1.0f};
  vm::vec3f uAxis{1.0f, 0.0f, 0.0f};
  vm::vec3f vAxis{0.0f, 1.0f, 0.0f};
  vm::vec2f offset{0.0f, 0.0f};
  vm::vec2f scale{1.0f, 1.0f};
};

struct StoredBrush
{
  PreviewId id = NoPreviewId;
  PreviewId entity = NoPreviewId;
  bool visible = true;
  bool isOriginBrush = false;
  std::vector<StoredFace> faces;
  vm::vec3d centroid{0.0, 0.0, 0.0};
  vm::vec3f minBounds{0.0f, 0.0f, 0.0f};
  vm::vec3f maxBounds{0.0f, 0.0f, 0.0f};
  bool hasBounds = false;
  CellCoord cell{};
};

struct StoredPatch
{
  PreviewId id = NoPreviewId;
  PreviewId entity = NoPreviewId;
  bool visible = true;
  std::string material;
  std::uint32_t rows = 0;
  std::uint32_t columns = 0;
  bool explicitSubdivisions = false;
  std::uint32_t horizontalSubdivisions = 0;
  std::uint32_t verticalSubdivisions = 0;
  std::vector<vm::vec<double, 5>> controlPoints;
  vm::vec3d centroid{0.0, 0.0, 0.0};
  vm::vec3f minBounds{0.0f, 0.0f, 0.0f};
  vm::vec3f maxBounds{0.0f, 0.0f, 0.0f};
  bool hasBounds = false;
  CellCoord cell{};
};

struct SurfaceAccum
{
  std::vector<srb_vertex_t> verts;
  std::vector<std::uint32_t> indices;
  std::uint32_t vertexFlags = SRB_VFLAG_HAS_NORMAL | SRB_VFLAG_HAS_COLOR;
};

struct SurfaceBucketKey
{
  std::string material;
  std::uint32_t vertexFlags = 0;

  bool operator==(const SurfaceBucketKey& o) const = default;
};

struct SurfaceBucketKeyHash
{
  std::size_t operator()(const SurfaceBucketKey& k) const noexcept
  {
    return std::hash<std::string>{}(k.material) ^ (static_cast<std::size_t>(k.vertexFlags) << 1);
  }
};

void appendStoredFaceToSurface(const StoredFace& face, SurfaceAccum& out)
{
  if (face.polygon.size() < 3)
  {
    return;
  }
  const auto base = static_cast<std::uint32_t>(out.verts.size());
  const float uScale = (std::abs(face.scale.x()) > 1e-6f) ? face.scale.x() : 1.0f;
  const float vScale = (std::abs(face.scale.y()) > 1e-6f) ? face.scale.y() : 1.0f;
  const float invUScale = 1.0f / uScale;
  const float invVScale = 1.0f / vScale;

  // TrenchBroom BrushFace::polygon winds CCW; reverse to Doom 3 CW idWinding order.
  const std::size_t n = face.polygon.size();
  out.verts.reserve(out.verts.size() + n);
  for (std::size_t idx = 0; idx < n; ++idx)
  {
    const auto& p = face.polygon[n - 1 - idx];
    srb_vertex_t v{};
    v.pos[0] = static_cast<float>(p.x());
    v.pos[1] = static_cast<float>(p.y());
    v.pos[2] = static_cast<float>(p.z());
    v.uv[0] = (v.pos[0] * face.uAxis.x() + v.pos[1] * face.uAxis.y() + v.pos[2] * face.uAxis.z())
                * invUScale
              + face.offset.x();
    v.uv[1] = (v.pos[0] * face.vAxis.x() + v.pos[1] * face.vAxis.y() + v.pos[2] * face.vAxis.z())
                * invVScale
              + face.offset.y();
    v.normal[0] = face.normal.x();
    v.normal[1] = face.normal.y();
    v.normal[2] = face.normal.z();
    v.tangent[0] = 1.0f;
    v.tangent[1] = 0.0f;
    v.tangent[2] = 0.0f;
    v.tangent[3] = 1.0f;
    v.color[0] = 255;
    v.color[1] = 255;
    v.color[2] = 255;
    v.color[3] = 255;
    out.verts.push_back(v);
  }

  out.indices.reserve(out.indices.size() + (n - 2) * 3);
  for (std::size_t i = 2; i < n; ++i)
  {
    out.indices.push_back(base);
    out.indices.push_back(base + static_cast<std::uint32_t>(i - 1));
    out.indices.push_back(base + static_cast<std::uint32_t>(i));
  }
}

void appendStoredPatchToSurface(const StoredPatch& patch, SurfaceAccum& out)
{
  SnapshotPatch sp{};
  sp.rows = patch.rows;
  sp.columns = patch.columns;
  sp.controlPoints = SnapshotRange{0u, static_cast<std::uint32_t>(patch.controlPoints.size())};
  sp.explicitSubdivisions = patch.explicitSubdivisions;
  sp.horizontalSubdivisions = patch.horizontalSubdivisions;
  sp.verticalSubdivisions = patch.verticalSubdivisions;

  subdividePatchForBridge(sp, patch.controlPoints, out.verts, out.indices, nullptr);
}

enum class BridgeEntityRole
{
  None,
  Worldspawn,
  ObjectLight,
  ObjectFxVolume,
  ObjectMediaVolume,
  ObjectEnvProbe,
  ObjectFx,
  ObjectEntity,
};

BridgeEntityRole classifyEntityRole(const StoredEntity& ent, const bool hasBrushGeometry)
{
  if (equalsIgnoreCase(ent.classname, "worldspawn"))
  {
    return BridgeEntityRole::Worldspawn;
  }
  if (
    ent.isLightNode || equalsIgnoreCase(ent.classname, "light")
    || startsWithIgnoreCase(ent.classname, "light_"))
  {
    return BridgeEntityRole::ObjectLight;
  }
  if (
    equalsIgnoreCase(ent.classname, "fx_volume")
    || equalsIgnoreCase(ent.classname, "func_fx_volume")
    || startsWithIgnoreCase(ent.classname, "fx_volume_")
    || startsWithIgnoreCase(ent.classname, "func_fx_volume_"))
  {
    return BridgeEntityRole::ObjectFxVolume;
  }
  if (
    equalsIgnoreCase(ent.classname, "func_mediavolume")
    || startsWithIgnoreCase(ent.classname, "func_mediavolume_"))
  {
    return BridgeEntityRole::ObjectMediaVolume;
  }
  if (
    equalsIgnoreCase(ent.classname, "env_probe")
    || equalsIgnoreCase(ent.classname, "env_cubemap")
    || startsWithIgnoreCase(ent.classname, "env_probe_"))
  {
    return BridgeEntityRole::ObjectEnvProbe;
  }
  if (
    equalsIgnoreCase(ent.classname, "func_fx")
    || startsWithIgnoreCase(ent.classname, "func_fx_"))
  {
    return BridgeEntityRole::ObjectFx;
  }
  if (
    equalsIgnoreCase(ent.classname, "func_group")
    || equalsIgnoreCase(ent.classname, "info_null"))
  {
    return BridgeEntityRole::None;
  }

  // Send ALL non-brush point entities to Sink so DECL_ENTITYDEF resolves models (MD5/GLTF/LWO/ASE),
  // particles, smoke, beams, sprites, FX, volumes, and decals. Non-visual logic entities (such as
  // info_player_start or target_null) resolve to hModel == NULL && fxRunner == NULL at zero draw cost.
  if (!hasBrushGeometry)
  {
    return BridgeEntityRole::ObjectEntity;
  }

  // Brush entities can also carry an external (non-inline) model or attached FX/particles/decals.
  if (const auto model = ent.findKey("model"); model.has_value() && !model->empty())
  {
    const auto name = ent.findKey("name");
    const bool isInlineBrushModel =
      (*model)[0] == '*' || (name.has_value() && equalsIgnoreCase(*model, *name));
    if (!isInlineBrushModel)
    {
      return BridgeEntityRole::ObjectEntity;
    }
  }
  if (
    ent.findKey("fx").has_value() || ent.findKey("smoke").has_value()
    || ent.findKey("particle").has_value() || ent.findKey("mtr_splat").has_value())
  {
    return BridgeEntityRole::ObjectEntity;
  }

  return BridgeEntityRole::None;
}

srb_object_kind_t toSrbObjectKind(const BridgeEntityRole role)
{
  switch (role)
  {
  case BridgeEntityRole::ObjectLight:
    return SRB_OBJ_LIGHT;
  case BridgeEntityRole::ObjectFxVolume:
    return SRB_OBJ_FX_VOLUME;
  case BridgeEntityRole::ObjectMediaVolume:
    return SRB_OBJ_MEDIA_VOL;
  case BridgeEntityRole::ObjectEnvProbe:
    return SRB_OBJ_ENV_PROBE;
  case BridgeEntityRole::ObjectFx:
    return SRB_OBJ_FX;
  case BridgeEntityRole::ObjectEntity:
  case BridgeEntityRole::Worldspawn:
  case BridgeEntityRole::None:
    return SRB_OBJ_ENTITY;
  }
  return SRB_OBJ_ENTITY;
}

static std::string toVfsMapName(const std::optional<std::string>& mapPath)
{
  if (!mapPath.has_value() || mapPath->empty())
  {
    return "sinkbroom_live";
  }
  std::string s = *mapPath;
  for (char& ch : s)
  {
    if (ch == '\\')
    {
      ch = '/';
    }
  }
  std::string lower = toLowerAscii(s);
  const std::size_t mapsPos = lower.rfind("/maps/");
  if (mapsPos != std::string::npos)
  {
    s = s.substr(mapsPos + 1u);
  }
  else if (startsWithIgnoreCase(lower, "maps/"))
  {
    // already VFS-relative
  }
  else
  {
    const std::size_t slash = s.rfind('/');
    s = (slash != std::string::npos) ? ("maps/" + s.substr(slash + 1u)) : ("maps/" + s);
  }
  if (s.size() > 4u && equalsIgnoreCase(std::string_view{s}.substr(s.size() - 4u), ".map"))
  {
    s.resize(s.size() - 4u);
  }
  return s.empty() ? std::string{"sinkbroom_live"} : s;
}

static bool litCameraNearlyEqual(const LitCamera& a, const LitCamera& b)
{
  auto nearVec = [](const vm::vec3f& u, const vm::vec3f& v) {
    return std::abs(u.x() - v.x()) <= 1e-5f && std::abs(u.y() - v.y()) <= 1e-5f
           && std::abs(u.z() - v.z()) <= 1e-5f;
  };
  return nearVec(a.position, b.position) && nearVec(a.direction, b.direction)
         && nearVec(a.right, b.right) && nearVec(a.up, b.up)
         && std::abs(a.zoomedFovDeg - b.zoomedFovDeg) <= 1e-4f
         && std::abs(a.nearPlane - b.nearPlane) <= 1e-4f
         && std::abs(a.farPlane - b.farPlane) <= 1e-3f
         && a.viewportWidthPx == b.viewportWidthPx
         && a.viewportHeightPx == b.viewportHeightPx;
}

class BridgeSceneState
{
public:
  void clear(srb_context_t* ctx, const std::string& sceneName = "sinkbroom_live")
  {
    m_entities.clear();
    m_brushes.clear();
    m_patches.clear();
    m_chunkHandles.clear();
    m_activeEntityMeshes.clear();
    m_activeObjects.clear();
    m_activeFxHandles.clear();
    m_customMeshHandles.clear();
    m_worldspawnId = NoPreviewId;
    m_nextChunkId = 1;
    m_currentVfsMapName = sceneName.empty() ? std::string{"sinkbroom_live"} : sceneName;
    if (ctx)
    {
      srb_world_clear(ctx, m_currentVfsMapName.c_str());
    }
  }

  void triggerAllFx(srb_context_t* ctx, const std::uint32_t timeMs) const
  {
    if (!ctx)
    {
      return;
    }
    // Handle 0 restarts all active FX instances, FX volumes, and particle entities in Sink.
    srb_fx_trigger(ctx, 0u, timeMs);
  }

  void upsertCustomMesh(
    srb_context_t* ctx,
    const std::uint64_t customHandle,
    const std::vector<LitCustomSurface>& surfaces,
    const vm::vec3f& origin,
    const std::array<float, 9>& axis3x3)
  {
    if (!ctx)
    {
      return;
    }
    const srb_handle_t wireHandle =
      kHandleCustomMeshBase | (customHandle & 0x0FFFFFFFFFFFFFFFull);

    std::vector<std::string> matNames;
    std::vector<std::vector<srb_vertex_t>> vertStorage;
    std::vector<const std::vector<std::uint32_t>*> indexStorage;
    std::vector<std::uint32_t> flagsStorage;
    matNames.reserve(surfaces.size());
    vertStorage.reserve(surfaces.size());
    indexStorage.reserve(surfaces.size());
    flagsStorage.reserve(surfaces.size());

    for (const auto& surf : surfaces)
    {
      if (surf.vertices.empty() || surf.indices.size() < 3u)
      {
        continue;
      }

      matNames.push_back(normalizeBridgeMaterialName(surf.materialName));

      std::vector<srb_vertex_t> verts;
      verts.reserve(surf.vertices.size());
      for (const auto& sv : surf.vertices)
      {
        srb_vertex_t dv{};
        dv.pos[0] = sv.pos.x();
        dv.pos[1] = sv.pos.y();
        dv.pos[2] = sv.pos.z();
        dv.uv[0] = sv.uv.x();
        dv.uv[1] = sv.uv.y();
        dv.normal[0] = sv.normal.x();
        dv.normal[1] = sv.normal.y();
        dv.normal[2] = sv.normal.z();
        dv.tangent[0] = sv.tangent.x();
        dv.tangent[1] = sv.tangent.y();
        dv.tangent[2] = sv.tangent.z();
        dv.tangent[3] = sv.tangent.w();
        dv.color[0] = sv.color[0];
        dv.color[1] = sv.color[1];
        dv.color[2] = sv.color[2];
        dv.color[3] = sv.color[3];
        verts.push_back(dv);
      }
      vertStorage.push_back(std::move(verts));
      indexStorage.push_back(&surf.indices);

      std::uint32_t vflags = 0u;
      if (surf.hasNormal)
      {
        vflags |= SRB_VFLAG_HAS_NORMAL;
      }
      if (surf.hasTangent)
      {
        vflags |= SRB_VFLAG_HAS_TANGENT;
      }
      if (surf.hasColor)
      {
        vflags |= SRB_VFLAG_HAS_COLOR;
      }
      if (surf.texelUv)
      {
        vflags |= SRB_VFLAG_TEXEL_UV;
      }
      flagsStorage.push_back(vflags);
    }

    if (matNames.empty())
    {
      if (m_customMeshHandles.erase(wireHandle) > 0)
      {
        srb_mesh_destroy(ctx, wireHandle);
      }
      return;
    }

    std::vector<srb_surface_desc_t> srbSurfs;
    srbSurfs.reserve(matNames.size());
    for (std::size_t i = 0; i < matNames.size(); ++i)
    {
      srb_surface_desc_t sd{};
      sd.material_name = matNames[i].c_str();
      sd.verts = vertStorage[i].data();
      sd.num_verts = static_cast<std::uint32_t>(vertStorage[i].size());
      sd.indices = indexStorage[i]->data();
      sd.num_indices = static_cast<std::uint32_t>(indexStorage[i]->size());
      sd.vertex_flags = flagsStorage[i];
      srbSurfs.push_back(sd);
    }

    const float org[3] = {origin.x(), origin.y(), origin.z()};
    srb_mesh_upsert(
      ctx,
      wireHandle,
      srbSurfs.data(),
      static_cast<std::uint32_t>(srbSurfs.size()),
      org,
      axis3x3.data(),
      0u);
    m_customMeshHandles.insert(wireHandle);
  }

  void destroyCustomMesh(srb_context_t* ctx, const std::uint64_t customHandle)
  {
    const srb_handle_t wireHandle =
      kHandleCustomMeshBase | (customHandle & 0x0FFFFFFFFFFFFFFFull);
    if (m_customMeshHandles.erase(wireHandle) > 0 && ctx)
    {
      srb_mesh_destroy(ctx, wireHandle);
    }
  }

  bool ingestSnapshot(srb_context_t* ctx, const Snapshot& snap)
  {
    if (!ctx)
    {
      return false;
    }

    std::unordered_set<CellCoord, CellCoordHash> dirtyWorldChunks;
    std::unordered_set<PreviewId> dirtyEntities;
    bool worldspawnDirty = false;
    bool targetEntityChanged = false;

    // 1. Process removals first (nodes and entities)
    for (const PreviewId id : snap.removed)
    {
      if (const auto bit = m_brushes.find(id); bit != m_brushes.end())
      {
        const PreviewId entId = bit->second.entity;
        if (entId == m_worldspawnId || isWorldspawnEntity(entId))
        {
          dirtyWorldChunks.insert(bit->second.cell);
        }
        else
        {
          dirtyEntities.insert(entId);
        }
        m_brushes.erase(bit);
      }

      if (const auto pit = m_patches.find(id); pit != m_patches.end())
      {
        const PreviewId entId = pit->second.entity;
        if (entId == m_worldspawnId || isWorldspawnEntity(entId))
        {
          dirtyWorldChunks.insert(pit->second.cell);
        }
        else
        {
          dirtyEntities.insert(entId);
        }
        m_patches.erase(pit);
      }

      if (const auto eit = m_entities.find(id); eit != m_entities.end())
      {
        if (eit->second.findKey("name").has_value())
        {
          targetEntityChanged = true;
        }
        m_entities.erase(eit);
        destroyEntityArtifacts(ctx, id);
      }
    }

    // 2. Upsert entities
    for (const auto& se : snap.entities)
    {
      auto& ent = m_entities[se.id];
      const bool hadName = ent.findKey("name").has_value();
      ent.id = se.id;
      ent.classname = std::string{snap.string(se.classname)};
      ent.keys.clear();
      ent.keys.reserve(se.keys.count);
      const std::uint32_t kEnd = std::min<std::uint32_t>(
        se.keys.first + se.keys.count, static_cast<std::uint32_t>(snap.keyValues.size()));
      for (std::uint32_t ki = se.keys.first; ki < kEnd; ++ki)
      {
        const auto& kv = snap.keyValues[ki];
        ent.keys.emplace_back(
          std::string{snap.string(kv.key)}, std::string{snap.string(kv.value)});
      }

      if (equalsIgnoreCase(ent.classname, "worldspawn"))
      {
        m_worldspawnId = se.id;
        worldspawnDirty = true;
      }
      else
      {
        dirtyEntities.insert(se.id);
      }

      if (hadName || ent.findKey("name").has_value())
      {
        targetEntityChanged = true;
      }
    }

    // 3. Upsert nodes (brushes, patches, point entities, lights)
    for (const auto& node : snap.nodes)
    {
      if (node.kind == SnapshotNodeKind::Brush)
      {
        if (const auto oldIt = m_brushes.find(node.id); oldIt != m_brushes.end())
        {
          if (oldIt->second.entity == m_worldspawnId || isWorldspawnEntity(oldIt->second.entity))
          {
            dirtyWorldChunks.insert(oldIt->second.cell);
          }
          else
          {
            dirtyEntities.insert(oldIt->second.entity);
          }
        }

        StoredBrush brush;
        brush.id = node.id;
        brush.entity = node.entity;
        brush.visible = node.visible;

        vm::vec3d sum{0.0, 0.0, 0.0};
        std::size_t vertCount = 0;
        vm::vec3f bMin{
          std::numeric_limits<float>::max(),
          std::numeric_limits<float>::max(),
          std::numeric_limits<float>::max()};
        vm::vec3f bMax{
          std::numeric_limits<float>::lowest(),
          std::numeric_limits<float>::lowest(),
          std::numeric_limits<float>::lowest()};

        const std::uint32_t fEnd = std::min<std::uint32_t>(
          node.elements.first + node.elements.count,
          static_cast<std::uint32_t>(snap.faces.size()));
        brush.faces.reserve(fEnd - node.elements.first);
        for (std::uint32_t fi = node.elements.first; fi < fEnd; ++fi)
        {
          const auto& sf = snap.faces[fi];
          StoredFace face;
          face.material = normalizeBridgeMaterialName(snap.string(sf.material));
          if (isOriginMaterial(face.material))
          {
            brush.isOriginBrush = true;
          }
          face.normal = normalizeSafe(
            vm::vec3f{
              static_cast<float>(sf.plane.normal.x()),
              static_cast<float>(sf.plane.normal.y()),
              static_cast<float>(sf.plane.normal.z())},
            vm::vec3f{0.0f, 0.0f, 1.0f});
          face.uAxis = sf.uAxis;
          face.vAxis = sf.vAxis;
          face.offset = sf.offset;
          face.scale = sf.scale;

          const std::uint32_t vEnd = std::min<std::uint32_t>(
            sf.polygon.first + sf.polygon.count,
            static_cast<std::uint32_t>(snap.vertices.size()));
          face.polygon.reserve(vEnd - sf.polygon.first);
          for (std::uint32_t vi = sf.polygon.first; vi < vEnd; ++vi)
          {
            const auto& pt = snap.vertices[vi];
            face.polygon.push_back(pt);
            sum = sum + pt;
            ++vertCount;
            const float px = static_cast<float>(pt.x());
            const float py = static_cast<float>(pt.y());
            const float pz = static_cast<float>(pt.z());
            bMin = vm::vec3f{
              std::min(bMin.x(), px), std::min(bMin.y(), py), std::min(bMin.z(), pz)};
            bMax = vm::vec3f{
              std::max(bMax.x(), px), std::max(bMax.y(), py), std::max(bMax.z(), pz)};
          }
          brush.faces.push_back(std::move(face));
        }

        if (vertCount > 0)
        {
          brush.centroid = sum / static_cast<double>(vertCount);
          brush.minBounds = bMin;
          brush.maxBounds = bMax;
          brush.hasBounds = true;
        }
        brush.cell = chunkForPoint(brush.centroid);

        if (brush.entity == m_worldspawnId || isWorldspawnEntity(brush.entity))
        {
          dirtyWorldChunks.insert(brush.cell);
        }
        else
        {
          dirtyEntities.insert(brush.entity);
        }
        m_brushes[node.id] = std::move(brush);
      }
      else if (node.kind == SnapshotNodeKind::Patch)
      {
        if (const auto oldIt = m_patches.find(node.id); oldIt != m_patches.end())
        {
          if (oldIt->second.entity == m_worldspawnId || isWorldspawnEntity(oldIt->second.entity))
          {
            dirtyWorldChunks.insert(oldIt->second.cell);
          }
          else
          {
            dirtyEntities.insert(oldIt->second.entity);
          }
        }

        if (node.elements.count > 0 && node.elements.first < snap.patches.size())
        {
          const auto& sp = snap.patches[node.elements.first];
          StoredPatch patch;
          patch.id = node.id;
          patch.entity = node.entity;
          patch.visible = node.visible;
          patch.material = normalizeBridgeMaterialName(snap.string(sp.material));
          patch.rows = sp.rows;
          patch.columns = sp.columns;
          patch.explicitSubdivisions = sp.explicitSubdivisions;
          patch.horizontalSubdivisions = sp.horizontalSubdivisions;
          patch.verticalSubdivisions = sp.verticalSubdivisions;

          vm::vec3d sum{0.0, 0.0, 0.0};
          vm::vec3f bMin{
            std::numeric_limits<float>::max(),
            std::numeric_limits<float>::max(),
            std::numeric_limits<float>::max()};
          vm::vec3f bMax{
            std::numeric_limits<float>::lowest(),
            std::numeric_limits<float>::lowest(),
            std::numeric_limits<float>::lowest()};

          const std::uint32_t cEnd = std::min<std::uint32_t>(
            sp.controlPoints.first + sp.controlPoints.count,
            static_cast<std::uint32_t>(snap.controlPoints.size()));
          patch.controlPoints.reserve(cEnd - sp.controlPoints.first);
          for (std::uint32_t ci = sp.controlPoints.first; ci < cEnd; ++ci)
          {
            const auto& cp = snap.controlPoints[ci];
            patch.controlPoints.push_back(cp);
            sum = sum + vm::vec3d{cp[0], cp[1], cp[2]};
            const float px = static_cast<float>(cp[0]);
            const float py = static_cast<float>(cp[1]);
            const float pz = static_cast<float>(cp[2]);
            bMin = vm::vec3f{
              std::min(bMin.x(), px), std::min(bMin.y(), py), std::min(bMin.z(), pz)};
            bMax = vm::vec3f{
              std::max(bMax.x(), px), std::max(bMax.y(), py), std::max(bMax.z(), pz)};
          }

          if (!patch.controlPoints.empty())
          {
            patch.centroid = sum / static_cast<double>(patch.controlPoints.size());
            patch.minBounds = bMin;
            patch.maxBounds = bMax;
            patch.hasBounds = true;
          }
          patch.cell = chunkForPoint(patch.centroid);

          if (patch.entity == m_worldspawnId || isWorldspawnEntity(patch.entity))
          {
            dirtyWorldChunks.insert(patch.cell);
          }
          else
          {
            dirtyEntities.insert(patch.entity);
          }
          m_patches[node.id] = std::move(patch);
        }
      }
      else if (
        node.kind == SnapshotNodeKind::PointEntity || node.kind == SnapshotNodeKind::Light)
      {
        const PreviewId entId = (node.entity != NoPreviewId) ? node.entity : node.id;
        auto& ent = m_entities[entId];
        ent.id = entId;
        ent.visible = node.visible;
        ent.hasPointNode = true;
        ent.isLightNode = (node.kind == SnapshotNodeKind::Light);
        dirtyEntities.insert(entId);
      }
    }

    // If any named entity changed, re-sync all non-worldspawn entities referencing a "target"
    if (targetEntityChanged)
    {
      for (const auto& [entId, ent] : m_entities)
      {
        if (entId != m_worldspawnId && !equalsIgnoreCase(ent.classname, "worldspawn")
            && ent.findKey("target").has_value())
        {
          dirtyEntities.insert(entId);
        }
      }
    }

    // Handle same-generation mapPath update (e.g. Ctrl+S Save As) non-destructively via _srb_map_name
    bool mapNameChanged = false;
    if (snap.mapPath.has_value() && !snap.mapPath->empty())
    {
      const std::string nextVfsName = toVfsMapName(snap.mapPath);
      if (nextVfsName != m_currentVfsMapName)
      {
        m_currentVfsMapName = nextVfsName;
        mapNameChanged = true;
      }
    }

    // 4. Push worldspawn spawnargs
    if ((worldspawnDirty || mapNameChanged) && (m_worldspawnId != NoPreviewId || mapNameChanged))
    {
      std::vector<srb_kv_t> kvs;
      if (const auto it = m_entities.find(m_worldspawnId); it != m_entities.end())
      {
        kvs.reserve(it->second.keys.size() + (mapNameChanged ? 1u : 0u));
        for (const auto& [k, v] : it->second.keys)
        {
          kvs.push_back(srb_kv_t{k.c_str(), v.c_str()});
        }
      }
      if (mapNameChanged && !m_currentVfsMapName.empty())
      {
        kvs.push_back(srb_kv_t{"_srb_map_name", m_currentVfsMapName.c_str()});
      }
      srb_dict_t dict{kvs.empty() ? nullptr : kvs.data(), static_cast<std::uint32_t>(kvs.size())};
      srb_worldspawn_set(ctx, &dict);
    }

    // 5. Rebuild dirty worldspawn geometry chunks
    for (const CellCoord& cell : dirtyWorldChunks)
    {
      rebuildWorldChunk(ctx, cell);
    }

    // 6. Rebuild dirty non-worldspawn entities (objects + brush-entity meshes)
    for (const PreviewId entId : dirtyEntities)
    {
      if (entId == m_worldspawnId || isWorldspawnEntity(entId))
      {
        continue;
      }
      syncEntity(ctx, entId);
    }

    return true;
  }

private:
  bool isWorldspawnEntity(const PreviewId id) const
  {
    if (id == NoPreviewId)
    {
      return true;
    }
    if (const auto it = m_entities.find(id); it != m_entities.end())
    {
      return equalsIgnoreCase(it->second.classname, "worldspawn");
    }
    return false;
  }

  void destroyEntityArtifacts(srb_context_t* ctx, const PreviewId entId)
  {
    const srb_handle_t meshHandle = kHandleEntityMeshBase | entId;
    if (m_activeEntityMeshes.erase(meshHandle) > 0)
    {
      srb_mesh_destroy(ctx, meshHandle);
    }
    const srb_handle_t objHandle = kHandleObjectBase | entId;
    if (m_activeObjects.erase(objHandle) > 0)
    {
      srb_object_destroy(ctx, objHandle);
    }
    m_activeFxHandles.erase(objHandle);
  }

  void uploadMeshBuckets(
    srb_context_t* ctx,
    const srb_handle_t handle,
    const std::unordered_map<SurfaceBucketKey, SurfaceAccum, SurfaceBucketKeyHash>& buckets,
    std::unordered_set<srb_handle_t>* activeSet)
  {
    std::vector<srb_surface_desc_t> surfs;
    surfs.reserve(buckets.size());
    for (const auto& [key, accum] : buckets)
    {
      if (accum.verts.empty() || accum.indices.empty())
      {
        continue;
      }
      srb_surface_desc_t sd{};
      sd.material_name = key.material.c_str();
      sd.verts = accum.verts.data();
      sd.num_verts = static_cast<std::uint32_t>(accum.verts.size());
      sd.indices = accum.indices.data();
      sd.num_indices = static_cast<std::uint32_t>(accum.indices.size());
      sd.vertex_flags = key.vertexFlags;
      surfs.push_back(sd);
    }

    if (surfs.empty())
    {
      if (!activeSet || activeSet->erase(handle) > 0)
      {
        srb_mesh_destroy(ctx, handle);
      }
      return;
    }

    srb_mesh_upsert(
      ctx,
      handle,
      surfs.data(),
      static_cast<std::uint32_t>(surfs.size()),
      nullptr,
      nullptr,
      0u);
    if (activeSet)
    {
      activeSet->insert(handle);
    }
  }

  void rebuildWorldChunk(srb_context_t* ctx, const CellCoord& cell)
  {
    std::unordered_map<SurfaceBucketKey, SurfaceAccum, SurfaceBucketKeyHash> buckets;

    for (const auto& [id, brush] : m_brushes)
    {
      if (
        !brush.visible || brush.isOriginBrush
        || !(brush.entity == m_worldspawnId || isWorldspawnEntity(brush.entity))
        || !(brush.cell == cell))
      {
        continue;
      }
      for (const auto& face : brush.faces)
      {
        if (isNonRenderableToolMaterial(face.material))
        {
          continue;
        }
        const SurfaceBucketKey key{
          face.material, SRB_VFLAG_HAS_NORMAL | SRB_VFLAG_HAS_COLOR | SRB_VFLAG_TEXEL_UV};
        appendStoredFaceToSurface(face, buckets[key]);
      }
    }

    for (const auto& [id, patch] : m_patches)
    {
      if (
        !patch.visible
        || !(patch.entity == m_worldspawnId || isWorldspawnEntity(patch.entity))
        || !(patch.cell == cell))
      {
        continue;
      }
      if (isNonRenderableToolMaterial(patch.material))
      {
        continue;
      }
      const SurfaceBucketKey key{patch.material, SRB_VFLAG_HAS_NORMAL | SRB_VFLAG_HAS_COLOR};
      appendStoredPatchToSurface(patch, buckets[key]);
    }

    auto hit = m_chunkHandles.find(cell);
    if (buckets.empty())
    {
      if (hit != m_chunkHandles.end())
      {
        srb_mesh_destroy(ctx, hit->second);
        m_chunkHandles.erase(hit);
      }
      return;
    }

    if (hit == m_chunkHandles.end())
    {
      const srb_handle_t h = kHandleWorldChunkBase | (m_nextChunkId++);
      hit = m_chunkHandles.emplace(cell, h).first;
    }
    uploadMeshBuckets(ctx, hit->second, buckets, nullptr);
  }

  std::optional<vm::vec3f> findEntityOriginByName(const std::string_view name) const
  {
    for (const auto& [id, ent] : m_entities)
    {
      const auto n = ent.findKey("name");
      if (n.has_value() && equalsIgnoreCase(*n, name))
      {
        vm::vec3f org;
        if (const auto o = ent.findKey("origin"); o.has_value() && parseVec3(*o, org))
        {
          return org;
        }
      }
    }
    return std::nullopt;
  }

  void syncEntity(srb_context_t* ctx, const PreviewId entId)
  {
    const auto eit = m_entities.find(entId);
    if (eit == m_entities.end())
    {
      destroyEntityArtifacts(ctx, entId);
      return;
    }
    const auto& ent = eit->second;

    // Gather visible brush/patch geometry belonging to this entity
    bool hasAnyBrush = false;
    bool anyBrushVisible = false;
    bool hasBounds = false;
    vm::vec3f bMin{
      std::numeric_limits<float>::max(),
      std::numeric_limits<float>::max(),
      std::numeric_limits<float>::max()};
    vm::vec3f bMax{
      std::numeric_limits<float>::lowest(),
      std::numeric_limits<float>::lowest(),
      std::numeric_limits<float>::lowest()};

    vm::vec3f originBrushSum{0.0f, 0.0f, 0.0f};
    int originBrushCount = 0;

    std::unordered_map<SurfaceBucketKey, SurfaceAccum, SurfaceBucketKeyHash> buckets;

    for (const auto& [bid, brush] : m_brushes)
    {
      if (brush.entity != entId)
      {
        continue;
      }
      hasAnyBrush = true;
      if (brush.isOriginBrush && brush.hasBounds)
      {
        originBrushSum = originBrushSum + (brush.minBounds + brush.maxBounds) * 0.5f;
        ++originBrushCount;
        continue;
      }
      if (!brush.visible)
      {
        continue;
      }
      anyBrushVisible = true;
      if (brush.hasBounds)
      {
        bMin = vm::vec3f{
          std::min(bMin.x(), brush.minBounds.x()),
          std::min(bMin.y(), brush.minBounds.y()),
          std::min(bMin.z(), brush.minBounds.z())};
        bMax = vm::vec3f{
          std::max(bMax.x(), brush.maxBounds.x()),
          std::max(bMax.y(), brush.maxBounds.y()),
          std::max(bMax.z(), brush.maxBounds.z())};
        hasBounds = true;
      }
      for (const auto& face : brush.faces)
      {
        if (isNonRenderableToolMaterial(face.material))
        {
          continue;
        }
        const SurfaceBucketKey key{
          face.material, SRB_VFLAG_HAS_NORMAL | SRB_VFLAG_HAS_COLOR | SRB_VFLAG_TEXEL_UV};
        appendStoredFaceToSurface(face, buckets[key]);
      }
    }

    for (const auto& [pid, patch] : m_patches)
    {
      if (patch.entity != entId)
      {
        continue;
      }
      hasAnyBrush = true;
      if (!patch.visible)
      {
        continue;
      }
      anyBrushVisible = true;
      if (patch.hasBounds)
      {
        bMin = vm::vec3f{
          std::min(bMin.x(), patch.minBounds.x()),
          std::min(bMin.y(), patch.minBounds.y()),
          std::min(bMin.z(), patch.minBounds.z())};
        bMax = vm::vec3f{
          std::max(bMax.x(), patch.maxBounds.x()),
          std::max(bMax.y(), patch.maxBounds.y()),
          std::max(bMax.z(), patch.maxBounds.z())};
        hasBounds = true;
      }
      if (!isNonRenderableToolMaterial(patch.material))
      {
        const SurfaceBucketKey key{patch.material, SRB_VFLAG_HAS_NORMAL | SRB_VFLAG_HAS_COLOR};
        appendStoredPatchToSurface(patch, buckets[key]);
      }
    }

    const BridgeEntityRole role = classifyEntityRole(ent, hasAnyBrush);
    const srb_handle_t meshHandle = kHandleEntityMeshBase | entId;
    const srb_handle_t objHandle = kHandleObjectBase | entId;

    const bool isVolumeEntity =
      (role == BridgeEntityRole::ObjectFxVolume || role == BridgeEntityRole::ObjectMediaVolume);

    // Non-volume brush entities upload their geometry as a bridge mesh
    if (hasAnyBrush && !isVolumeEntity)
    {
      uploadMeshBuckets(ctx, meshHandle, buckets, &m_activeEntityMeshes);
    }
    else if (m_activeEntityMeshes.erase(meshHandle) > 0)
    {
      srb_mesh_destroy(ctx, meshHandle);
    }

    // Check whether this entity should be an active SRB object (respect brush-entity visibility too)
    const bool objectVisible = hasAnyBrush ? anyBrushVisible : ent.visible;
    if (role == BridgeEntityRole::None || role == BridgeEntityRole::Worldspawn || !objectVisible)
    {
      if (m_activeObjects.erase(objHandle) > 0)
      {
        srb_object_destroy(ctx, objHandle);
      }
      m_activeFxHandles.erase(objHandle);
      return;
    }

    // Build spawnargs copy so we can inject derived spotlight targets or volume origins
    std::vector<std::pair<std::string, std::string>> synthKeys = ent.keys;
    auto hasKeyIn = [&](const std::string_view k) {
      for (const auto& [ek, ev] : synthKeys)
      {
        if (equalsIgnoreCase(ek, k))
        {
          return true;
        }
      }
      return false;
    };

    if (!hasKeyIn("classname") && !ent.classname.empty())
    {
      synthKeys.emplace_back("classname", ent.classname);
    }

    // Spotlight "target" -> "light_target" resolution
    if (
      role == BridgeEntityRole::ObjectLight && !hasKeyIn("light_target")
      && ent.findKey("target").has_value())
    {
      vm::vec3f lightOrigin{0.0f, 0.0f, 0.0f};
      const auto orgStr = ent.findKey("origin");
      const bool hasLightOrigin = orgStr.has_value() && parseVec3(*orgStr, lightOrigin);
      const auto targetOrigin = findEntityOriginByName(*ent.findKey("target"));
      if (hasLightOrigin && targetOrigin.has_value())
      {
        const vm::vec3f delta = *targetOrigin - lightOrigin;
        const float dist = std::sqrt(
          delta.x() * delta.x() + delta.y() * delta.y() + delta.z() * delta.z());
        if (dist > 1e-3f)
        {
          synthKeys.emplace_back("light_target", formatVec3(delta));
          if (!hasKeyIn("light_right") || !hasKeyIn("light_up"))
          {
            const vm::vec3f fwd = delta * (1.0f / dist);
            const vm::vec3f worldUp =
              (std::abs(fwd.z()) > 0.99f) ? vm::vec3f{1.0f, 0.0f, 0.0f}
                                          : vm::vec3f{0.0f, 0.0f, 1.0f};
            const vm::vec3f right = normalizeSafe(
              vm::vec3f{
                fwd.y() * worldUp.z() - fwd.z() * worldUp.y(),
                fwd.z() * worldUp.x() - fwd.x() * worldUp.z(),
                fwd.x() * worldUp.y() - fwd.y() * worldUp.x()},
              vm::vec3f{0.0f, -1.0f, 0.0f});
            const vm::vec3f up = normalizeSafe(
              vm::vec3f{
                right.y() * fwd.z() - right.z() * fwd.y(),
                right.z() * fwd.x() - right.x() * fwd.z(),
                right.x() * fwd.y() - right.y() * fwd.x()},
              vm::vec3f{0.0f, 0.0f, 1.0f});
            const float halfCone = dist * 0.5f;
            if (!hasKeyIn("light_right"))
            {
              synthKeys.emplace_back("light_right", formatVec3(right * halfCone));
            }
            if (!hasKeyIn("light_up"))
            {
              synthKeys.emplace_back("light_up", formatVec3(up * halfCone));
            }
          }
        }
      }
    }

    // func_beam* "target" -> "beam_target" and func_decal* "target" -> "decal_target"
    if (
      (equalsIgnoreCase(ent.classname, "func_beam")
       || startsWithIgnoreCase(ent.classname, "func_beam_"))
      && !hasKeyIn("beam_target") && ent.findKey("target").has_value())
    {
      if (const auto targetOrigin = findEntityOriginByName(*ent.findKey("target"));
          targetOrigin.has_value())
      {
        synthKeys.emplace_back("beam_target", formatVec3(*targetOrigin));
      }
    }
    if (
      (equalsIgnoreCase(ent.classname, "func_decal")
       || startsWithIgnoreCase(ent.classname, "func_decal_"))
      && !hasKeyIn("decal_target") && ent.findKey("target").has_value())
    {
      if (const auto targetOrigin = findEntityOriginByName(*ent.findKey("target"));
          targetOrigin.has_value())
      {
        synthKeys.emplace_back("decal_target", formatVec3(*targetOrigin));
      }
    }

    // Local bounds for fx_volume / func_mediavolume (and brush-entity origin resolution)
    float localBounds6[6] = {0, 0, 0, 0, 0, 0};
    const float* optBounds = nullptr;
    if (isVolumeEntity && hasBounds)
    {
      vm::vec3f entOrigin{0.0f, 0.0f, 0.0f};
      bool hasOrigin = false;
      if (originBrushCount > 0)
      {
        entOrigin = originBrushSum * (1.0f / static_cast<float>(originBrushCount));
        hasOrigin = true;
      }
      else if (const auto orgStr = ent.findKey("origin"); orgStr.has_value())
      {
        hasOrigin = parseVec3(*orgStr, entOrigin);
      }

      if (!hasOrigin)
      {
        entOrigin = (bMin + bMax) * 0.5f;
      }
      // Whenever an origin brush defines entOrigin or no "origin" key exists, always write it into synthKeys
      // so Sink does not read (0,0,0) while localBounds6 is shifted by -entOrigin!
      if (originBrushCount > 0 || !hasOrigin)
      {
        synthKeys.emplace_back("origin", formatVec3(entOrigin));
      }

      localBounds6[0] = bMin.x() - entOrigin.x();
      localBounds6[1] = bMin.y() - entOrigin.y();
      localBounds6[2] = bMin.z() - entOrigin.z();
      localBounds6[3] = bMax.x() - entOrigin.x();
      localBounds6[4] = bMax.y() - entOrigin.y();
      localBounds6[5] = bMax.z() - entOrigin.z();
      optBounds = localBounds6;
    }

    std::vector<srb_kv_t> kvs;
    kvs.reserve(synthKeys.size());
    for (const auto& [k, v] : synthKeys)
    {
      kvs.push_back(srb_kv_t{k.c_str(), v.c_str()});
    }
    srb_dict_t dict{kvs.empty() ? nullptr : kvs.data(), static_cast<std::uint32_t>(kvs.size())};

    srb_object_upsert(ctx, objHandle, toSrbObjectKind(role), &dict, optBounds);
    m_activeObjects.insert(objHandle);
    if (role == BridgeEntityRole::ObjectFx)
    {
      m_activeFxHandles.insert(objHandle);
    }
    else
    {
      m_activeFxHandles.erase(objHandle);
    }
  }

  PreviewId m_worldspawnId = NoPreviewId;
  std::uint64_t m_nextChunkId = 1;
  std::string m_currentVfsMapName = "sinkbroom_live";
  std::unordered_map<PreviewId, StoredEntity> m_entities;
  std::unordered_map<PreviewId, StoredBrush> m_brushes;
  std::unordered_map<PreviewId, StoredPatch> m_patches;
  std::unordered_map<CellCoord, srb_handle_t, CellCoordHash> m_chunkHandles;
  std::unordered_set<srb_handle_t> m_activeEntityMeshes;
  std::unordered_set<srb_handle_t> m_activeObjects;
  std::unordered_set<srb_handle_t> m_activeFxHandles;
  std::unordered_set<srb_handle_t> m_customMeshHandles;
};

} // namespace

// ===== Zero-Spawn Capability Probe & Per-Folder Discovery =====

bool hasSinkBridgeHooks(const std::filesystem::path& exePath)
{
  if (exePath.empty())
  {
    return false;
  }
  const std::string utf8 = exePath.string();
  srb_probe_info_t info{};
  return srb_probe_executable(utf8.c_str(), &info) == SRB_OK && info.supported != 0;
}

SinkBridgeDiscoveryResult discoverSinkBridgeInFolder(
  const std::filesystem::path& gamePath,
  const std::vector<std::filesystem::path>& extraCandidates)
{
  SinkBridgeDiscoveryResult out{};
  std::error_code ec;
  if (gamePath.empty() || !std::filesystem::is_directory(gamePath, ec) || ec)
  {
    out.status = SinkBridgeDiscoveryStatus::NoGamePath;
    out.detail = "No game folder is configured for this map.";
    return out;
  }

  // Tier 1: Discover directly inside the active game folder (sink_render_bridge.json,
  // Sink.exe, RBDoom3BFG.exe, bin/*) — never bleeds across game folders.
  srb_discovery_t disc{};
  const std::string dirStr = gamePath.string();
  const srb_result_t r = srb_discover_engine(dirStr.c_str(), &disc);
  if (r == SRB_OK && disc.exe_path[0] != '\0')
  {
    out.status = SinkBridgeDiscoveryStatus::Found;
    out.exePath = std::filesystem::path{disc.exe_path};
    return out;
  }

  std::filesystem::path unhookedInFolder;
  std::string unhookedDetail;
  if (r == SRB_ERR_UNSUPPORTED_ENGINE && disc.exe_path[0] != '\0')
  {
    unhookedInFolder = std::filesystem::path{disc.exe_path};
    const char* err = srb_get_last_error(nullptr);
    unhookedDetail = (err && *err) ? std::string{err} : std::string{};
  }

  // Tier 2: Per-game engine profile / tool path candidates (accepted ONLY if hooked).
  for (const auto& cand : extraCandidates)
  {
    if (cand.empty())
    {
      continue;
    }
    if (std::filesystem::is_regular_file(cand, ec) && !ec && hasSinkBridgeHooks(cand))
    {
      out.status = SinkBridgeDiscoveryStatus::Found;
      out.exePath = cand;
      return out;
    }
  }

  if (!unhookedInFolder.empty())
  {
    out.status = SinkBridgeDiscoveryStatus::FoundWithoutHooks;
    out.exePath = std::move(unhookedInFolder);
    out.detail = std::move(unhookedDetail);
    return out;
  }

  out.status = SinkBridgeDiscoveryStatus::NotFound;
  const char* err = srb_get_last_error(nullptr);
  out.detail = (err && *err) ? std::string{err}
                             : ("No Sink engine executable found in " + gamePath.string());
  return out;
}

// ===== Pure Exported Geometry Helpers =====

std::string normalizeBridgeMaterialName(const std::string_view rawName)
{
  std::size_t first = 0;
  while (first < rawName.size()
         && std::isspace(static_cast<unsigned char>(rawName[first])))
  {
    ++first;
  }
  std::size_t last = rawName.size();
  while (last > first && std::isspace(static_cast<unsigned char>(rawName[last - 1])))
  {
    --last;
  }

  std::string s;
  s.reserve(last - first);
  for (std::size_t i = first; i < last; ++i)
  {
    s.push_back(rawName[i] == '\\' ? '/' : rawName[i]);
  }
  while (!s.empty() && s.front() == '/')
  {
    s.erase(s.begin());
  }

  if (s.empty() || equalsIgnoreCase(s, "__tb_empty"))
  {
    return "_default";
  }

  if (
    s.front() == '_' || startsWithIgnoreCase(s, "textures/")
    || startsWithIgnoreCase(s, "models/") || startsWithIgnoreCase(s, "guis/")
    || startsWithIgnoreCase(s, "lights/") || startsWithIgnoreCase(s, "particles/")
    || startsWithIgnoreCase(s, "fx/") || startsWithIgnoreCase(s, "sfx/")
    || startsWithIgnoreCase(s, "skins/"))
  {
    return s;
  }

  return "textures/" + s;
}

void triangulateBrushFaceForBridge(
  const SnapshotFace& face,
  const std::vector<vm::vec3d>& snapshotVertices,
  std::vector<srb_vertex_s>& outVerts,
  std::vector<std::uint32_t>& outIndices)
{
  if (
    face.polygon.count < 3
    || static_cast<std::size_t>(face.polygon.first) + face.polygon.count
         > snapshotVertices.size())
  {
    return;
  }

  StoredFace sf;
  sf.normal = normalizeSafe(
    vm::vec3f{
      static_cast<float>(face.plane.normal.x()),
      static_cast<float>(face.plane.normal.y()),
      static_cast<float>(face.plane.normal.z())},
    vm::vec3f{0.0f, 0.0f, 1.0f});
  sf.uAxis = face.uAxis;
  sf.vAxis = face.vAxis;
  sf.offset = face.offset;
  sf.scale = face.scale;
  sf.polygon.reserve(face.polygon.count);
  for (std::uint32_t i = 0; i < face.polygon.count; ++i)
  {
    sf.polygon.push_back(snapshotVertices[face.polygon.first + i]);
  }

  SurfaceAccum acc;
  acc.verts = std::move(outVerts);
  acc.indices = std::move(outIndices);
  appendStoredFaceToSurface(sf, acc);
  outVerts = std::move(acc.verts);
  outIndices = std::move(acc.indices);
}

bool subdividePatchForBridge(
  const SnapshotPatch& patch,
  const std::vector<vm::vec<double, 5>>& snapshotControlPoints,
  std::vector<srb_vertex_s>& outVerts,
  std::vector<std::uint32_t>& outIndices,
  std::string* outError)
{
  const std::size_t expected = static_cast<std::size_t>(patch.rows) * patch.columns;
  if (
    patch.rows < 3 || patch.columns < 3 || patch.controlPoints.count != expected
    || static_cast<std::size_t>(patch.controlPoints.first) + expected
         > snapshotControlPoints.size())
  {
    if (outError)
    {
      *outError = "invalid patch control point dimensions";
    }
    return false;
  }

  // MapFile.cpp:330-352: engine width = TB rows, engine height = TB columns,
  // stored at [col * width + row].
  EnginePatch ep{};
  ep.width = static_cast<int>(patch.rows);
  ep.height = static_cast<int>(patch.columns);
  ep.explicitSubdivisions = patch.explicitSubdivisions;
  ep.horizontalSubdivisions = static_cast<int>(patch.horizontalSubdivisions);
  ep.verticalSubdivisions = static_cast<int>(patch.verticalSubdivisions);
  ep.controlPoints.resize(expected);

  for (std::uint32_t row = 0; row < patch.rows; ++row)
  {
    for (std::uint32_t col = 0; col < patch.columns; ++col)
    {
      const auto& src =
        snapshotControlPoints[patch.controlPoints.first + row * patch.columns + col];
      EngineDrawVert dv = engineClearedVert();
      dv.xyz = {
        static_cast<float>(src[0]),
        static_cast<float>(src[1]),
        static_cast<float>(src[2])};
      engineSetTexCoord(dv, static_cast<float>(src[3]), static_cast<float>(src[4]));
      ep.controlPoints[static_cast<std::size_t>(col) * patch.rows + row] = dv;
    }
  }

  const auto surf = engineSubdividePatch(ep, outError);
  if (!surf || surf->verts.empty() || surf->indexes.empty())
  {
    return false;
  }

  const auto base = static_cast<std::uint32_t>(outVerts.size());
  outVerts.reserve(outVerts.size() + surf->verts.size());
  for (const auto& dv : surf->verts)
  {
    const auto st = engineTexCoord(dv);
    const auto n = engineNormal(dv);
    srb_vertex_t v{};
    v.pos[0] = dv.xyz[0];
    v.pos[1] = dv.xyz[1];
    v.pos[2] = dv.xyz[2];
    v.uv[0] = st[0];
    v.uv[1] = st[1];
    v.normal[0] = n[0];
    v.normal[1] = n[1];
    v.normal[2] = n[2];
    v.tangent[0] = 1.0f;
    v.tangent[1] = 0.0f;
    v.tangent[2] = 0.0f;
    v.tangent[3] = 1.0f;
    v.color[0] = 255;
    v.color[1] = 255;
    v.color[2] = 255;
    v.color[3] = 255;
    outVerts.push_back(v);
  }

  outIndices.reserve(outIndices.size() + surf->indexes.size());
  for (const int idx : surf->indexes)
  {
    outIndices.push_back(base + static_cast<std::uint32_t>(idx));
  }
  return true;
}

// ===== SinkBridgeBackend =====

SinkBridgeBackend::SinkBridgeBackend(SinkBridgeConfig config)
  : m_config{std::move(config)}
  , m_desiredWidth{std::clamp(m_config.initialWidth, 16u, 4096u)}
  , m_desiredHeight{std::clamp(m_config.initialHeight, 16u, 4096u)}
{
}

SinkBridgeBackend::~SinkBridgeBackend()
{
  stop();
}

bool SinkBridgeBackend::start()
{
  if (m_running.load(std::memory_order_acquire))
  {
    return true;
  }
  if (m_worker.joinable())
  {
    m_worker.join();
  }

  {
    std::lock_guard lock{m_mutex};
    m_stopRequested = false;
    m_cameraDirty = true;
    m_renderDirty = true;
    m_status = LitBackendStatus{};
    m_status.starting = true;
    m_status.fxPlaying = m_fxPlaying;
    m_status.fxTimeMs = m_fxTimeMs;
  }
  {
    std::lock_guard flock{m_frameMutex};
    m_frontIdx = -1;
  }

  m_running.store(true, std::memory_order_release);
  notifyStatusChanged();
  m_worker = std::thread{&SinkBridgeBackend::workerMain, this};
  return true;
}

void SinkBridgeBackend::stop()
{
  {
    std::lock_guard lock{m_mutex};
    m_stopRequested = true;
    ++m_wakeups;
  }
  m_cv.notify_all();

  if (m_worker.joinable())
  {
    m_worker.join();
  }

  m_running.store(false, std::memory_order_release);
  {
    std::lock_guard lock{m_mutex};
    m_status.connected = false;
    m_status.starting = false;
    m_pendingSnapshot.reset();
    m_commands.clear();
  }
  {
    std::lock_guard flock{m_frameMutex};
    m_frontIdx = -1;
  }
  notifyStatusChanged();
}

bool SinkBridgeBackend::isRunning() const
{
  return m_running.load(std::memory_order_acquire);
}

void SinkBridgeBackend::setCamera(const LitCamera& camera)
{
  bool changed = false;
  {
    std::lock_guard lock{m_mutex};
    if (m_hasCamera && litCameraNearlyEqual(m_camera, camera))
    {
      return;
    }
    m_camera = camera;
    m_hasCamera = true;
    m_cameraDirty = true;
    if (camera.viewportWidthPx >= 16u && camera.viewportHeightPx >= 16u)
    {
      const auto w = std::clamp(camera.viewportWidthPx, 16u, 4096u);
      const auto h = std::clamp(camera.viewportHeightPx, 16u, 4096u);
      if (w != m_desiredWidth || h != m_desiredHeight)
      {
        m_desiredWidth = w;
        m_desiredHeight = h;
        m_resizeReadyAt = std::chrono::steady_clock::now() + std::chrono::milliseconds{60};
      }
    }
    ++m_wakeups;
    changed = true;
  }
  if (changed)
  {
    m_cv.notify_one();
  }
}

void SinkBridgeBackend::setViewportVisible(const bool visible)
{
  {
    std::lock_guard lock{m_mutex};
    if (m_viewportVisible == visible)
    {
      return;
    }
    m_viewportVisible = visible;
    if (visible)
    {
      m_renderDirty = true;
    }
    ++m_wakeups;
  }
  m_cv.notify_one();
}

void SinkBridgeBackend::setViewportSize(
  const std::uint32_t widthPx, const std::uint32_t heightPx)
{
  const auto w = std::clamp(widthPx, 16u, 4096u);
  const auto h = std::clamp(heightPx, 16u, 4096u);
  {
    std::lock_guard lock{m_mutex};
    if (m_desiredWidth == w && m_desiredHeight == h)
    {
      return;
    }
    m_desiredWidth = w;
    m_desiredHeight = h;
    m_resizeReadyAt = std::chrono::steady_clock::now() + std::chrono::milliseconds{60};
    m_renderDirty = true;
    ++m_wakeups;
  }
  m_cv.notify_one();
}

bool SinkBridgeBackend::snapshotSlotFree() const
{
  std::lock_guard lock{m_mutex};
  return !m_pendingSnapshot;
}

bool SinkBridgeBackend::offerSnapshot(std::shared_ptr<const Snapshot> snapshot)
{
  if (!snapshot)
  {
    return false;
  }
  {
    std::lock_guard lock{m_mutex};
    if (m_pendingSnapshot)
    {
      return false;
    }
    m_pendingSnapshot = std::move(snapshot);
    m_renderDirty = true;
    ++m_wakeups;
  }
  m_cv.notify_one();
  return true;
}

void SinkBridgeBackend::setCvar(std::string name, std::string value)
{
  PendingCommand cmd;
  cmd.kind = PendingCommand::Kind::SetCvar;
  cmd.name = std::move(name);
  cmd.value = std::move(value);
  {
    std::lock_guard lock{m_mutex};
    std::erase_if(m_commands, [&](const PendingCommand& existing) {
      return existing.kind == PendingCommand::Kind::SetCvar && existing.name == cmd.name;
    });
    m_commands.push_back(std::move(cmd));
    m_renderDirty = true;
    ++m_wakeups;
  }
  m_cv.notify_one();
}

void SinkBridgeBackend::reloadDeclFile(std::string vfsPath, const bool force)
{
  PendingCommand cmd;
  cmd.kind = PendingCommand::Kind::ReloadDeclFile;
  cmd.name = std::move(vfsPath);
  cmd.flag = force;
  {
    std::lock_guard lock{m_mutex};
    m_commands.push_back(std::move(cmd));
    m_renderDirty = true;
    ++m_wakeups;
  }
  m_cv.notify_one();
}

void SinkBridgeBackend::reloadAllDecls(const bool force)
{
  PendingCommand cmd;
  cmd.kind = PendingCommand::Kind::ReloadAllDecls;
  cmd.flag = force;
  {
    std::lock_guard lock{m_mutex};
    m_commands.push_back(std::move(cmd));
    m_renderDirty = true;
    ++m_wakeups;
  }
  m_cv.notify_one();
}

void SinkBridgeBackend::overrideDeclText(
  const std::uint32_t srbDeclType,
  std::string name,
  std::optional<std::string> textUtf8)
{
  PendingCommand cmd;
  cmd.kind = PendingCommand::Kind::OverrideDecl;
  cmd.declType = srbDeclType;
  cmd.name = std::move(name);
  cmd.optText = std::move(textUtf8);
  {
    std::lock_guard lock{m_mutex};
    std::erase_if(m_commands, [&](const PendingCommand& existing) {
      return existing.kind == PendingCommand::Kind::OverrideDecl
             && existing.declType == cmd.declType
             && existing.name == cmd.name;
    });
    m_commands.push_back(std::move(cmd));
    m_renderDirty = true;
    ++m_wakeups;
  }
  m_cv.notify_one();
}

void SinkBridgeBackend::reloadImage(std::string imageName, const bool force)
{
  PendingCommand cmd;
  cmd.kind = PendingCommand::Kind::ReloadImage;
  cmd.name = std::move(imageName);
  cmd.flag = force;
  {
    std::lock_guard lock{m_mutex};
    m_commands.push_back(std::move(cmd));
    m_renderDirty = true;
    ++m_wakeups;
  }
  m_cv.notify_one();
}

void SinkBridgeBackend::reloadAllImages(const bool force)
{
  PendingCommand cmd;
  cmd.kind = PendingCommand::Kind::ReloadAllImages;
  cmd.flag = force;
  {
    std::lock_guard lock{m_mutex};
    m_commands.push_back(std::move(cmd));
    m_renderDirty = true;
    ++m_wakeups;
  }
  m_cv.notify_one();
}

void SinkBridgeBackend::overrideImageRgba8(
  std::string imageName,
  const std::uint32_t width,
  const std::uint32_t height,
  std::vector<std::uint8_t> rgba8)
{
  PendingCommand cmd;
  cmd.kind = PendingCommand::Kind::OverrideImage;
  cmd.name = std::move(imageName);
  cmd.width = width;
  cmd.height = height;
  cmd.pixels = std::move(rgba8);
  {
    std::lock_guard lock{m_mutex};
    std::erase_if(m_commands, [&](const PendingCommand& existing) {
      return existing.kind == PendingCommand::Kind::OverrideImage
             && existing.name == cmd.name;
    });
    m_commands.push_back(std::move(cmd));
    m_renderDirty = true;
    ++m_wakeups;
  }
  m_cv.notify_one();
}

void SinkBridgeBackend::setFxPlaying(const bool playing)
{
  {
    std::lock_guard lock{m_mutex};
    m_fxPlaying = playing;
    m_status.fxPlaying = playing;
    if (playing)
    {
      m_renderDirty = true;
    }
    ++m_wakeups;
  }
  m_cv.notify_one();
  notifyStatusChanged();
}

void SinkBridgeBackend::setFxSpeed(const float speed)
{
  {
    std::lock_guard lock{m_mutex};
    m_fxSpeed = std::clamp(speed, 0.0f, 8.0f);
    ++m_wakeups;
  }
  m_cv.notify_one();
}

void SinkBridgeBackend::triggerAllFx()
{
  PendingCommand cmd;
  cmd.kind = PendingCommand::Kind::TriggerAllFx;
  {
    std::lock_guard lock{m_mutex};
    m_fxTimeMs = 0;
    m_status.fxTimeMs = 0;
    std::erase_if(m_commands, [](const PendingCommand& existing) {
      return existing.kind == PendingCommand::Kind::TriggerAllFx;
    });
    m_commands.push_back(std::move(cmd));
    m_renderDirty = true;
    ++m_wakeups;
  }
  m_cv.notify_one();
}

void SinkBridgeBackend::setExposureStops(const float exposureStops)
{
  const float safeStops = std::isfinite(exposureStops) ? exposureStops : 0.0f;
  {
    std::lock_guard lock{m_mutex};
    if (std::abs(safeStops - m_exposureStops) <= 1e-4f)
    {
      return;
    }
    m_exposureStops = safeStops;
    m_renderDirty = true;
    ++m_wakeups;
  }
  m_cv.notify_one();
}

void SinkBridgeBackend::setWantDepth(const bool wantDepth)
{
  {
    std::lock_guard lock{m_mutex};
    if (m_wantDepth == wantDepth)
    {
      return;
    }
    m_wantDepth = wantDepth;
    m_renderDirty = true;
    ++m_wakeups;
  }
  m_cv.notify_one();
}

void SinkBridgeBackend::upsertCustomMesh(
  const std::uint64_t meshHandle,
  std::vector<LitCustomSurface> surfaces,
  const vm::vec3f origin,
  const std::array<float, 9> axis3x3)
{
  PendingCommand cmd;
  cmd.kind = PendingCommand::Kind::UpsertCustomMesh;
  cmd.customHandle = meshHandle;
  cmd.surfaces = std::move(surfaces);
  cmd.origin = origin;
  cmd.axis3x3 = axis3x3;
  {
    std::lock_guard lock{m_mutex};
    std::erase_if(m_commands, [&](const PendingCommand& existing) {
      return (existing.kind == PendingCommand::Kind::UpsertCustomMesh
              || existing.kind == PendingCommand::Kind::DestroyCustomMesh)
             && existing.customHandle == cmd.customHandle;
    });
    m_commands.push_back(std::move(cmd));
    m_renderDirty = true;
    ++m_wakeups;
  }
  m_cv.notify_one();
}

void SinkBridgeBackend::destroyCustomMesh(const std::uint64_t meshHandle)
{
  PendingCommand cmd;
  cmd.kind = PendingCommand::Kind::DestroyCustomMesh;
  cmd.customHandle = meshHandle;
  {
    std::lock_guard lock{m_mutex};
    std::erase_if(m_commands, [&](const PendingCommand& existing) {
      return (existing.kind == PendingCommand::Kind::UpsertCustomMesh
              || existing.kind == PendingCommand::Kind::DestroyCustomMesh)
             && existing.customHandle == cmd.customHandle;
    });
    m_commands.push_back(std::move(cmd));
    m_renderDirty = true;
    ++m_wakeups;
  }
  m_cv.notify_one();
}

void SinkBridgeBackend::setFrameReadyCallback(std::function<void()> cb)
{
  std::lock_guard lock{m_cbMutex};
  m_onFrameReady = std::move(cb);
}

void SinkBridgeBackend::setReadyForSnapshotCallback(std::function<void()> cb)
{
  std::lock_guard lock{m_cbMutex};
  m_onReadyForSnapshot = std::move(cb);
}

void SinkBridgeBackend::setStatusChangedCallback(std::function<void()> cb)
{
  std::lock_guard lock{m_cbMutex};
  m_onStatusChanged = std::move(cb);
}

bool SinkBridgeBackend::withLatestFrame(
  const std::function<void(const LitFrameView&)>& fn) const
{
  if (!fn)
  {
    return false;
  }
  std::lock_guard flock{m_frameMutex};
  if (m_frontIdx < 0 || m_frontIdx > 1)
  {
    return false;
  }
  const auto& slot = m_frames[m_frontIdx];
  if (slot.width == 0 || slot.height == 0 || slot.colorRgba.empty())
  {
    return false;
  }

  LitFrameView view{};
  view.width = slot.width;
  view.height = slot.height;
  view.colorPitch = slot.width * 4u;
  view.depthPitch = slot.depthR32F.empty() ? 0u : (slot.width * static_cast<std::uint32_t>(sizeof(float)));
  view.colorRgba = slot.colorRgba.data();
  view.depthR32F = slot.depthR32F.empty() ? nullptr : slot.depthR32F.data();
  view.effectiveZNear = slot.effectiveZNear;
  view.reversedZ = slot.reversedZ;
  view.topDown = slot.topDown;
  view.frameSeq = slot.frameSeq;
  view.gpuTimeUs = slot.gpuTimeUs;
  view.numLights = slot.numLights;
  view.numDraws = slot.numDraws;
  view.renderedCamera = slot.renderedCamera;

  fn(view);
  return true;
}

LitBackendStatus SinkBridgeBackend::status() const
{
  std::lock_guard lock{m_mutex};
  return m_status;
}

void SinkBridgeBackend::notifyStatusChanged()
{
  std::function<void()> cb;
  {
    std::lock_guard lock{m_cbMutex};
    cb = m_onStatusChanged;
  }
  if (cb)
  {
    cb();
  }
}

void SinkBridgeBackend::workerMain()
{
  const std::string exeStr = m_config.engineExePath.string();
  const std::string baseStr = m_config.basepath.string();

  std::uint32_t currentWidth = 640;
  std::uint32_t currentHeight = 360;
  {
    std::lock_guard lock{m_mutex};
    currentWidth = std::clamp(m_desiredWidth, 16u, 4096u);
    currentHeight = std::clamp(m_desiredHeight, 16u, 4096u);
  }

  srb_init_desc_t desc{};
  desc.api_version = SRB_API_VERSION;
  desc.engine_exe_path = exeStr.c_str();
  desc.basepath = baseStr.empty() ? nullptr : baseStr.c_str();
  desc.fs_game = m_config.fsGame.empty() ? nullptr : m_config.fsGame.c_str();
  desc.extra_args = m_config.extraArgs.empty() ? nullptr : m_config.extraArgs.c_str();
  desc.width = currentWidth;
  desc.height = currentHeight;
  desc.timeout_ms = m_config.timeoutMs > 0 ? m_config.timeoutMs : 45000u;

  srb_context_t* ctx = nullptr;
  const srb_result_t createRes = srb_create(&desc, &ctx);
  if (createRes != SRB_OK || !ctx)
  {
    const char* tlsOrCtxErr = srb_get_last_error(ctx);
    std::string err;
    if (tlsOrCtxErr && *tlsOrCtxErr)
    {
      err = tlsOrCtxErr;
    }
    else
    {
      switch (createRes)
      {
      case SRB_ERR_UNSUPPORTED_ENGINE:
        err = "Engine executable does not have Sink Render Bridge hooks";
        break;
      case SRB_ERR_VERSION_MISMATCH:
        err = "Sink Render Bridge protocol version mismatch";
        break;
      case SRB_ERR_NOT_FOUND:
        err = "Sink engine executable not found";
        break;
      case SRB_ERR_TIMEOUT:
        err = "Timed out waiting for Sink Render Bridge to connect";
        break;
      case SRB_ERR_SPAWN_FAILED:
        err = "Failed to launch Sink Render Bridge process";
        break;
      default:
        err = "Failed to start Sink Render Bridge (code "
              + std::to_string(static_cast<int>(createRes)) + ")";
        break;
      }
    }
    if (ctx)
    {
      srb_destroy(ctx);
      ctx = nullptr;
    }
    {
      std::lock_guard lock{m_mutex};
      m_status.starting = false;
      m_status.connected = false;
      m_status.lastError = std::move(err);
    }
    m_running.store(false, std::memory_order_release);
    notifyStatusChanged();
    return;
  }

  {
    const char* gpu = srb_get_gpu_name(ctx);
    std::lock_guard lock{m_mutex};
    m_status.starting = false;
    m_status.connected = true;
    m_status.gpuName = (gpu && *gpu) ? std::string{gpu} : std::string{"Sink GPU"};
    m_status.lastError.clear();
    m_status.width = currentWidth;
    m_status.height = currentHeight;
  }
  notifyStatusChanged();

  // Notify GUI that we are ready to accept the initial snapshot immediately
  {
    std::function<void()> readyCb;
    {
      std::lock_guard lock{m_cbMutex};
      readyCb = m_onReadyForSnapshot;
    }
    if (readyCb)
    {
      readyCb();
    }
  }

  BridgeSceneState scene;
  std::uint64_t lastGeneration = 0;
  std::uint64_t observedWakeups = 0;
  double fxAccumMs = 0.0;
  auto lastTickTime = std::chrono::steady_clock::now();

  while (true)
  {
    std::shared_ptr<const Snapshot> snap;
    std::deque<PendingCommand> cmds;
    LitCamera cam{};
    bool doRender = false;
    bool visible = true;
    bool fxPlaying = true;
    float fxSpeed = 1.0f;
    float exposureStops = 0.0f;
    bool wantDepth = true;
    std::uint32_t desiredW = currentWidth;
    std::uint32_t desiredH = currentHeight;

    bool doResize = false;
    {
      std::unique_lock lock{m_mutex};
      auto isResizePending = [&]() {
        return m_desiredWidth != currentWidth || m_desiredHeight != currentHeight;
      };
      auto isResizeReady = [&]() {
        return isResizePending() && std::chrono::steady_clock::now() >= m_resizeReadyAt;
      };
      auto hasWork = [&]() {
        return m_stopRequested || m_pendingSnapshot != nullptr || !m_commands.empty()
               || m_cameraDirty || m_renderDirty || isResizeReady()
               || m_wakeups != observedWakeups;
      };

      if (!hasWork())
      {
        if (isResizePending())
        {
          // Always wake when debounce expires — even when m_fxPlaying == false!
          auto deadline = m_resizeReadyAt;
          if (m_fxPlaying && m_viewportVisible)
          {
            const auto fxDeadline =
              std::chrono::steady_clock::now() + std::chrono::milliseconds{16};
            if (fxDeadline < deadline)
            {
              deadline = fxDeadline;
            }
          }
          m_cv.wait_until(lock, deadline, hasWork);
        }
        else if (m_fxPlaying && m_viewportVisible)
        {
          m_cv.wait_for(lock, std::chrono::milliseconds{16}, hasWork);
        }
        else
        {
          m_cv.wait(lock, hasWork);
        }
      }

      if (m_stopRequested)
      {
        break;
      }

      observedWakeups = m_wakeups;
      snap = std::move(m_pendingSnapshot);
      cmds.swap(m_commands);
      cam = m_camera;
      visible = m_viewportVisible;
      fxPlaying = m_fxPlaying;
      fxSpeed = m_fxSpeed;
      exposureStops = m_exposureStops;
      wantDepth = m_wantDepth;
      desiredW = m_desiredWidth;
      desiredH = m_desiredHeight;
      doResize = isResizeReady();

      doRender = visible
                 && (m_cameraDirty || m_renderDirty || snap != nullptr || !cmds.empty()
                     || doResize || fxPlaying);
      m_cameraDirty = false;
      m_renderDirty = false;
    }

    // Phase 1 (BEFORE snapshot ingestion):
    // 1a. Execute CVar & decl commands first (preserving order) so newly referenced
    //     materials/images are allocated before image overrides are pushed.
    for (const auto& cmd : cmds)
    {
      switch (cmd.kind)
      {
      case PendingCommand::Kind::SetCvar:
        srb_cvar_set(ctx, cmd.name.c_str(), cmd.value.c_str());
        break;
      case PendingCommand::Kind::ReloadDeclFile:
        srb_reload_decl_file(ctx, cmd.name.c_str(), cmd.flag ? 1 : 0);
        break;
      case PendingCommand::Kind::ReloadAllDecls:
        srb_reload_all_decls(ctx, cmd.flag ? 1 : 0);
        break;
      case PendingCommand::Kind::OverrideDecl:
        if (cmd.optText.has_value())
        {
          srb_override_decl_text(
            ctx,
            static_cast<srb_decl_type_t>(cmd.declType),
            cmd.name.c_str(),
            cmd.optText->c_str(),
            static_cast<std::uint32_t>(cmd.optText->size()));
        }
        else
        {
          srb_override_decl_text(
            ctx, static_cast<srb_decl_type_t>(cmd.declType), cmd.name.c_str(), nullptr, 0u);
        }
        break;
      default:
        break;
      }
    }

    // 1b. Execute image reload & live RGBA8 override commands (preserving order).
    for (const auto& cmd : cmds)
    {
      switch (cmd.kind)
      {
      case PendingCommand::Kind::ReloadImage:
        srb_reload_image(ctx, cmd.name.c_str(), cmd.flag ? 1 : 0);
        break;
      case PendingCommand::Kind::ReloadAllImages:
        srb_reload_all_images(ctx, cmd.flag ? 1 : 0);
        break;
      case PendingCommand::Kind::OverrideImage:
        srb_override_image_rgba8(
          ctx,
          cmd.name.c_str(),
          cmd.width,
          cmd.height,
          cmd.pixels.empty() ? nullptr : cmd.pixels.data());
        break;
      default:
        break;
      }
    }

    // Phase 2: Release GUI snapshot slot immediately & ingest scene snapshot.
    if (snap)
    {
      {
        std::function<void()> readyCb;
        {
          std::lock_guard lock{m_cbMutex};
          readyCb = m_onReadyForSnapshot;
        }
        if (readyCb)
        {
          readyCb();
        }
      }

      if (snap->generation != lastGeneration)
      {
        scene.clear(ctx, toVfsMapName(snap->mapPath));
        lastGeneration = snap->generation;
      }
      scene.ingestSnapshot(ctx, *snap);
    }

    // Phase 3 (AFTER snapshot ingestion): custom mesh upserts/destroys and FX triggers.
    for (const auto& cmd : cmds)
    {
      switch (cmd.kind)
      {
      case PendingCommand::Kind::UpsertCustomMesh:
        scene.upsertCustomMesh(
          ctx, cmd.customHandle, cmd.surfaces, cmd.origin, cmd.axis3x3);
        break;
      case PendingCommand::Kind::DestroyCustomMesh:
        scene.destroyCustomMesh(ctx, cmd.customHandle);
        break;
      case PendingCommand::Kind::TriggerAllFx:
        fxAccumMs = 0.0;
        scene.triggerAllFx(ctx, 0u);
        break;
      default:
        break;
      }
    }

    auto handleDisconnect = [&](const char* fallbackMsg) {
      const char* s = srb_get_last_error(ctx);
      {
        std::lock_guard lock{m_mutex};
        m_status.connected = false;
        m_status.lastError = (s && *s) ? std::string{s} : std::string{fallbackMsg};
      }
      m_running.store(false, std::memory_order_release);
      notifyStatusChanged();
    };

    if (!srb_is_connected(ctx))
    {
      handleDisconnect("Sink Render Bridge disconnected during scene sync");
      break;
    }

    // Resize only once the 60ms debounce window has elapsed
    if (doResize && (desiredW != currentWidth || desiredH != currentHeight))
    {
      const srb_result_t rr = srb_resize(ctx, desiredW, desiredH);
      if (rr == SRB_OK)
      {
        currentWidth = desiredW;
        currentHeight = desiredH;
      }
      else if (rr == SRB_ERR_DISCONNECTED || !srb_is_connected(ctx))
      {
        handleDisconnect("Sink Render Bridge disconnected during resize");
        break;
      }
    }

    const auto now = std::chrono::steady_clock::now();
    const double dtMs =
      std::chrono::duration<double, std::milli>(now - lastTickTime).count();
    lastTickTime = now;
    if (fxPlaying && visible)
    {
      fxAccumMs += std::clamp(dtMs, 0.0, 250.0) * static_cast<double>(fxSpeed);
    }
    const auto fxTimeMs = static_cast<std::uint32_t>(fxAccumMs);

    if (!doRender)
    {
      continue;
    }

    const SinkFov fov = computeSinkFov(cam.zoomedFovDeg, currentWidth, currentHeight);
    const vm::vec3f fwd = normalizeSafe(cam.direction, vm::vec3f{1.0f, 0.0f, 0.0f});
    const vm::vec3f left = normalizeSafe(-cam.right, vm::vec3f{0.0f, 1.0f, 0.0f});
    const vm::vec3f up = normalizeSafe(cam.up, vm::vec3f{0.0f, 0.0f, 1.0f});

    srb_camera_t srbCam{};
    srbCam.origin[0] = cam.position.x();
    srbCam.origin[1] = cam.position.y();
    srbCam.origin[2] = cam.position.z();
    srbCam.forward[0] = fwd.x();
    srbCam.forward[1] = fwd.y();
    srbCam.forward[2] = fwd.z();
    srbCam.left[0] = left.x();
    srbCam.left[1] = left.y();
    srbCam.left[2] = left.z();
    srbCam.up[0] = up.x();
    srbCam.up[1] = up.y();
    srbCam.up[2] = up.z();
    srbCam.fov_x_deg = fov.fovXDeg;
    srbCam.fov_y_deg = fov.fovYDeg;
    srbCam.z_near = std::clamp(cam.nearPlane, 0.1f, 3.0f);
    srbCam.exposure_stops = exposureStops;
    srbCam.time_ms = fxTimeMs;
    srbCam.rdflags = SRB_RDF_MAINVIEW;

    srb_frame_desc_t frame{};
    const std::uint32_t frameFlags = wantDepth ? SRB_FRAME_WANT_DEPTH : 0u;
    const srb_result_t r = srb_render_frame(ctx, &srbCam, frameFlags, &frame);
    if (r != SRB_OK)
    {
      if (r == SRB_ERR_DISCONNECTED || !srb_is_connected(ctx))
      {
        handleDisconnect("Sink Render Bridge disconnected");
        break;
      }
      continue;
    }

    if (frame.width > 0 && frame.height > 0 && frame.color_ptr)
    {
      const int writeIdx = (m_frontIdx == 0) ? 1 : 0;
      auto& slot = m_frames[writeIdx];
      slot.width = frame.width;
      slot.height = frame.height;
      slot.effectiveZNear = frame.effective_z_near > 0.0f ? frame.effective_z_near : 1.0f;
      slot.reversedZ = frame.reversed_z != 0u;
      slot.topDown = frame.top_down != 0u;
      slot.frameSeq = frame.frame_seq;
      slot.gpuTimeUs = frame.gpu_time_us;
      slot.numLights = frame.num_lights;
      slot.numDraws = frame.num_draws;
      slot.renderedCamera = cam;

      const std::size_t rowBytesColor = static_cast<std::size_t>(frame.width) * 4u;
      slot.colorRgba.resize(rowBytesColor * frame.height);
      const auto* srcColor = static_cast<const std::uint8_t*>(frame.color_ptr);
      if (frame.color_pitch == rowBytesColor)
      {
        std::memcpy(slot.colorRgba.data(), srcColor, slot.colorRgba.size());
      }
      else
      {
        for (std::uint32_t y = 0; y < frame.height; ++y)
        {
          std::memcpy(
            slot.colorRgba.data() + static_cast<std::size_t>(y) * rowBytesColor,
            srcColor + static_cast<std::size_t>(y) * frame.color_pitch,
            rowBytesColor);
        }
      }

      if (frame.depth_ptr)
      {
        const std::size_t rowBytesDepth =
          static_cast<std::size_t>(frame.width) * sizeof(float);
        slot.depthR32F.resize(static_cast<std::size_t>(frame.width) * frame.height);
        const auto* srcDepth = static_cast<const std::uint8_t*>(frame.depth_ptr);
        if (frame.depth_pitch == rowBytesDepth)
        {
          std::memcpy(slot.depthR32F.data(), srcDepth, rowBytesDepth * frame.height);
        }
        else
        {
          for (std::uint32_t y = 0; y < frame.height; ++y)
          {
            std::memcpy(
              reinterpret_cast<std::uint8_t*>(slot.depthR32F.data())
                + static_cast<std::size_t>(y) * rowBytesDepth,
              srcDepth + static_cast<std::size_t>(y) * frame.depth_pitch,
              rowBytesDepth);
          }
        }
      }
      else
      {
        slot.depthR32F.clear();
      }

      {
        std::lock_guard flock{m_frameMutex};
        m_frontIdx = writeIdx;
      }

      {
        std::lock_guard lock{m_mutex};
        m_status.framesRendered = frame.frame_seq;
        m_status.lastGpuTimeUs = frame.gpu_time_us;
        m_status.lastNumLights = frame.num_lights;
        m_status.lastNumDraws = frame.num_draws;
        m_status.width = frame.width;
        m_status.height = frame.height;
        m_status.fxTimeMs = fxTimeMs;
        m_fxTimeMs = fxTimeMs;
      }

      std::function<void()> frameCb;
      {
        std::lock_guard lock{m_cbMutex};
        frameCb = m_onFrameReady;
      }
      if (frameCb)
      {
        frameCb();
      }
    }
  }

  srb_destroy(ctx);
  m_running.store(false, std::memory_order_release);
}

} // namespace tb::lit
