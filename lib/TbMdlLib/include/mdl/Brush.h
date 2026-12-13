/*
 Copyright (C) 2010 Kristian Duske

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

#include "base/Result.h"
#include "mdl/BrushGeometry.h"

#include "kd/reflection_decl.h"

#include "vm/bbox.h"
#include "vm/mat.h"
#include "vm/plane.h"
#include "vm/polygon.h"
#include "vm/segment.h"
#include "vm/vec.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <utility>
#include <string>
#include <vector>

namespace tb::mdl
{
template <typename P>
class PolyhedronMatcher;

enum class MapFormat;
struct CompactBrushState;

class Brush
{
private:
  /**
   * Epsilon value to use when finding a vertex after applying a vertex operation
   */
  constexpr static double CloseVertexEpsilon = 0.01;

public:
  using VertexList = BrushVertexList;
  using EdgeList = BrushEdgeList;

private:
  std::vector<BrushFace> m_faces;
  std::unique_ptr<BrushGeometry> m_geometry;
  uint64_t m_geometryId = 0u;

  kdl_reflect_decl(Brush, m_faces);

public:
  Brush();

  Brush(const Brush& other);
  Brush(Brush&& other) noexcept;

  Brush& operator=(const Brush& other);
  Brush& operator=(Brush&& other) noexcept;

  ~Brush();

  static Result<Brush> create(
    const vm::bbox3d& worldBounds, std::vector<BrushFace> faces);

private:
  explicit Brush(std::vector<BrushFace> faces);

  Result<void> updateGeometryFromFaces(const vm::bbox3d& worldBounds);
  Result<std::vector<uint16_t>> updateGeometryFromFacesWithMap(
    const vm::bbox3d& worldBounds);

public:
  const vm::bbox3d& bounds() const;
  uint64_t geometryId() const { return m_geometryId; }

public: // face management:
  std::optional<size_t> findFace(const std::string& materialName) const;
  std::optional<size_t> findFace(const vm::vec3d& normal) const;
  std::optional<size_t> findFace(const vm::plane3d& boundary) const;
  std::optional<size_t> findFace(
    const vm::polygon3d& vertices, double epsilon = 0.0) const;
  std::optional<size_t> findFace(
    const std::vector<vm::polygon3d>& candidates, double epsilon = 0.0) const;

  const BrushFace& face(size_t index) const;
  BrushFace& face(size_t index);
  size_t faceCount() const;
  const std::vector<BrushFace>& faces() const;
  std::vector<BrushFace>& faces();

  bool closed() const;
  bool fullySpecified() const;

public: // clone face attributes from matching faces of other brushes
  void cloneFaceAttributesFrom(const Brush& brush);
  void cloneFaceAttributesFrom(const std::vector<const Brush*>& brushes);
  void cloneInvertedFaceAttributesFrom(const Brush& brush);

public: // clipping
  Result<void> clip(const vm::bbox3d& worldBounds, BrushFace face);

public: // move face along normal
  /**
   * Translates a face by the given delta.
   *
   * If the brush becomes invalid, an error is returned.
   *
   * @param worldBounds the world bounds
   * @param faceIndex the index of the face to translate
   * @param delta the vector by which to translate the face
   * @param lockMaterial whether material alignment should be locked
   *
   * @return a void result or an error
   */
  Result<void> moveBoundary(
    const vm::bbox3d& worldBounds,
    size_t faceIndex,
    const vm::vec3d& delta,
    bool lockMaterial);

  /**
   * Moves all faces by `delta` units along their normals; negative values shrink the
   * brush. If the brush becomes invalid, an error is returned.
   *
   * @param worldBounds the world bounds
   * @param delta the distance by which to move the faces
   * @param lockMaterial whether material alignment should be locked
   *
   * @return a void result or an error
   */
  Result<void> expand(const vm::bbox3d& worldBounds, double delta, bool lockMaterial);

