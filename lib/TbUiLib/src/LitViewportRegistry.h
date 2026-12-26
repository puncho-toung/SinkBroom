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

#include "base/Notifier.h"

#include <memory>
#include <unordered_map>

namespace tb
{
namespace lit
{
class ILitBackend;
}

namespace ui
{
class MapDocument;

/**
 * TbUiLib-local registry associating a MapDocument* with its active 3D-viewport
 * lit backend (when "Render in 3D Viewport" is active) so MapView3D panes can
 * auto-attach across pane-layout switches without adding lit dependencies to TbAppLib.
 */
class LitViewportRegistry
{
public:
  static LitViewportRegistry& instance();

  void setBackend(const MapDocument* doc, std::shared_ptr<lit::ILitBackend> backend);
  void clearBackend(const MapDocument* doc);
  std::shared_ptr<lit::ILitBackend> backendFor(const MapDocument* doc) const;

  void notifyFrameAvailable(const MapDocument* doc);
  void requestToggleLitViewport(const MapDocument* doc);

  Notifier<const MapDocument*> backendChangedNotifier;
  Notifier<const MapDocument*> frameAvailableNotifier;
  Notifier<const MapDocument*> toggleRequestedNotifier;

private:
  LitViewportRegistry() = default;

  std::unordered_map<const MapDocument*, std::weak_ptr<lit::ILitBackend>> m_backends;
};

} // namespace ui
} // namespace tb
