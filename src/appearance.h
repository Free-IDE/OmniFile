#pragma once

#include <span>
#include <string>
#include <string_view>

#include <huxerui/theme.h>

namespace folio {

inline constexpr float control_icon_size = 18.0F;
inline constexpr std::string_view system_theme = "system";

/// A named palette shared by the workbench, the document editor, and its settings preview.
struct ThemePreset {
  std::string id;
  std::string name;
  huxerui::ThemeBrightness brightness;
  huxerui::ColorScheme colors;
};

struct Palette {
  std::uint32_t canvas, paper, sidebar, chrome, control, code;
  std::uint32_t ink, muted, border, accent, selection, highlight;
};

ThemePreset Preset(std::string id, std::string name, huxerui::ThemeBrightness brightness, Palette palette);
std::span<const ThemePreset> ThemePresets();
const ThemePreset& ResolveTheme(std::string_view id, huxerui::ThemeBrightness system_brightness);
huxerui::ThemeDefinition FolioTheme(const ThemePreset& preset, int ui_font_percent = 100);
inline float UiFontScale(const huxerui::ThemeSpec& theme) { return theme.typography.body_medium / 14.0F; }
huxerui::Color PendingEditsColor(huxerui::ThemeBrightness brightness);
huxerui::View PrimaryAction(huxerui::View button, const huxerui::ThemeSpec& theme);
/// Keeps short dialog actions proportionate.
huxerui::Frame DialogActionFrame();
huxerui::View DialogPanel(huxerui::View content, const huxerui::ThemeSpec& theme, float width);

/// Fits the header and actions before sizing the scrollable body to the remaining height.
huxerui::View ScrollableDialogPanel(huxerui::View header, huxerui::View body, huxerui::View actions,
                                  const huxerui::ThemeSpec& theme, float width);

/// Keeps the dismiss and primary actions together when a secondary action needs its own row.
huxerui::View DialogActions(const huxerui::ThemeSpec& theme, huxerui::View cancel, huxerui::View primary,
                          huxerui::View secondary = {}, bool destructive = false);
} // namespace folio
