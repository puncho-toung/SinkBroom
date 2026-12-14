/*
 Copyright (C) 2021 Kristian Duske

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

#include "mdl/BezierPatch.h"
#include "mdl/HitType.h"
#include "mdl/Node.h"
#include "mdl/Object.h"

#include "kd/reflection_decl.h"

#include "vm/bbox.h"
#include "vm/vec.h"

#include <functional>
#include <memory>
#include <optional>
#include <vector>

namespace tb
{
namespace gl
{
class Material;
}

namespace mdl
{
class EntityNodeBase;

struct PatchGrid
{
  struct Point
  {
    vm::vec3d position;
    vm::vec2d uvCoords;
    vm::vec3d normal;

    kdl_reflect_decl(Point, position, uvCoords, normal);
  };

  size_t pointRowCount;
  size_t pointColumnCount;
  std::vector<Point> points;
  vm::bbox3d bounds;
  // the parameters the grid was evaluated at, in BezierPatch::evaluateAt's sense over the
  // whole patch: one per grid row (v, the row parameter) and one per grid column (u, the
  // column parameter), ascending from 0 to 1. They need not be evenly spaced: an
  // automatic patch is cut where the game cuts it.
  std::vector<double> rowParams;
  std::vector<double> columnParams;

  const Point& point(size_t row, size_t col) const;

  size_t quadRowCount() const;
  size_t quadColumnCount() const;

  kdl_reflect_decl(
    PatchGrid, pointRowCount, pointColumnCount, points, bounds, rowParams, columnParams);
};

/**
 * Where a patch's display grid cuts the surface: rowParams and columnParams as in
 * PatchGrid.
 */
struct PatchGridParams
{
  std::vector<double> rowParams;
  std::vector<double> columnParams;

  kdl_reflect_decl(PatchGridParams, rowParams, columnParams);
};

/**
 * The game's cut of an automatic patch (patchDef2), or nullopt when the provider cannot
 * give it. The editor installs one at start-up when the engine's patch code is in the
 * build (the lit preview build); TbMdlLib cannot see that code.
 */
using AutomaticPatchGridProvider =
  std::function<std::optional<PatchGridParams>(const BezierPatch&)>;

/**
 * Installs the provider every PatchNode built afterwards asks for an automatic patch's
 * grid; an empty function removes it. The slot is guarded (a shared mutex: readers copy
 * the pointer under a shared lock and call the provider outside it), so it may be
 * swapped at any time, also while loader threads build PatchNodes; a call in flight
 * finishes with the provider it took. The provider itself must be callable from any
 * thread.
 */
void setAutomaticPatchGridProvider(AutomaticPatchGridProvider provider);
// the installed provider, null when there is none
std::shared_ptr<const AutomaticPatchGridProvider> automaticPatchGridProvider();

/**
 * The most points a display grid made at the game's cut may have: the engine draw path's
 * own bound (lit::engineBounds::MaxPatchVertices, 16-bit indexes). The lit preview does
 * not draw a patch beyond it either; such a patch gets the default grid.
 */
inline constexpr size_t MaxGameCutPatchGridPoints = 65535;

/**
 * The default grid's subdivisions: 2^3 = 8 cells a patch surface each way, used for an
 * automatic patch without a provider, a refused patch and a grid beyond
 * MaxGameCutPatchGridPoints.
 */
inline constexpr size_t DefaultPatchGridSubdivisionsPerSurface = 3u;

// public for testing
std::vector<vm::vec3d> computeGridNormals(
  const std::vector<BezierPatch::Point>& patchGrid,
  size_t pointRowCount,
  size_t pointColumnCount);

// public for testing; 2^subdivisionsPerSurface cells a surface each way
PatchGrid makePatchGrid(const BezierPatch& patch, size_t subdivisionsPerSurface);

/**
 * The patch evaluated at the given parameters (ascending, 0 first and 1 last), normals
 * by computeGridNormals. A grid point on a boundary between two 3 x 3 surfaces is taken
 * from the earlier surface, as BezierPatch::evaluate does.
 */
PatchGrid makePatchGrid(
  const BezierPatch& patch,
  std::vector<double> rowParams,
  std::vector<double> columnParams);

/**
 * Even parameters: rowStepsPerSurface steps across each surface along the rows
 * direction, columnStepsPerSurface along the columns direction.
 */
PatchGridParams evenPatchGridParams(
  const BezierPatch& patch, size_t rowStepsPerSurface, size_t columnStepsPerSurface);

/**
 * The display grid a PatchNode gets: an explicit patch (patchDef3) at the game's even
 * cut, its horizontal count a surface across the rows and its vertical count across the
 * columns (SubdivideExplicit's sampling); an automatic patch at the installed provider's
 * cut; otherwise, or beyond MaxGameCutPatchGridPoints, the default grid.
 */
PatchGrid makeGamePatchGrid(const BezierPatch& patch);

class PatchNode : public Node, public Object
{
public:
  static const HitType::Type PatchHitType;

private:
  BezierPatch m_patch;
  PatchGrid m_grid;
  bool m_faceSelected = false;

public:
  explicit PatchNode(BezierPatch patch);

private:
  // a clone: the patch with the grid already made of it
  PatchNode(BezierPatch patch, PatchGrid grid);

public:
  EntityNodeBase* entity();
  const EntityNodeBase* entity() const;

  const BezierPatch& patch() const;
  BezierPatch setPatch(BezierPatch patch);

  void setMaterial(gl::Material* material);

  const PatchGrid& grid() const;

  bool faceSelected() const;
  void selectFace();
  void deselectFace();

private: // implement Node interface
  const std::string& doGetName() const override;
  const vm::bbox3d& doGetLogicalBounds() const override;
  const vm::bbox3d& doGetPhysicalBounds() const override;

  double doGetProjectedArea(vm::axis::type axis) const override;

  Node* doClone(const vm::bbox3d& worldBounds) const override;

  bool doCanAddChild(const Node& child) const override;
  bool doCanRemoveChild(const Node& child) const override;
  bool doRemoveIfEmpty() const override;

  bool doShouldAddToSpacialIndex() const override;

  bool doSelectable() const override;

  void doPick(
    const EditorContext& editorContext,
    const vm::ray3d& ray,
    PickResult& pickResult) override;
  void doFindNodesContaining(const vm::vec3d& point, std::vector<Node*>& result) override;

  void doAccept(NodeVisitor& visitor) override;
  void doAccept(ConstNodeVisitor& visitor) const override;

private: // implement Object interface
  Node* doGetContainer() override;
  LayerNode* doGetContainingLayer() override;
  GroupNode* doGetContainingGroup() override;

public: // implement Taggable overrides (routed through TagManager cache)
  void initializeTags(TagManager& tagManager) override;
  void updateTags(TagManager& tagManager) override;

private: // implement Taggable interface
  void doAcceptTagVisitor(TagVisitor& visitor) override;
  void doAcceptTagVisitor(ConstTagVisitor& visitor) const override;
};

} // namespace mdl
} // namespace tb
