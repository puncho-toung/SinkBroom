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

#include "base/Notifier.h"

#include <functional>

namespace tb::ui
{

enum class EmptySpaceClickPolicy
{
  DeselectAll,   // Plain Select mode (no modal tool armed)
  NoOpKeepArmed, // Armed manipulation/component/geometry tool: empty LMB click is a no-op
  ToolHandled,   // Creation tools & 2D Clip: tool handles empty clicks to place geometry
};

enum class EmptySpaceDragPolicy
{
  BrushMarquee,               // Plain drag (when no brush selected) or Ctrl+empty drag -> MarqueeSelect
  ComponentLassoWhenSelected, // Plain drag -> tool's component lasso if brush(es) selected, else BrushMarquee; Ctrl+empty drag -> additive BrushMarquee
  ToolHandled,                // Creation tools & 2D Clip: plain drag draws; Ctrl+empty drag -> additive BrushMarquee
};

struct ToolInteractionPolicy
{
  EmptySpaceClickPolicy emptyClick = EmptySpaceClickPolicy::NoOpKeepArmed;
  EmptySpaceDragPolicy emptyDrag = EmptySpaceDragPolicy::BrushMarquee;
  bool allowsArmingWithoutSelection = true;
  bool blocksPlainViewportSelection = false;
};

using ToolInteractionPolicyQuery = std::function<ToolInteractionPolicy()>;

class Tool
{
private:
  bool m_active = false;

public:
  Notifier<Tool&> toolActivatedNotifier;
  Notifier<Tool&> toolDeactivatedNotifier;
  Notifier<Tool&> refreshViewsNotifier;
  Notifier<Tool&> toolHandleSelectionChangedNotifier;

protected:
  explicit Tool(bool initiallyActive);

public:
  virtual ~Tool();

  bool active() const;
  bool activate();
  bool deactivate();

  void refreshViews();
  void notifyToolHandleSelectionChanged();

  virtual bool ownsSelection() const;
  virtual ToolInteractionPolicy interactionPolicy() const;

private:
  virtual bool doActivate();
  virtual bool doDeactivate();
};

} // namespace tb::ui