public:
  // geometry access
  const BrushGeometry* geometry() const { return m_geometry.get(); }
  size_t vertexCount() const;
  const VertexList& vertices() const;
  const std::vector<vm::vec3d> vertexPositions() const;

  vm::vec3d findClosestVertexPosition(const vm::vec3d& position) const;
  std::vector<vm::vec3d> findClosestVertexPositions(
    const std::vector<vm::vec3d>& positions) const;
  std::vector<vm::segment3d> findClosestEdgePositions(
    const std::vector<vm::segment3d>& positions) const;
  std::vector<vm::polygon3d> findClosestFacePositions(
    const std::vector<vm::polygon3d>& positions) const;

  bool hasVertex(const vm::vec3d& position, double epsilon = 0.0) const;
  bool hasEdge(const vm::segment3d& edge, double epsilon = 0.0) const;
  bool hasFace(const vm::polygon3d& face, double epsilon = 0.0) const;

  size_t edgeCount() const;
  const EdgeList& edges() const;
  bool containsPoint(const vm::vec3d& point) const;

  std::vector<const BrushFace*> incidentFaces(const BrushVertex* vertex) const;

  // vertex operations
  bool canTransformVertices(
    const vm::bbox3d& worldBounds,
    const std::vector<vm::vec3d>& vertices,
    const vm::mat4x4d& transform) const;
  Result<void> transformVertices(
    const vm::bbox3d& worldBounds,
    const std::vector<vm::vec3d>& vertexPositions,
    const vm::mat4x4d& transform,
    bool uvLock = false);

  bool canAddVertex(const vm::bbox3d& worldBounds, const vm::vec3d& position) const;
  Result<void> addVertex(const vm::bbox3d& worldBounds, const vm::vec3d& position);

  bool canRemoveVertices(
    const vm::bbox3d& worldBounds, const std::vector<vm::vec3d>& vertexPositions) const;
  Result<void> removeVertices(
    const vm::bbox3d& worldBounds, const std::vector<vm::vec3d>& vertexPositions);

  bool canSnapVertices(const vm::bbox3d& worldBounds, double snapTo) const;
  Result<void> snapVertices(
    const vm::bbox3d& worldBounds, double snapTo, bool uvLock = false);

  // edge operations
  bool canTransformEdges(
    const vm::bbox3d& worldBounds,
    const std::vector<vm::segment3d>& edgePositions,
    const vm::mat4x4d& transform) const;
  Result<void> transformEdges(
    const vm::bbox3d& worldBounds,
    const std::vector<vm::segment3d>& edgePositions,
    const vm::mat4x4d& transform,
    bool uvLock = false);

  // face operations
  bool canTransformFaces(
    const vm::bbox3d& worldBounds,
    const std::vector<vm::polygon3d>& facePositions,
    const vm::mat4x4d& transform) const;
  Result<void> transformFaces(
    const vm::bbox3d& worldBounds,
    const std::vector<vm::polygon3d>& facePositions,
    const vm::mat4x4d& transform,
    bool uvLock = false);

private:
  struct CanTransformVerticesResult
  {
  public:
    bool success;
    std::unique_ptr<BrushGeometry> geometry;

  private:
    CanTransformVerticesResult(bool s, BrushGeometry&& g);

  public:
    static CanTransformVerticesResult reject();
    static CanTransformVerticesResult accept(BrushGeometry&& result);
  };

  CanTransformVerticesResult doCanTransformVertices(
    const vm::bbox3d& worldBounds,
    const std::vector<vm::vec3d>& vertexPositions,
    vm::mat4x4d transform,
    bool allowVertexRemoval) const;
  Result<void> doTransformVertices(
    const vm::bbox3d& worldBounds,
    const std::vector<vm::vec3d>& vertexPositions,
    const vm::mat4x4d& transform,
    bool lockMaterial);

  /**
   * Tries to find 3 vertices in `left` and `right` that are related according to the
   * PolyhedronMatcher, and generates an affine transform for them which can then be used
   * to implement UV lock.
   *
   * @param matcher a polyhedron matcher which is used to identify related vertices
   * @param left the face of the left polyhedron
   * @param right the face of the right polyhedron
   * @return the transformation matrix or nullopt if it cannot be found
   */
  static std::optional<vm::mat4x4d> findTransformForUvLock(
    const PolyhedronMatcher<BrushGeometry>& matcher,
    BrushFaceGeometry* left,
    BrushFaceGeometry* right);

  /**
   * Helper function to apply UV lock to the face `right`.
   *
   * It's assumed that `left` and `right` have already been identified as "matching" faces
   * for a vertex move where `left` is a face from the polyhedron before vertex
   * manipulation, and `right` is from the newly modified brush.
   *
   * This function tries to pick 3 vertices from `left` and `right` to generate a
   * transform (using findTransformForUvLock), and updates the texturing of `right` using
   * that transform applied to `left`. If it can't perform UV lock, `right` remains
   * unmodified.
   *
   * This is only meant to be called in the matcher callback in
   * Brush::createBrushWithNewGeometry
   *
   * @param matcher a polyhedron matcher which is used to identify related vertices
   * @param leftFace the face of the left polyhedron
   * @param rightFace the face of the right polyhedron
   */
  static void applyUvLock(
    const PolyhedronMatcher<BrushGeometry>& matcher,
    const BrushFace& leftFace,
    BrushFace& rightFace);
  Result<void> updateFacesFromGeometry(
    const vm::bbox3d& worldBounds,
    const PolyhedronMatcher<BrushGeometry>& matcher,
    const BrushGeometry& newGeometry,
    bool uvLock = false);

