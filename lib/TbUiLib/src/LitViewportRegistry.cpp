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

#include "LitViewportRegistry.h"

namespace tb::ui
{

LitViewportRegistry& LitViewportRegistry::instance()
{
  static LitViewportRegistry s_instance;
  return s_instance;
}

void LitViewportRegistry::setBackend(
  const MapDocument* doc, std::shared_ptr<lit::ILitBackend> backend)
{
  if (!doc)
  {
    return;
  }
  if (backend)
  {
    m_backends[doc] = backend;
  }
  else
  {
    m_backends.erase(doc);
  }
  backendChangedNotifier(doc);
}

void LitViewportRegistry::clearBackend(const MapDocument* doc)
{
  if (!doc)
  {
    return;
  }
  if (m_backends.erase(doc) > 0)
  {
    backendChangedNotifier(doc);
  }
}

std::shared_ptr<lit::ILitBackend> LitViewportRegistry::backendFor(
  const MapDocument* doc) const
{
  if (!doc)
  {
    return nullptr;
  }
  if (const auto it = m_backends.find(doc); it != m_backends.end())
  {
    return it->second.lock();
  }
  return nullptr;
}

void LitViewportRegistry::notifyFrameAvailable(const MapDocument* doc)
{
  if (doc)
  {
    frameAvailableNotifier(doc);
  }
}

void LitViewportRegistry::requestToggleLitViewport(const MapDocument* doc)
{
  if (doc)
  {
    toggleRequestedNotifier(doc);
  }
}

} // namespace tb::ui
