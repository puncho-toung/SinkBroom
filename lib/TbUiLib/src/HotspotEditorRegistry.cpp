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

#include "ui/HotspotEditorRegistry.h"

#include <QWidget>

#include "ui/TextureDocWindow.h"

#include "kd/string_format.h"

#include <algorithm>
#include <system_error>

namespace tb::ui
{

HotspotEditorRegistry& HotspotEditorRegistry::instance()
{
  static HotspotEditorRegistry registry;
  return registry;
}

std::string HotspotEditorRegistry::canonicalKey(const std::filesystem::path& path)
{
  if (path.empty())
  {
    return {};
  }
  auto ec = std::error_code{};
  auto norm = std::filesystem::weakly_canonical(path, ec);
  if (ec)
  {
    norm = path.lexically_normal();
  }
  const auto u8 = norm.generic_u8string();
  auto str = std::string{u8.begin(), u8.end()};
#ifdef _WIN32
  return kdl::str_to_lower(str);
#else
  return str;
#endif
}

void HotspotEditorRegistry::registerOpenSheet(
  const std::filesystem::path& path, QWidget* window)
{
  const auto key = canonicalKey(path);
  if (!key.empty() && window)
  {
    m_openSheets[key] = window;
  }
}

void HotspotEditorRegistry::unregisterOpenSheet(
  const std::filesystem::path& path, const QWidget* window)
{
  const auto key = canonicalKey(path);
  if (auto it = m_openSheets.find(key); it != m_openSheets.end())
  {
    if (!it->second || it->second == window)
    {
      m_openSheets.erase(it);
    }
  }
}

void HotspotEditorRegistry::unregisterSheetsForWindow(const QWidget* window)
{
  for (auto it = m_openSheets.begin(); it != m_openSheets.end();)
  {
    if (!it->second || it->second == window)
    {
      it = m_openSheets.erase(it);
    }
    else
    {
      ++it;
    }
  }
}

void HotspotEditorRegistry::unregisterWindow(const QWidget* window)
{
  unregisterSheetsForWindow(window);
  std::erase_if(m_textureDocWindows, [window](const QPointer<TextureDocWindow>& ptr) {
    return !ptr || static_cast<const QWidget*>(ptr.data()) == window;
  });
}

void HotspotEditorRegistry::registerTextureDocWindow(TextureDocWindow* window)
{
  if (!window)
  {
    return;
  }
  std::erase_if(m_textureDocWindows, [window](const QPointer<TextureDocWindow>& ptr) {
    return !ptr || ptr.data() == window;
  });
  m_textureDocWindows.emplace_back(window);
}

void HotspotEditorRegistry::unregisterTextureDocWindow(const TextureDocWindow* window)
{
  std::erase_if(m_textureDocWindows, [window](const QPointer<TextureDocWindow>& ptr) {
    return !ptr || ptr.data() == window;
  });
}

TextureDocWindow* HotspotEditorRegistry::activeMaterialAssemblerWindow(
  const MapDocument* document) const
{
  for (auto it = m_textureDocWindows.rbegin(); it != m_textureDocWindows.rend(); ++it)
  {
    if (
      *it && !(*it)->isClosing() && (*it)->isMaterialAssemblerTabActive()
      && (!document || &(*it)->document() == document))
    {
      return it->data();
    }
  }
  return nullptr;
}

std::vector<TextureDocWindow*> HotspotEditorRegistry::textureDocWindowsForDocument(
  const MapDocument* document) const
{
  auto result = std::vector<TextureDocWindow*>{};
  if (!document)
  {
    return result;
  }
  for (const auto& ptr : m_textureDocWindows)
  {
    if (ptr && &ptr->document() == document)
    {
      result.push_back(ptr.data());
    }
  }
  return result;
}

bool HotspotEditorRegistry::isSheetOpen(
  const std::filesystem::path& path, const QWidget* ignoreWindow) const
{
  const auto key = canonicalKey(path);
  const auto it = m_openSheets.find(key);
  return it != m_openSheets.end() && it->second != nullptr && it->second != ignoreWindow;
}

QWidget* HotspotEditorRegistry::windowForSheet(const std::filesystem::path& path) const
{
  const auto key = canonicalKey(path);
  const auto it = m_openSheets.find(key);
  return (it != m_openSheets.end() && it->second) ? it->second.data() : nullptr;
}

bool HotspotEditorRegistry::raiseWindowForSheet(const std::filesystem::path& path) const
{
  if (auto* w = windowForSheet(path))
  {
    w->show();
    w->raise();
    w->activateWindow();
    return true;
  }
  return false;
}

} // namespace tb::ui
