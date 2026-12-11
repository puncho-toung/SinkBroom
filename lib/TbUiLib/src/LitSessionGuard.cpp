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

#include "LitSessionGuard.h"

#include <utility>

namespace tb::ui
{

const void* LitSessionGuard::owner() const
{
  return m_owner;
}

bool LitSessionGuard::claim(const void* owner, std::function<void()> onYield)
{
  if (m_owner && m_owner != owner)
  {
    return false;
  }
  const bool changed = (m_owner != owner);
  m_owner = owner;
  m_onYield = std::move(onYield);
  if (changed)
  {
    ownerDidChangeNotifier();
  }
  return true;
}

void LitSessionGuard::release(const void* owner)
{
  if (m_owner == owner)
  {
    m_owner = nullptr;
    m_onYield = {};
    ownerDidChangeNotifier();
  }
}

bool LitSessionGuard::requestYield(const void* requester)
{
  if (!m_owner || m_owner == requester)
  {
    return true;
  }
  if (auto cb = std::move(m_onYield))
  {
    cb();
  }
  return !m_owner || m_owner == requester;
}

LitSessionGuard& litSessionGuard()
{
  static auto guard = LitSessionGuard{};
  return guard;
}

} // namespace tb::ui
