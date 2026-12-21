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

#include "ui/ClipTool.h"

#include <cstddef>
#include <memory>
#include <optional>
#include <tuple>
#include <vector>

namespace tb::ui
{

class ClipStrategy
{
public:
  virtual ~ClipStrategy() = default;

  virtual void pick(
    const vm::ray3d& pickRay,
    const gl::Camera& camera,
    mdl::PickResult& pickResult) const = 0;
  virtual void render(
    render::RenderContext& renderContext,
    render::RenderBatch& renderBatch,
    const mdl::PickResult& pickResult) = 0;
  virtual void renderFeedback(
    render::RenderContext& renderContext,
    render::RenderBatch& renderBatch,
    const vm::vec3d& point) const = 0;

  virtual std::optional<vm::vec3d> computeThirdPoint() const = 0;

  virtual bool canClip() const = 0;
  virtual bool hasPoints() const = 0;
  virtual bool canAddPoint(const vm::vec3d& point) const = 0;
  virtual void addPoint(const vm::vec3d& point, std::vector<vm::vec3d> helpVectors) = 0;
  virtual bool canRemoveLastPoint() const = 0;
  virtual void removeLastPoint() = 0;

  virtual std::optional<std::tuple<vm::vec3d, vm::vec3d>> canDragPoint(
    const mdl::PickResult& pickResult) const = 0;
  virtual void beginDragPoint(const mdl::PickResult& pickResult) = 0;
  virtual void beginDragLastPoint() = 0;
  virtual bool dragPoint(
    const vm::vec3d& newPosition, const std::vector<vm::vec3d>& helpVectors) = 0;
  virtual void endDragPoint() = 0;
  virtual void cancelDragPoint() = 0;

  virtual bool setFace(const mdl::BrushFaceHandle& faceHandle) = 0;
  virtual void reset() = 0;
  virtual std::vector<vm::vec3d> getPoints() const = 0;

  virtual bool isFaceStrategy() const = 0;
  virtual std::optional<mdl::BrushFaceHandle> faceHandle() const { return std::nullopt; }
  virtual size_t explicitPointCount() const = 0;
  virtual std::vector<vm::vec3d> explicitPoints() const = 0;
  virtual std::vector<std::vector<vm::vec3d>> explicitHelpVectors() const = 0;
};

namespace clip_tool_detail
{

std::unique_ptr<ClipStrategy> makePointClipStrategy();
std::unique_ptr<ClipStrategy> makeFaceClipStrategy();

void renderPointClipFeedback(
  render::RenderContext& renderContext,
  render::RenderBatch& renderBatch,
  const vm::vec3d& point);

std::optional<vm::plane3d> computeOrientedPlaneFromPoints(
  const vm::vec3d& p0,
  const vm::vec3d& p1,
  const vm::vec3d& p2,
  const std::vector<std::vector<vm::vec3d>>& helpVectorsList);

void renderClosingRingIndicator(
  render::RenderContext& renderContext,
  render::RenderBatch& renderBatch,
  const vm::vec3d& point,
  const std::optional<vm::plane3d>& plane);

} // namespace clip_tool_detail

} // namespace tb::ui
