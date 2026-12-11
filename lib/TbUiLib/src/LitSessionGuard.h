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

#include <functional>

namespace tb::ui
{

/**
 * Process-wide single-session guard for TbLitLib (GUI thread only).
 * Shared between LitPreviewPanel and MaterialAssemblerPreviewWidget so only one
 * LitSession exists at a time while allowing cooperative takeover.
 */
class LitSessionGuard
{
private:
  const void* m_owner = nullptr;
  std::function<void()> m_onYield;

public:
  Notifier<> ownerDidChangeNotifier;

  const void* owner() const;

  bool claim(const void* owner, std::function<void()> onYield = {});
  void release(const void* owner);

  /**
   * Asks the current owner (if any, and different from `requester`) to yield the
   * session via its registered callback. Returns true if the slot is now free or
   * already owned by `requester`.
   */
  bool requestYield(const void* requester);
};

LitSessionGuard& litSessionGuard();

} // namespace tb::ui
