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

// The facade over the engine's geometry code copied into TbLitIdLib (D57, C24):
// idDrawVert's encoders, idPlane, idWinding::Split, idSurface_Patch and the copied
// tangent ranges of tr_trisurf.cpp. It uses standard types only and compiles as C++17 and
// C++20.
//
// Threading (C24): every function here may run on any thread, the session's CPU pool
// included. The copied code they call reports through the permanent sink of D63 (the
// caller drains its thread's messages, lit/MaterialDecls.h), allocates with the tagged
// new and Mem_Alloc16, which the shim forwards to the global allocator, calls the scalar
// SIMDProcessor stand-in, and reads only constant statics (mirror.json M-GEO-*). Every
// FatalError site the copies hold is unreachable for the inputs these functions accept:
// each validates its input first (the bounds below, K19) and refuses what the copy could
// not take. Nothing here touches the registry, so no function needs the parse thread.

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace tb::lit
{

using EngineVec2 = std::array<float, 2>;
using EngineVec3 = std::array<float, 3>;

/**
 * idDrawVert, byte for byte (DrawVert.h:115-136, F25): xyz, st as two half floats,
 * normal and tangent as bytes (tangent[3] is the bitangent sign), color and color2.
 */
struct EngineDrawVert
{
  EngineVec3 xyz = {0, 0, 0};
  std::array<std::uint16_t, 2> st = {0, 0};
  std::array<std::uint8_t, 4> normal = {0, 0, 0, 0};
  std::array<std::uint8_t, 4> tangent = {0, 0, 0, 0};
  std::array<std::uint8_t, 4> color = {0, 0, 0, 0};
  std::array<std::uint8_t, 4> color2 = {0, 0, 0, 0};

  bool operator==(const EngineDrawVert& other) const;
  bool operator!=(const EngineDrawVert& other) const;
};

static_assert(sizeof(EngineDrawVert) == 32);

// idPlane's four floats: Distance(p) = a·x + b·y + c·z + d
struct EnginePlane
{
  float a = 0;
  float b = 0;
  float c = 0;
  float d = 0;
};

// the bounds the functions below validate their input against (K19, C24 (2))
namespace engineBounds
{
// the points of a winding idWinding::Split takes: its _alloca blocks stay below 32 KB
inline constexpr int MaxWindingPoints = 1024;
// LP4.0: the points of a winding engineClipWindingInPlace clips: the copied
// idFixedWinding's MAX_POINTS_ON_WINDING 64 (Winding.h:310) less the 21 planes of a
// portal stack (MAX_PORTAL_PLANES 20 and the portal's own), so that a chain of the flow's
// clips of a convex winding never outgrows the fixed buffer
inline constexpr int MaxClipWindingPoints = 64 - 21;
// a patch's control points per side; the dmap and engine patch code allocates on the heap
inline constexpr int MaxPatchSide = 99;
// explicit patchDef3 subdivisions per side
inline constexpr int MaxPatchSubdivisions = 64;
// what a subdivided patch may have: its triangles are indexed with 16 bits
inline constexpr int MaxPatchVertices = 65535;
// what an explicitly subdivided patch's collision polygons may come from: no indexes are
// generated for them, so the 16-bit limit does not apply (31 x 31 control points at
// 64 x 64 subdivisions, the editor's largest, make 961 x 961 = 923,521 vertices)
inline constexpr int MaxCollisionPatchVertices = 1048576;
// R1.3: the stack an adaptive subdivision's GenerateEdgeIndexes may take for its two
// _alloca16 blocks, 4 bytes per vertex and per index (Surface.cpp:964-972), bounded
// before Subdivide runs: 2 MB of the pool thread's 8 MB, about 74,000 vertices
inline constexpr std::int64_t MaxPatchStackBytes = 2 * 1024 * 1024;
// the vertices of a triangle surface the tangent code takes (triIndex_t)
inline constexpr int MaxSurfaceVertices = 65535;
} // namespace engineBounds

// ----- idDrawVert's encoders (pure) -----

// F32toF16 and F16toF32 (DrawVert.h:59-105): truncating, flushing below 2^-14 to zero
std::uint16_t engineF32toF16(float value);
float engineF16toF32(std::uint16_t value);

// idDrawVert::SetTexCoord, GetTexCoord
void engineSetTexCoord(EngineDrawVert& vert, float s, float t);
EngineVec2 engineTexCoord(const EngineDrawVert& vert);

// idDrawVert::SetNormal, GetNormal, GetTangent, GetBiTangentSign
void engineSetNormal(EngineDrawVert& vert, const EngineVec3& normal);
EngineVec3 engineNormal(const EngineDrawVert& vert);
EngineVec3 engineTangent(const EngineDrawVert& vert);
float engineBiTangentSign(const EngineDrawVert& vert);

// idDrawVert::Clear with C4's colours: white, color2 zero
EngineDrawVert engineClearedVert();

/**
 * LP7.0 (C4 extended, C54): Lib.cpp:175-182 PackColorRound, transcribed: each of r, g, b
 * and a through the copied idMath::Ftob( x * 255 + 0.5 ) (Ftob truncates the value
 * clamped to 0..255: the nearest byte, 0 below 0, 255 above 1), packed as
 * ( dx << 0 ) | ( dy << 8 ) | ( dz << 16 ) | ( dw << 24 ). ParseModel packs a
 * PROC_VERTEX_FORMAT_COLOR vertex's rgba with it (RenderWorld_load.cpp:313-317).
 */
std::uint32_t enginePackColorRound(const std::array<float, 4>& rgba);
// idDrawVert::SetColor (DrawVert.h:535-538): the dword stored as it lies in memory, so on
// a little-endian machine color[0] is its low byte (PackColorRound's red)
void engineSetColor(EngineDrawVert& vert, std::uint32_t color);

// ----- planes and windings (pure) -----

/**
 * A map brush side's plane as dmap has it: idPlane::FromPoints of the side's three points
 * (MapFile.cpp ParseValve220, already relative to the entity's origin), then
 * FixDegeneracies(DIST_EPSILON 0.01), as FindFloatPlane does (dmap/map.cpp:76-85). Null
 * for three collinear points.
 */
std::optional<EnginePlane> engineSidePlane(
  const EngineVec3& p0, const EngineVec3& p1, const EngineVec3& p2);

// idPlane::Compare(p, normalEps, distEps): dmap's plane identity uses NORMAL_EPSILON
// 0.00001 and DIST_EPSILON 0.01 (dmap/map.cpp:68-69)
bool enginePlanesEqual(
  const EnginePlane& lhs, const EnginePlane& rhs, float normalEpsilon, float distEpsilon);
EnginePlane engineFlippedPlane(const EnginePlane& plane);

// idWinding::GetPlane of the points, or null for fewer than three
std::optional<EnginePlane> engineWindingPlane(const std::vector<EngineVec3>& points);

// idPlane::Distance (Plane.h:379-382): a·x + b·y + c·z + d
float enginePlaneDistance(const EnginePlane& plane, const EngineVec3& point);

/**
 * LP4.0 (FloodViewThroughArea_r's edge planes, RenderWorld_portals.cpp:629-636): the
 * plane whose normal is idVec3::Cross( v2, v1 ) normalised by idPlane::Normalize()
 * (FixDegenerateNormal included), fitted through point (FitThroughPoint); null when the
 * length Normalize returns is below 0.01, where the engine skips the plane as degenerate.
 */
std::optional<EnginePlane> enginePlaneFromCrossThroughPoint(
  const EngineVec3& v2, const EngineVec3& v1, const EngineVec3& point);

/**
 * LP4.0 (C32.3): the copied idFixedWinding of points clipped in place by plane through
 * idWinding::ClipInPlace( plane, epsilon, keepOn = false ) (Winding.h:79, Winding.cpp
 * :409-540): the part in front of the plane (beyond epsilon), split points on it
 * interpolated; null when nothing is in front (ClipInPlace returns false and empties the
 * winding). A winding of more than MaxClipWindingPoints points is returned as it is, not
 * clipped: the copy's own answer when its fixed buffer would overflow ("can't split --
 * fall back to original"), and its overflow assert stays unreachable.
 */
std::optional<std::vector<EngineVec3>> engineClipWindingInPlace(
  const std::vector<EngineVec3>& points, const EnginePlane& plane, float epsilon);

// idWinding::Reverse (Winding.cpp:562-574): the points in the opposite order, point i at
// n - 1 - i (LP4.0: the negative area's side of an inter-area portal,
// RenderWorld_load.cpp :466). Null for more than MaxWindingPoints points
std::optional<std::vector<EngineVec3>> engineReverseWinding(
  const std::vector<EngineVec3>& points);

// what idWinding::Split returns: SIDE_FRONT, SIDE_BACK, SIDE_ON or SIDE_CROSS
// (Plane.h:47-50)
enum class EngineSplitSide
{
  Front = 0,
  Back = 1,
  On = 2,
  Cross = 3,
};

struct EngineSplit
{
  EngineSplitSide side = EngineSplitSide::On;
  // the pieces Split made; a side with nothing is empty
  std::vector<EngineVec3> front;
  std::vector<EngineVec3> back;
};

/**
 * idWinding::Split(plane, epsilon) of a convex winding (ON_EPSILON is 0.1): a winding on
 * the plane goes whole to the front, with Front, when its own normal agrees with the
 * plane's, and to the back, with Back, otherwise (Winding.cpp:137-150). Null for more
 * than MaxWindingPoints points or fewer than three.
 */
std::optional<EngineSplit> engineSplitWinding(
  const std::vector<EngineVec3>& points, const EnginePlane& plane, float epsilon);

// idWinding::TriangleArea (Winding.cpp), dmap's measure of a triangle
float engineTriangleArea(const EngineVec3& a, const EngineVec3& b, const EngineVec3& c);

// idMath::Ftoi (Math.h): truncation toward zero, as ParseModel recentres st with it
int engineFtoi(float value);

// ----- rotations (pure) -----

// an idMat3, row by row
using EngineMat3 = std::array<float, 9>;

// idAngles( pitch, yaw, roll ).ToMat3() (Angles.cpp)
EngineMat3 engineAnglesToMat3(float pitch, float yaw, float roll);
// idMat3 lhs * rhs (Matrix.h)
EngineMat3 engineMat3Multiply(const EngineMat3& lhs, const EngineMat3& rhs);

// idBounds::FromPoints (Bounds.cpp:291-296, through the scalar SIMDProcessor's MinMax):
// the minimum and maximum of the points; an inverted box for none
std::array<EngineVec3, 2> engineBoundsOfPoints(const std::vector<EngineVec3>& points);

// ----- texture coordinates (pure) -----

// a brush side's Valve 220 texture values as the engine reads them from the map
struct EngineValveTexture
{
  EngineVec3 uAxis = {0, 0, 0};
  float uOffset = 0;
  EngineVec3 vAxis = {0, 0, 0};
  float vOffset = 0;
  float uScale = 1;
  float vScale = 1;
};

// dmap's textureVectors_t (dmap.h): s = v[0] · ( x y z ) + v[0][3], t likewise
using EngineTextureVectors = std::array<std::array<float, 4>, 2>;

/**
 * LP7.4 (C55): a Valve 220 side's texture vectors as dmap's ParseBrush takes them
 * (dmap/map.cpp:350, ms->GetTextureVectors( s->texVec.v ); MapFile.cpp:104-117
 * idMapBrushSide::GetTextureVectors, PROJECTION_VALVE220: each axis component times
 * ( 1.0f / scale ), the offset as it is), in the engine's float arithmetic: the side's
 * texVec that AddTriListToArea's optimize-group key compares (dmap/usurface.cpp:48-106)
 * and that TriListForSide divides by the editor image's size. No integral shift is
 * removed for a Valve 220 side (map.cpp:370-375).
 */
EngineTextureVectors engineValveTextureVectors(const EngineValveTexture& texture);

/**
 * dmap's texture coordinate of a side's vertex: idMapBrushSide::GetTextureVectors
 * (MapFile.cpp:104-117, axis·(1/scale)) and TriListForSide (dmap/usurface.cpp:233-242,
 * xyz·vector + offset, then divided by the editor image's size), in the engine's float
 * arithmetic. xyz is relative to the entity's origin key. Not yet through SetTexCoord.
 */
EngineVec2 engineValveTexCoord(
  const EngineVec3& xyz,
  const EngineValveTexture& texture,
  float textureWidth,
  float textureHeight);

/**
 * dmap's WriteFloat (dmap/output.cpp:95-105) through FS_WriteFloatString
 * (framework/File.cpp:41-86): within 0.001 of an integer, that integer ("%i"); otherwise
 * "%1.10f" without trailing zeros. Without the trailing space.
 */
std::string engineProcFloatText(float value);

// ----- patches (pure) -----

struct EnginePatch
{
  // the engine's width (TrenchBroom's row count) and height (its column count) (SC48)
  int width = 0;
  int height = 0;
  // width × height control points stored [i·width + j], i the column, j the row, with
  // xyz relative to the entity's origin and st as the map parse rounds them
  // (MapFile.cpp:330-352: SetTexCoord)
  std::vector<EngineDrawVert> controlPoints;
  // patchDef3
  bool explicitSubdivisions = false;
  int horizontalSubdivisions = 0;
  int verticalSubdivisions = 0;
};

struct EngineSurface
{
  std::vector<EngineDrawVert> verts;
  // three per triangle
  std::vector<int> indexes;
};

/**
 * dmap's ParsePatch (dmap/map.cpp:443-469): idSurface_Patch::Subdivide(4, 4, -1, true),
 * or SubdivideExplicit(h, v, true) for patchDef3, then ParseSurface's triangle order
 * (i + 1, i + 2, i) (map.cpp:416-418). Null, with why in error, when the patch is outside
 * the bounds (K19): sides of 1 to MaxPatchSide, subdivisions of 1 to
 * MaxPatchSubdivisions, at most MaxPatchVertices vertices once subdivided; and, before
 * an adaptive subdivision runs (R1.3), an upper bound on its size from the control
 * points (patchSubdivisionBound) whose GenerateEdgeIndexes blocks would take more than
 * MaxPatchStackBytes of the stack: those blocks are _alloca16, and an unbounded patch
 * (99 × 99 control points whose rows swing by 512 units: 785 × 785 vertices, 17 MB)
 * would overflow the pool thread's stack.
 */
std::optional<EngineSurface> engineSubdividePatch(
  const EnginePatch& patch, std::string* error = nullptr);

/**
 * R1.3: the width and height Subdivide(4, 4, -1, true) gives the patch before PutOnCurve,
 * RemoveLinearColumnsRows and Collapse, which only remove columns and rows: its two
 * passes (Surface_Patch.cpp:683-804) on the positions alone, in the copy's float
 * arithmetic, so an upper bound on what GenerateEdgeIndexes gets. It stops once width ×
 * height exceeds maxVertices, and returns the size it reached. maxErrorSqr is the span
 * test's squared error: 16 (the default) for the draw's Subdivide(4, 4, -1, true), 576
 * for the collision model's Subdivide(24, 24, -1, false). Pure; any thread.
 */
std::array<std::int64_t, 2> patchSubdivisionBound(
  const EnginePatch& patch, std::int64_t maxVertices, float maxErrorSqr = 16.0f);

// the collision polygons the game makes of a patch
struct EngineCollisionPolygons
{
  int width = 0; // the subdivided grid, after RemoveLinearColumnsRows
  int height = 0;
  std::vector<EngineVec3> points;         // every polygon's corners, polygon after polygon
  std::vector<std::uint8_t> polygonSizes; // 3 or 4
  // each corner's vertex number in the subdivided grid (row · width + column), parallel
  // to points, so that a shared edge can be told by its two vertex numbers
  std::vector<int> vertexNumbers;
};

/**
 * cm/CollisionModel_load.cpp ConvertPatch (:3104-3132) and CreatePatchPolygons
 * (:2981-3047), in the copy's float arithmetic: SubdivideExplicit(h, v, false, true) for
 * patchDef3 (removeLinear: a flat explicit patch collapses to 2 × 2), else
 * Subdivide(24, 24, -1, false), its stack bound worked out for error 24; then per grid
 * cell (v1, v2 = v1 + 1,
 * v3 = v1 + width + 1, v4 = v1 + width) the quad v1 v2 v3 v4 when the plane of v1 v2 v3
 * normalises and v4 lies within 0.1 of it, else the triangle v1 v2 v3 when that plane
 * normalises, then the triangle v1 v3 v4 when its plane does. No material test, no
 * clipping against the world, no back sides. Null, with why in error, under the bounds
 * of engineSubdividePatch, except that an explicit patch generates no indexes and may
 * have up to MaxCollisionPatchVertices vertices. The adaptive path's stack bound (2 MB)
 * assumes an 8 MB stack: the lit pool threads' and the app's main thread's.
 */
std::optional<EngineCollisionPolygons> enginePatchCollisionPolygons(
  const EnginePatch& patch, std::string* error = nullptr);

/**
 * The explicit counts that match the automatic draw subdivision, Subdivide(4, 4, -1,
 * true): per axis the most steps any one 3-point span gets in its span passes, before
 * RemoveLinearColumnsRows (2 for a span that needs no halving, doubling with each
 * halving), (horizontal, vertical) = (along the engine's width, along its height), each
 * clamped to 1 to engineBounds::MaxPatchSubdivisions. A direction ALL of whose control
 * point spans are linear by RemoveLinearColumnsRows' test (the middle point within 0.2
 * of the line through the other two, in the copy's float arithmetic) gets 1 instead:
 * more steps there only add drawn triangles. The patch's explicit subdivisions
 * are ignored. Null, with why in error, under the bounds of engineSubdividePatch for an
 * automatic patch.
 */
std::optional<std::pair<int, int>> enginePatchAutomaticSubdivisions(
  const EnginePatch& patch, std::string* error = nullptr);

// where the game cuts an automatic patch: one parameter per final column along the
// engine's width and one per final row along its height, ascending from 0 to 1 over the
// whole patch (a column's parameter is that of its points on the surface)
struct EnginePatchParameters
{
  std::vector<double> widthParams;
  std::vector<double> heightParams;
};

/**
 * The draw path's automatic subdivision, Subdivide(4, 4, -1, ...) (dmap/map.cpp
 * ParsePatch for a patchDef2), transcribed with the copy's own members and arithmetic
 * (Surface_Patch.cpp:662-825 and RemoveLinearColumnsRows :110-171), carrying a parameter
 * per column and row through every insertion and removal; its vertex positions are those
 * of engineSubdividePatch's for the same patch. No GenerateIndexes (no _alloca16: safe on
 * small loader-thread stacks), no normals. The patch's explicit subdivisions are
 * ignored. positions, when given, receives the final vertex positions, [row · width +
 * column]. Null, with why in error, for sides that are not odd numbers of 3 or more, and
 * under engineSubdividePatch's bounds for an automatic patch. Pure; any thread.
 */
std::optional<EnginePatchParameters> enginePatchAutomaticParameters(
  const EnginePatch& patch,
  std::string* error = nullptr,
  std::vector<EngineVec3>* positions = nullptr);

// ----- triangle surfaces (pure) -----

// the tangent derivation of R_CleanupTriangles (tr_trisurf.cpp:1810-1847, C25)
enum class EngineTangentPath
{
  // createNormals false, no MikkTSpace: R_DeriveTangentsWithoutNormals
  WithoutNormals,
  // unsmoothedTangents: R_BuildDominantTris, then R_DeriveTangents, which derives the
  // normals too
  Unsmoothed,
  // mikktspace: R_DeriveTangentsWithoutNormals( tri, true ), LP7.1a (D135, P7.16): the
  // copied MikkTSpace (engine/libs/mikktspace) through the engine's callbacks; where the
  // library fails, the copy warns "Mikkelsen tangent space calculation failed" and
  // derives without normals, as the engine does (mirror.json M-ID-DIFF-04)
  Mikktspace,
};

struct EngineTriangles
{
  std::vector<EngineDrawVert> verts;
  std::vector<std::uint16_t> indexes;
  // the duplicated mirrored vertices at the end of verts (R_DuplicateMirroredVertexes)
  int numMirroredVerts = 0;
  std::vector<int> mirroredVerts;
};

/**
 * R_CleanupTriangles' steps on a surface without generated normals (a brush face or a
 * patch), in its order: the index range check (as pre-validation), R_CreateSilIndexes,
 * R_RemoveDegenerateTriangles, R_DuplicateMirroredVertexes, then the tangents of path
 * (R_CreateDupVerts changes nothing drawn without generated normals and is not called,
 * D57; a model's surfaces take the whole R_CleanupTriangles, lit/EngineModels.h). Null
 * when an index is out of range, the index count is no multiple of three, or there are
 * more than MaxSurfaceVertices vertices.
 */
std::optional<EngineTriangles> engineCleanupTriangles(
  std::vector<EngineDrawVert> verts,
  std::vector<std::uint16_t> indexes,
  EngineTangentPath path);

/**
 * FinishSurfaces' back side (Model.cpp:1252-1276): R_CopyStaticTriSurf, then
 * R_ReverseTriangles (normals negated, the first two indexes of each triangle swapped).
 */
EngineTriangles engineReverseTriangles(
  const std::vector<EngineDrawVert>& verts, const std::vector<std::uint16_t>& indexes);

/**
 * dmap's TriVertsFromOriginal (dmap/tritools.cpp:262-300): the st and normal of a
 * fragment's corner from the original triangle's, by barycentric area (TriangleArea).
 */
EngineDrawVert engineVertFromOriginal(
  const EngineVec3& xyz, const std::array<EngineDrawVert, 3>& original);

} // namespace tb::lit
