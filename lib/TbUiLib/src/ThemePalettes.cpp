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

#include "ui/ThemePalettes.h"

#include <QColor>
#include <QGuiApplication>

#include "prefs/Preferences.h"

namespace tb::ui
{

QPalette darkPalette()
{
  const auto button = QColor{35, 35, 35};
  const auto text = QColor{207, 207, 207};
  const auto highlight = QColor{62, 112, 205};

  // Build an initial palette based on the button color
  auto palette = QPalette{button};

  // Window colors
  palette.setColor(QPalette::Active, QPalette::Window, QColor{50, 50, 50});
  palette.setColor(QPalette::Inactive, QPalette::Window, QColor{40, 40, 40});
  palette.setColor(QPalette::Disabled, QPalette::Window, QColor{50, 50, 50}.darker(200));

  // List box backgrounds, text entry backgrounds, menu backgrounds
  palette.setColor(QPalette::Base, button.darker(130));

  // Button text
  palette.setColor(QPalette::Active, QPalette::ButtonText, text);
  palette.setColor(QPalette::Inactive, QPalette::ButtonText, text);
  palette.setColor(QPalette::Disabled, QPalette::ButtonText, text.darker(200));

  // WindowText is supposed to be against QPalette::Window
  palette.setColor(QPalette::Active, QPalette::WindowText, text);
  palette.setColor(QPalette::Inactive, QPalette::WindowText, text);
  palette.setColor(QPalette::Disabled, QPalette::WindowText, text.darker(200));

  // Menu text, text edit text, table cell text
  palette.setColor(QPalette::Active, QPalette::Text, text.darker(115));
  palette.setColor(QPalette::Inactive, QPalette::Text, text.darker(115));

  // Disabled menu item text color
  palette.setColor(QPalette::Disabled, QPalette::Text, QColor{102, 102, 102});

  // Disabled menu item text shadow
  palette.setColor(QPalette::Disabled, QPalette::Light, button.darker(200));

  // Highlight (selected list box row, selected grid cell background, selected tab text)
  palette.setColor(QPalette::Active, QPalette::Highlight, highlight);
  palette.setColor(QPalette::Inactive, QPalette::Highlight, highlight);
  palette.setColor(QPalette::Disabled, QPalette::Highlight, highlight);

  // Accent (focus rings, chrome rim glow, blade hover indicator)
  palette.setColor(QPalette::Active, QPalette::Accent, highlight);
  palette.setColor(QPalette::Inactive, QPalette::Accent, highlight.darker(125));
  palette.setColor(QPalette::Disabled, QPalette::Accent, highlight.darker(180));

  return palette;
}

QPalette royalPalette()
{
  const auto base = QColor{0x1B, 0x0F, 0x10};
  const auto alternateBase = QColor{0x21, 0x13, 0x14};
  const auto windowActive = QColor{0x26, 0x15, 0x16};
  const auto windowInactive = QColor{0x20, 0x12, 0x13};
  const auto windowDisabled = QColor{0x1A, 0x0F, 0x10};
  const auto button = QColor{0x30, 0x1C, 0x1D};
  const auto buttonDisabled = QColor{0x22, 0x14, 0x15};
  const auto textActive = QColor{0xFF, 0xFF, 0xFF};
  const auto textInactive = QColor{0xEB, 0xE6, 0xE2};
  const auto textDisabled = QColor{0x84, 0x76, 0x72};

  auto palette = QPalette{button};

  palette.setColor(QPalette::Base, base);
  palette.setColor(QPalette::AlternateBase, alternateBase);
  palette.setColor(QPalette::ToolTipBase, QColor{0x1E, 0x11, 0x12});
  palette.setColor(QPalette::ToolTipText, textActive);

  palette.setColor(QPalette::Active, QPalette::Window, windowActive);
  palette.setColor(QPalette::Inactive, QPalette::Window, windowInactive);
  palette.setColor(QPalette::Disabled, QPalette::Window, windowDisabled);

  palette.setColor(QPalette::Active, QPalette::Button, button);
  palette.setColor(QPalette::Inactive, QPalette::Button, button);
  palette.setColor(QPalette::Disabled, QPalette::Button, buttonDisabled);

  palette.setColor(QPalette::Active, QPalette::Mid, QColor{0x7E, 0x64, 0x38});
  palette.setColor(QPalette::Inactive, QPalette::Mid, QColor{0x7E, 0x64, 0x38});
  palette.setColor(QPalette::Disabled, QPalette::Mid, QColor{0x4A, 0x3A, 0x24});
  palette.setColor(QPalette::Midlight, QColor{0xA6, 0x86, 0x4A});

  palette.setColor(QPalette::Active, QPalette::Light, QColor{0xB8, 0x96, 0x58});
  palette.setColor(QPalette::Inactive, QPalette::Light, QColor{0x9A, 0x7C, 0x42});
  palette.setColor(QPalette::Disabled, QPalette::Light, QColor{0x1E, 0x12, 0x13});
  palette.setColor(QPalette::Dark, QColor{0x13, 0x0A, 0x0B});
  palette.setColor(QPalette::Shadow, QColor{0x0C, 0x06, 0x07});

  palette.setColor(QPalette::Active, QPalette::Highlight, QColor{0x8A, 0x66, 0x2A});
  palette.setColor(QPalette::Inactive, QPalette::Highlight, QColor{0x6C, 0x50, 0x24});
  palette.setColor(QPalette::Disabled, QPalette::Highlight, QColor{0x4C, 0x38, 0x1C});

  palette.setColor(QPalette::Active, QPalette::Accent, QColor{0xC4, 0x9E, 0x52});
  palette.setColor(QPalette::Inactive, QPalette::Accent, QColor{0x9A, 0x7C, 0x42});
  palette.setColor(QPalette::Disabled, QPalette::Accent, QColor{0x60, 0x4E, 0x2C});

  palette.setColor(QPalette::Link, QColor{0xD6, 0xB4, 0x6C});
  palette.setColor(QPalette::LinkVisited, QColor{0xB0, 0x90, 0x58});
  palette.setColor(QPalette::PlaceholderText, QColor{0x96, 0x86, 0x80});

  for (const auto role :
       {QPalette::WindowText,
        QPalette::Text,
        QPalette::ButtonText,
        QPalette::BrightText,
        QPalette::HighlightedText})
  {
    palette.setColor(QPalette::Active, role, textActive);
    palette.setColor(QPalette::Inactive, role, textInactive);
    palette.setColor(QPalette::Disabled, role, textDisabled);
  }

  return palette;
}

QPalette goldnightPalette()
{
  // Pure achromatic black/neutral-charcoal surfaces (strictly R == G == B) with
  // brighter, more pronounced pale champagne-gold accents.
  const auto base = QColor{0x08, 0x08, 0x08};
  const auto alternateBase = QColor{0x0F, 0x0F, 0x0F};
  const auto windowActive = QColor{0x12, 0x12, 0x12};
  const auto windowInactive = QColor{0x0D, 0x0D, 0x0D};
  const auto windowDisabled = QColor{0x0A, 0x0A, 0x0A};
  const auto button = QColor{0x1A, 0x1A, 0x1A};
  const auto buttonDisabled = QColor{0x11, 0x11, 0x11};
  const auto textActive = QColor{0xFF, 0xFF, 0xFF};
  const auto textInactive = QColor{0xE8, 0xE8, 0xE8};
  const auto textDisabled = QColor{0x76, 0x76, 0x76};

  auto palette = QPalette{button};

  palette.setColor(QPalette::Base, base);
  palette.setColor(QPalette::AlternateBase, alternateBase);
  palette.setColor(QPalette::ToolTipBase, QColor{0x0F, 0x0F, 0x0F});
  palette.setColor(QPalette::ToolTipText, textActive);

  palette.setColor(QPalette::Active, QPalette::Window, windowActive);
  palette.setColor(QPalette::Inactive, QPalette::Window, windowInactive);
  palette.setColor(QPalette::Disabled, QPalette::Window, windowDisabled);

  palette.setColor(QPalette::Active, QPalette::Button, button);
  palette.setColor(QPalette::Inactive, QPalette::Button, button);
  palette.setColor(QPalette::Disabled, QPalette::Button, buttonDisabled);

  palette.setColor(QPalette::Active, QPalette::Mid, QColor{0xA8, 0x91, 0x5C});
  palette.setColor(QPalette::Inactive, QPalette::Mid, QColor{0xA8, 0x91, 0x5C});
  palette.setColor(QPalette::Disabled, QPalette::Mid, QColor{0x4A, 0x41, 0x2C});
  palette.setColor(QPalette::Midlight, QColor{0xD4, 0xBC, 0x7E});

  palette.setColor(QPalette::Active, QPalette::Light, QColor{0xEC, 0xD6, 0x9A});
  palette.setColor(QPalette::Inactive, QPalette::Light, QColor{0xC4, 0xAC, 0x70});
  palette.setColor(QPalette::Disabled, QPalette::Light, QColor{0x14, 0x14, 0x14});
  palette.setColor(QPalette::Dark, QColor{0x05, 0x05, 0x05});
  palette.setColor(QPalette::Shadow, QColor{0x00, 0x00, 0x00});

  // WCAG AA >= 5.1:1 against #FFFFFF text while keeping luminous pale-gold chrome
  palette.setColor(QPalette::Active, QPalette::Highlight, QColor{0x82, 0x6B, 0x34});
  palette.setColor(QPalette::Inactive, QPalette::Highlight, QColor{0x66, 0x55, 0x2A});
  palette.setColor(QPalette::Disabled, QPalette::Highlight, QColor{0x48, 0x3C, 0x1E});

  palette.setColor(QPalette::Active, QPalette::Accent, QColor{0xEC, 0xD6, 0x9A});
  palette.setColor(QPalette::Inactive, QPalette::Accent, QColor{0xC4, 0xAC, 0x70});
  palette.setColor(QPalette::Disabled, QPalette::Accent, QColor{0x66, 0x58, 0x38});

  palette.setColor(QPalette::Link, QColor{0xF2, 0xDF, 0xA6});
  palette.setColor(QPalette::LinkVisited, QColor{0xC9, 0xB2, 0x77});
  palette.setColor(QPalette::PlaceholderText, QColor{0x84, 0x84, 0x84});

  for (const auto role :
       {QPalette::WindowText,
        QPalette::Text,
        QPalette::ButtonText,
        QPalette::BrightText,
        QPalette::HighlightedText})
  {
    palette.setColor(QPalette::Active, role, textActive);
    palette.setColor(QPalette::Inactive, role, textInactive);
    palette.setColor(QPalette::Disabled, role, textDisabled);
  }

  return palette;
}

QPalette emeralisPalette()
{
  // Deep obsidian-emerald surfaces, shaded forest-emerald borders, soft pale sage text,
  // and high-contrast chartreuse-lime active selection bars with dark charcoal ink.
  const auto base = QColor{0x06, 0x0E, 0x05};
  const auto alternateBase = QColor{0x0A, 0x17, 0x08};
  const auto windowActive = QColor{0x0D, 0x1E, 0x0B};
  const auto windowInactive = QColor{0x0A, 0x17, 0x09};
  const auto windowDisabled = QColor{0x08, 0x11, 0x07};
  const auto button = QColor{0x16, 0x35, 0x11};
  const auto buttonDisabled = QColor{0x0D, 0x1B, 0x0B};
  const auto textActive = QColor{0xC5, 0xE0, 0xB4};
  const auto textInactive = QColor{0x9F, 0xB5, 0x95};
  const auto textDisabled = QColor{0x58, 0x6B, 0x53};

  auto palette = QPalette{button};

  palette.setColor(QPalette::Base, base);
  palette.setColor(QPalette::AlternateBase, alternateBase);
  palette.setColor(QPalette::ToolTipBase, QColor{0x09, 0x16, 0x07});
  palette.setColor(QPalette::ToolTipText, textActive);

  palette.setColor(QPalette::Active, QPalette::Window, windowActive);
  palette.setColor(QPalette::Inactive, QPalette::Window, windowInactive);
  palette.setColor(QPalette::Disabled, QPalette::Window, windowDisabled);

  palette.setColor(QPalette::Active, QPalette::Button, button);
  palette.setColor(QPalette::Inactive, QPalette::Button, button);
  palette.setColor(QPalette::Disabled, QPalette::Button, buttonDisabled);

  palette.setColor(QPalette::Active, QPalette::Mid, QColor{0x37, 0x74, 0x28});
  palette.setColor(QPalette::Inactive, QPalette::Mid, QColor{0x37, 0x74, 0x28});
  palette.setColor(QPalette::Disabled, QPalette::Mid, QColor{0x1F, 0x3B, 0x19});
  palette.setColor(QPalette::Midlight, QColor{0x5C, 0xA8, 0x36});

  palette.setColor(QPalette::Active, QPalette::Light, QColor{0x8C, 0xD4, 0x3A});
  palette.setColor(QPalette::Inactive, QPalette::Light, QColor{0x58, 0x96, 0x30});
  palette.setColor(QPalette::Disabled, QPalette::Light, QColor{0x10, 0x21, 0x0E});
  palette.setColor(QPalette::Dark, QColor{0x05, 0x0E, 0x04});
  palette.setColor(QPalette::Shadow, QColor{0x02, 0x06, 0x02});

  palette.setColor(QPalette::Active, QPalette::Highlight, QColor{0xA8, 0xD8, 0x2C});
  palette.setColor(QPalette::Inactive, QPalette::Highlight, QColor{0x3B, 0x6D, 0x22});
  palette.setColor(QPalette::Disabled, QPalette::Highlight, QColor{0x24, 0x3F, 0x18});

  palette.setColor(QPalette::Active, QPalette::Accent, QColor{0xAE, 0xE0, 0x2E});
  palette.setColor(QPalette::Inactive, QPalette::Accent, QColor{0x6E, 0xB0, 0x32});
  palette.setColor(QPalette::Disabled, QPalette::Accent, QColor{0x32, 0x56, 0x24});

  palette.setColor(QPalette::Link, QColor{0xB8, 0xE6, 0x3A});
  palette.setColor(QPalette::LinkVisited, QColor{0x88, 0xB8, 0x38});
  palette.setColor(QPalette::PlaceholderText, QColor{0x6D, 0x82, 0x66});

  for (const auto role :
       {QPalette::WindowText, QPalette::Text, QPalette::ButtonText})
  {
    palette.setColor(QPalette::Active, role, textActive);
    palette.setColor(QPalette::Inactive, role, textInactive);
    palette.setColor(QPalette::Disabled, role, textDisabled);
  }
  palette.setColor(QPalette::Active, QPalette::BrightText, QColor{0xE2, 0xF5, 0xD4});
  palette.setColor(QPalette::Inactive, QPalette::BrightText, textActive);
  palette.setColor(QPalette::Disabled, QPalette::BrightText, textDisabled);

  palette.setColor(QPalette::Active, QPalette::HighlightedText, QColor{0x0E, 0x1A, 0x07});
  palette.setColor(
    QPalette::Inactive, QPalette::HighlightedText, QColor{0xD6, 0xEC, 0xCB});
  palette.setColor(
    QPalette::Disabled, QPalette::HighlightedText, QColor{0x7B, 0x91, 0x74});

  return palette;
}

QPalette ossuaryPalette()
{
  // Inverted dirty off-white bone surfaces, deep obsidian ink outlines and text,
  // and dried ceremonial crimson selections and accents.
  const auto base = QColor{0xDA, 0xD2, 0xC2};
  const auto alternateBase = QColor{0xD1, 0xC8, 0xB7};
  const auto windowActive = QColor{0xCB, 0xC1, 0xAF};
  const auto windowInactive = QColor{0xC2, 0xB8, 0xA6};
  const auto windowDisabled = QColor{0xB8, 0xAE, 0x9D};
  const auto button = QColor{0xC8, 0xBF, 0xAE};
  const auto buttonDisabled = QColor{0xBD, 0xB3, 0xA2};
  const auto textActive = QColor{0x09, 0x07, 0x08};
  const auto textInactive = QColor{0x16, 0x12, 0x13};
  const auto textDisabled = QColor{0x2D, 0x27, 0x24};

  auto palette = QPalette{button};

  palette.setColor(QPalette::Base, base);
  palette.setColor(QPalette::AlternateBase, alternateBase);
  palette.setColor(QPalette::ToolTipBase, QColor{0xE0, 0xD8, 0xC9});
  palette.setColor(QPalette::ToolTipText, textActive);

  palette.setColor(QPalette::Active, QPalette::Window, windowActive);
  palette.setColor(QPalette::Inactive, QPalette::Window, windowInactive);
  palette.setColor(QPalette::Disabled, QPalette::Window, windowDisabled);

  palette.setColor(QPalette::Active, QPalette::Button, button);
  palette.setColor(QPalette::Inactive, QPalette::Button, button);
  palette.setColor(QPalette::Disabled, QPalette::Button, buttonDisabled);

  palette.setColor(QPalette::Active, QPalette::Mid, QColor{0x4A, 0x42, 0x3D});
  palette.setColor(QPalette::Inactive, QPalette::Mid, QColor{0x4A, 0x42, 0x3D});
  palette.setColor(QPalette::Disabled, QPalette::Mid, QColor{0x8A, 0x80, 0x73});
  palette.setColor(QPalette::Midlight, QColor{0x8C, 0x81, 0x71});

  palette.setColor(QPalette::Active, QPalette::Light, QColor{0xE6, 0xDF, 0xD1});
  palette.setColor(QPalette::Inactive, QPalette::Light, QColor{0xDD, 0xD5, 0xC6});
  palette.setColor(QPalette::Disabled, QPalette::Light, windowDisabled);
  palette.setColor(QPalette::Dark, QColor{0x33, 0x2D, 0x2A});
  palette.setColor(QPalette::Shadow, QColor{0x18, 0x14, 0x16});

  palette.setColor(QPalette::Active, QPalette::Highlight, QColor{0x85, 0x1F, 0x28});
  palette.setColor(QPalette::Inactive, QPalette::Highlight, QColor{0x6A, 0x32, 0x37});
  palette.setColor(QPalette::Disabled, QPalette::Highlight, QColor{0x8A, 0x6A, 0x6C});

  palette.setColor(QPalette::Active, QPalette::Accent, QColor{0x18, 0x14, 0x16});
  palette.setColor(QPalette::Inactive, QPalette::Accent, QColor{0x3B, 0x34, 0x31});
  palette.setColor(QPalette::Disabled, QPalette::Accent, QColor{0x7A, 0x71, 0x68});

  palette.setColor(QPalette::Link, QColor{0x68, 0x11, 0x19});
  palette.setColor(QPalette::LinkVisited, QColor{0x48, 0x13, 0x19});
  palette.setColor(QPalette::PlaceholderText, QColor{0x38, 0x31, 0x2D});

  for (const auto role :
       {QPalette::WindowText, QPalette::Text, QPalette::ButtonText})
  {
    palette.setColor(QPalette::Active, role, textActive);
    palette.setColor(QPalette::Inactive, role, textInactive);
    palette.setColor(QPalette::Disabled, role, textDisabled);
  }
  palette.setColor(QPalette::Active, QPalette::BrightText, QColor{0x05, 0x04, 0x04});
  palette.setColor(QPalette::Inactive, QPalette::BrightText, QColor{0x12, 0x0E, 0x10});
  palette.setColor(QPalette::Disabled, QPalette::BrightText, textDisabled);

  palette.setColor(QPalette::Active, QPalette::HighlightedText, QColor{0xF0, 0xE8, 0xD8});
  palette.setColor(
    QPalette::Inactive, QPalette::HighlightedText, QColor{0xED, 0xE5, 0xD6});
  palette.setColor(
    QPalette::Disabled, QPalette::HighlightedText, QColor{0xC9, 0xBE, 0xB0});

  return palette;
}

QPalette paletteForTheme(const std::string& themeName)
{
  const auto canonical = Preferences::canonicalThemeName(themeName);
  if (canonical == Preferences::DarkTheme)
  {
    return darkPalette();
  }
  if (canonical == Preferences::RoyalTheme)
  {
    return royalPalette();
  }
  if (canonical == Preferences::GoldnightTheme)
  {
    return goldnightPalette();
  }
  if (canonical == Preferences::EmeralisTheme)
  {
    return emeralisPalette();
  }
  if (canonical == Preferences::OssuaryTheme)
  {
    return ossuaryPalette();
  }
  return QGuiApplication::palette();
}

} // namespace tb::ui
