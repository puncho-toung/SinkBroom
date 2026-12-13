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

#include <QPointer>

#include <filesystem>
#include <string>
#include <unordered_map>
#include <vector>

class QWidget;

namespace tb::ui
{
class MapDocument;
class TextureDocWindow;

/**
 * Tracks `.hotspot` files currently open in TextureDoc windows so that Delete and Save
 * refuse overwriting/deleting an open sheet, and re-opening the same sheet raises its
 * existing window (HS B2 / B14). Also tracks open TextureDoc windows so image drag-drop
 * knows whether a Material Assembler window is already open (D-MA-7).
 */
class HotspotEditorRegistry
{
private:
  std::unordered_map<std::string, QPointer<QWidget>> m_openSheets;
  std::vector<QPointer<TextureDocWindow>> m_textureDocWindows;

public:
  static HotspotEditorRegistry& instance();

  static std::string canonicalKey(const std::filesystem::path& path);

  void registerOpenSheet(const std::filesystem::path& path, QWidget* window);
  void unregisterOpenSheet(const std::filesystem::path& path, const QWidget* window);
  void unregisterSheetsForWindow(const QWidget* window);
  void unregisterWindow(const QWidget* window);

  void registerTextureDocWindow(TextureDocWindow* window);
  void unregisterTextureDocWindow(const TextureDocWindow* window);
  TextureDocWindow* activeMaterialAssemblerWindow(
    const MapDocument* document = nullptr) const;
  std::vector<TextureDocWindow*> textureDocWindowsForDocument(
    const MapDocument* document) const;

  bool isSheetOpen(
    const std::filesystem::path& path, const QWidget* ignoreWindow = nullptr) const;
  QWidget* windowForSheet(const std::filesystem::path& path) const;
  bool raiseWindowForSheet(const std::filesystem::path& path) const;
};

} // namespace tb::ui
