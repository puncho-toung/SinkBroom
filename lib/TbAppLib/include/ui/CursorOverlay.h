/*
 Copyright (C) 2026 Kristian Duske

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
#include "base/PreferenceManager.h"
#include "gl/AttrString.h"
#include "gl/Camera.h"
#include "prefs/Preferences.h"
#include "render/RenderBatch.h"
#include "render/RenderContext.h"
#include "render/RenderService.h"
#include "render/TextAnchor.h"

#include "vm/vec.h"

namespace tb::ui
{

inline void renderCursorOverlay(
  render::RenderContext& renderContext,
  render::RenderBatch& renderBatch,
  const gl::Camera* targetCamera,
  const vm::vec2f& cursorPos,
  const gl::AttrString& label)
{
  if (&renderContext.camera() != targetCamera)
  {
    return;
  }

  auto renderService = render::RenderService{renderContext, renderBatch};
  renderService.setShowOccludedObjects();
  renderService.setForegroundColor(
    RgbaF{pref(Preferences::InfoOverlayTextColor).to<RgbF>(), 1.0f});
  renderService.setBackgroundColor(
    RgbaF{pref(Preferences::InfoOverlayBackgroundColor).to<RgbF>(), 0.9f});
  renderService.renderString(label, render::ScreenTextAnchor{cursorPos});
}

} // namespace tb::ui