public:
  // CSG operations
  /**
   * Subtracts the given subtrahends from `this`, returning the result but without
   * modifying `this`.
   *
   * @param subtrahends brushes to subtract from `this`. The passed-in brushes are not
   * modified.
   * @return the subtraction result framents as Brushes, or Errors for any fragments
   * which were invalid. Note, the subtraction result should still be usable even if some
   * Errors are returned. It's a hint to the user to double check the result, and
   * potentially report a bug.
   */
  std::vector<Result<Brush>> subtract(
    MapFormat mapFormat,
    const vm::bbox3d& worldBounds,
    const std::string& defaultMaterialName,
    const std::vector<const Brush*>& subtrahends) const;
  std::vector<Result<Brush>> subtract(
    MapFormat mapFormat,
    const vm::bbox3d& worldBounds,
    const std::string& defaultMaterialName,
    const Brush& subtrahend) const;

  /**
   * Intersects this brush with the given brush.
   *
   * If the resulting brush is invalid, an error is returned.
   *
   * @param worldBounds the world bounds
   * @param brush the brush to intersect this brush with
   * @return a void result or an error if the operation fails
   */
  Result<void> intersect(const vm::bbox3d& worldBounds, const Brush& brush);

  /**
   * Applies the given transformation to this brush.
   *
   * If the brush becomes invalid, an error is returned.
   *
   * @param worldBounds the world bounds
   * @param transformation the transformation to apply
   * @param lockMaterials whether material alignment should be locked
   * @return a void result or an error if the operation fails
   */
  Result<void> transform(
    const vm::bbox3d& worldBounds, const vm::mat4x4d& transformation, bool lockMaterials);

  /**
   * ES U: transforms this brush like transform(), also returning the newFaceIdx -> oldFaceIdx
   * permutation introduced by clip-order sorting so compact transform undo can map faces back.
   */
  Result<std::vector<uint16_t>> transformWithFaceMap(
    const vm::bbox3d& worldBounds, const vm::mat4x4d& transformation, bool lockMaterials);

  /**
   * ES B5: transforms `source` by copying only its faces (skipping any Polyhedron clone)
   * while preserving the exact pre-transform geometry-center UV invariant.
   */
  static Result<Brush> transformFrom(
    const Brush& source,
    const vm::bbox3d& worldBounds,
    const vm::mat4x4d& transformation,
    bool lockMaterials);

  static Result<Brush> transformFrom(
    const Brush& source,
    const vm::bbox3d& worldBounds,
    const vm::mat4x4d& transformation,
    const std::function<bool(size_t)>& lockMaterialForFace);

  static Result<std::pair<Brush, std::vector<uint16_t>>> transformFromWithFaceMap(
    const Brush& source,
    const vm::bbox3d& worldBounds,
    const vm::mat4x4d& transformation,
    bool lockMaterials);

  static Result<std::pair<Brush, std::vector<uint16_t>>> transformFromWithFaceMap(
    const Brush& source,
    const vm::bbox3d& worldBounds,
    const vm::mat4x4d& transformation,
    const std::function<bool(size_t)>& lockMaterialForFace);

  /**
   * ES S3: swaps the compact translation record (per-face points/boundary/UV and the
   * geometry vertex positions) with this brush in place, refreshing the cached face planes
   * and bounds. Symmetric (do/undo/redo are the same call). The brush must have geometry
   * and the record's face/vertex counts must match (guaranteed by a pure translation).
   */
  void swapTranslationRecord(CompactBrushState& state);

  /**
   * ES U: thread-safe (const) compact transform undo/redo builder. Takes current brush +
   * target `state` without mutating either input and returns the rebuilt Brush together
   * with the updated next-swap CompactBrushState.
   */
  Result<std::pair<Brush, CompactBrushState>> buildCompactTransformSwapBrush(
    const vm::bbox3d& worldBounds, const CompactBrushState& state) const;

  /**
   * ES S3: true when the cached geometry faces are in clip order (geometry face i carries
   * payload i), the invariant a re-clip restores and every brush mutator leaves. The
   * compact translate keeps the current face order, so it relies on this.
   */
  bool facesInClipOrder() const;

public:
  bool contains(const vm::bbox3d& bounds) const;
  bool contains(const Brush& brush) const;
  bool intersects(const vm::bbox3d& bounds) const;
  bool intersects(const Brush& brush) const;

private:
  /**
   * Final step of CSG subtraction; takes the geometry that is the result of the
   * subtraction, and turns it into a Brush by copying materials from `this` (for
   * un-clipped faces) or the brushes in `subtrahends` (for clipped faces).
   *
   * @param mapFormat the map format
   * @param worldBounds the world bounds
   * @param defaultMaterialName default material name
   * @param geometry the geometry for the newly created brush
   * @param subtrahends used as a source of material alignment only
   * @return the newly created brush
   */
  Result<Brush> createBrush(
    MapFormat mapFormat,
    const vm::bbox3d& worldBounds,
    const std::string& defaultMaterialName,
    const BrushGeometry& geometry,
    const std::vector<const Brush*>& subtrahends) const;

public: // Sculpting & convex piece decomposition (TW2)
  Result<void> sculptVertices(
    const vm::bbox3d& worldBounds,
    const std::vector<std::pair<vm::vec3d, vm::vec3d>>& oldToNewVertices,
    bool uvLock);

  Result<Brush> createPieceFromGeometry(
    MapFormat mapFormat,
    const vm::bbox3d& worldBounds,
    const std::string& defaultMaterialName,
    const BrushGeometry& geometry) const;

public: // UV format conversion
  Result<Brush> convertToParaxial() const;
  Result<Brush> convertToParallel() const;

private:
  bool checkFaceLinks() const;
};

bool operator==(const Brush& lhs, const Brush& rhs);
bool operator!=(const Brush& lhs, const Brush& rhs);

} // namespace tb::mdl
