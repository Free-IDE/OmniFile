#include "plugin_install_ui.h"

#include "appearance.h"
#include "app_resources.h"
#include "labels.h"
#include "navigation_dialog.h"

#include <algorithm>
#include <map>
#include <ranges>

using namespace huxerui;

namespace folio {
namespace l10n = app::strings;
namespace {

View PluginIdentity(std::string value, const ThemeSpec& theme) {
  const auto label = value;
  return EllipsizedLabel(std::move(value), theme.colors.on_surface).With(Tooltip(label));
}

View PackageField(StringVariant label, View value, const ThemeSpec& theme) {
  return Column{Text(std::move(label), TextRole::Label).With(Foreground(theme.colors.on_surface_variant)),
                std::move(value)}
      .With(Spacing(3.0F), CrossAlign(CrossAxisAlignment::Stretch));
}

View PackageSurface(View content, const ThemeSpec& theme) {
  return std::move(content).With(Padding(12.0F), Background(theme.colors.surface_container_low),
                              CornerRadius(theme.shapes.medium));
}

View PluginExtensions(const std::vector<std::string>& extensions) {
  std::map<std::string, unsigned> counts;
  for (const auto& extension : extensions) ++counts[extension];
  Views points;
  for (const auto& [point, count] : counts) {
    points.Add(Text(count > 1 ? point + " × " + std::to_string(count) : point));
  }
  return Column{std::move(points)}.With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Stretch));
}

StringResource PhaseLabel(PluginInstallPhase phase) {
  switch (phase) {
    case PluginInstallPhase::Installing: return l10n::plugins_installing;
    case PluginInstallPhase::Installed: return l10n::plugins_installed;
    case PluginInstallPhase::RestartRequired: return l10n::plugins_restart_required;
    case PluginInstallPhase::Failed: return l10n::plugins_install_failed;
  }
  return l10n::plugins_installing;
}

} // namespace

[[huxerui::composable]]
View PluginInstallConfirmation(DialogContext context, PluginPackagePreview package,
                               std::function<void()> cancel, std::function<void()> install) {
  const auto& theme = UseTheme();
  const auto safe_action = UseViewHandle();
  Lifecycle([safe_action] { safe_action.RequestFocus(); });
  auto details = PackageSurface(Column{
      PackageField(l10n::plugins_package_file, PluginIdentity(package.filename, theme), theme),
      PackageField(l10n::plugins_package_id, PluginIdentity(package.id, theme), theme),
      PackageField(l10n::plugins_package_version, PluginIdentity(package.version, theme), theme),
      PackageField(l10n::plugins_package_platform, PluginIdentity(package.target, theme), theme),
      package.bundle_targets.empty() ? View{} : PackageField(l10n::plugins_bundle_targets,
          PluginExtensions(package.bundle_targets), theme),
      PackageField(l10n::plugins_package_extensions,
                   PluginExtensions(package.extensions), theme),
  }.With(Spacing(9.0F), CrossAlign(CrossAxisAlignment::Stretch)), theme);
  return ScrollableDialogPanel(
      Text(l10n::plugins_confirm_title, TextRole::Title),
      ScrollView(Column{std::move(details),
          Text(l10n::plugins_native_notice).With(Foreground(theme.colors.on_surface_variant))}
          .With(Spacing(10.0F), Padding(EdgeInsets{.right = 5.0F}), CrossAlign(CrossAxisAlignment::Stretch)))
          .With(ScrollBar()),
      Column{Divider(), DialogActions(theme,
          Button(l10n::cancel).OnClick([context, cancel] { if (context.Dismiss()) cancel(); }).With(safe_action),
          Button(package.installed_version.empty() ? l10n::plugins_confirm_install : l10n::plugins_confirm_update).OnClick([context, install] { if (context.Dismiss()) install(); }))}
          .With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Stretch)),
      theme, 460.0F).Key("plugin-install-confirmation");
}

[[huxerui::composable]]
View PluginInstallCard(const PluginInstallStatus& status) {
  const auto& theme = UseTheme();
  const auto log_open = UseState(std::optional<bool>{});
  const auto clipboard = UseApplication().Clipboard();
  const auto copied = UseState(false);
  const bool failed = status.phase == PluginInstallPhase::Failed;
  const bool working = status.phase == PluginInstallPhase::Installing;
  const auto phase_color = failed ? theme.colors.error : theme.colors.on_surface;
  auto heading = Row{
      Text(PhaseLabel(status.phase), TextRole::Label).With(Grow(), Foreground(phase_color)),
  }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center));
  const bool show_log = log_open.Get().value_or(failed);
  View details;
  if (!status.log.empty() && show_log) {
    std::string log;
    for (const auto& line : status.log) {
      if (!log.empty()) log += '\n';
      log += line;
    }
    details = Column{
        ScrollView(Text(log).With(Foreground(theme.colors.on_surface_variant)))
            .With(Frame{.max_height = 160.0F}, ScrollBar()).Key("plugin-install-log"),
        Flow{Button(copied.Get() ? l10n::plugins_log_copied : l10n::plugins_copy_log)
            .OnClick([clipboard, copied, log = std::move(log)] {
              copied = clipboard->WriteText(log);
            }).With(DialogActionFrame())}.With(MainAlign(MainAxisAlignment::End)),
    }.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Stretch));
  }
  return PackageSurface(Column{
      std::move(heading),
      PluginIdentity(status.filename, theme),
      working ? View(ProgressBar{}) : View{},
      status.log.empty() ? View{} : View(Flow{
          Button(show_log ? l10n::plugins_hide_log : l10n::plugins_install_log)
              .OnClick([log_open, copied, show_log] {
                copied = false;
                log_open = !show_log;
              }).With(DialogActionFrame(), Semantics{.identifier = "plugin-log-toggle", .expanded = show_log}),
      }),
      std::move(details),
  }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Stretch)), theme).Key("plugin-install-status");
}

namespace {

bool MatchesPlugin(const InstalledPluginEntry& entry, const std::string& query) {
  return query.empty() || entry.id.find(query) != std::string::npos ||
      entry.version.find(query) != std::string::npos ||
      std::ranges::any_of(entry.extensions, [&](const auto& point) { return point.find(query) != std::string::npos; });
}

StringVariant PluginSubtitle(const InstalledPluginEntry& entry, const std::string& state_label) {
  if (entry.configure) return l10n::lsp_builtin;
  return StringVariant::Format(l10n::plugins_list_subtitle, entry.version, state_label);
}

View PluginListItem(const InstalledPluginEntry& entry, bool selected, const ThemeSpec& theme, const std::string& state_label,
                    std::function<void()> select) {
  const auto& colors = theme.colors;
  const auto foreground = selected ? colors.on_primary_container : colors.on_surface;
  return Row{
      Image(app::images::extensions).Tint(foreground)
          .With(Frame{.width = 20.0F, .height = 20.0F}, Semantics{.hidden = true}),
      Column{EllipsizedLabel(entry.id, foreground),
             Text(PluginSubtitle(entry, state_label), TextRole::Label)
                 .LineLimit(1).Overflow(TextOverflow::Ellipsis).With(Foreground(foreground))}
          .With(Grow(), Spacing(3.0F), CrossAlign(CrossAxisAlignment::Stretch)),
  }.With(Frame{.min_height = 48.0F}, Padding(EdgeInsets::Symmetric(9.0F, 6.0F)), Spacing(8.0F),
         CrossAlign(CrossAxisAlignment::Center), CornerRadius(theme.shapes.small),
         Background(selected ? colors.primary_container : Color::Transparent()), Focusable{},
         PointerCursor(PointerCursorKind::Hand), theme.interactions.indication, Tooltip(entry.id),
         Semantics{.role = SemanticRole::Button, .label = entry.id, .identifier = "plugin-item-" + entry.id,
                   .selected = selected, .descendants = SemanticDescendantPolicy::Exclude})
      .OnClick(std::move(select)).Key(entry.id);
}

View PluginDetails(const InstalledPluginEntry& entry, bool busy, const ThemeSpec& theme, const std::string& state_label) {
  return Column{
      Text(entry.id).Style(TextStyle{Font::FromFamily(theme.typography.family, theme.typography.body_medium)
          .WithWeight(FontWeight::SemiBold), theme.colors.on_surface})
          .LineLimit(2).Overflow(TextOverflow::Ellipsis).With(Tooltip(entry.id)),
      Text(PluginSubtitle(entry, state_label), TextRole::Label)
          .With(Foreground(theme.colors.on_surface_variant)),
      entry.configure ? View(Button(l10n::lsp_settings).OnClick(entry.configure).With(DialogActionFrame())) :
      View(Flow{Button(entry.enabled ? l10n::plugins_disable : l10n::plugins_enable)
               .OnClick(entry.toggle).With(DialogActionFrame(), Enabled(!busy)),
           Button(l10n::plugins_remove).OnClick(entry.remove)
               .With(DialogActionFrame(), Foreground(theme.colors.error), Enabled(!busy))}.With(Spacing(8.0F))),
      Divider(),
      PackageField(l10n::plugins_package_extensions,
          PluginExtensions(entry.extensions), theme),
  }.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Stretch)).Key("plugin-details");
}

} // namespace

[[huxerui::composable]]
View PluginManagerPage(std::vector<InstalledPluginEntry> entries, View status, View import_action, bool busy) {
  const auto& theme = UseTheme();
  const auto enabled_label = UseString(l10n::plugins_state_enabled);
  const auto disabled_label = UseString(l10n::plugins_state_disabled);
  const auto state_label = [&](const InstalledPluginEntry& entry) -> const std::string& {
    return entry.enabled ? enabled_label : disabled_label;
  };
  const auto query = UseState(TextEditingValue{});
  const auto selected_id = UseState(std::string{});
  const auto show_details = UseState(false);
  const bool wide = UseViewportClass() == ViewportClass::Expanded;
  auto search = query->text;
  std::ranges::transform(search, search.begin(), [](char c) { return c >= 'A' && c <= 'Z' ? c + 'a' - 'A' : c; });
  auto matches = entries | std::views::filter([&](const auto& entry) { return MatchesPlugin(entry, search); });
  const auto selection = std::ranges::find(matches, selected_id.Get(), &InstalledPluginEntry::id);
  const auto active = selection == matches.end() && wide ? matches.begin() : selection;
  const auto* selected = active == matches.end() ? nullptr : &*active;
  const bool detail_visible = selected && (wide || show_details.Get());
  Views rows;
  for (const auto& entry : matches) {
    rows.Add(PluginListItem(entry, selected == &entry, theme, state_label(entry),
        [selected_id, show_details, id = entry.id] {
      selected_id = id;
      show_details = true;
    }));
  }
  if (matches.empty()) {
    rows.Add(Text(entries.empty() ? l10n::plugins_empty : l10n::no_matches)
        .With(Padding(8.0F), Foreground(theme.colors.on_surface_variant)));
  }
  const auto scroll_area = [](View content) {
    return ScrollView(std::move(content)).With(Grow(), ScrollBar());
  };
  auto list = Column{
      SettingsSearch(query, l10n::plugins_search, "plugin-search", "plugin-search"),
      scroll_area(Column{wide ? View{} : status, Column{std::move(rows)}.With(Spacing(3.0F),
          CrossAlign(CrossAxisAlignment::Stretch))}.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Stretch))),
  }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Stretch)).Key("plugin-list");
  auto details = Column{
      !wide && detail_visible ? View(Button(l10n::plugins_back_to_list)
          .OnClick([show_details] { show_details = false; }).With(DialogActionFrame()).Key("plugin-back")) : View{},
      scroll_area(Column{status, detail_visible ? PluginDetails(*selected, busy, theme, state_label(*selected)) : View{}}
          .With(Spacing(12.0F), Padding(EdgeInsets{.right = 6.0F}), CrossAlign(CrossAxisAlignment::Stretch))),
  }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Stretch));
  View browser;
  if (wide) {
    browser = Row{std::move(list).With(Frame{.width = 208.0F}),
                  Row{}.With(Frame{.width = 1.0F}, Background(theme.colors.outline)),
                  std::move(details).With(Grow())}.With(Spacing(10.0F), CrossAlign(CrossAxisAlignment::Stretch));
  } else {
    browser = detail_visible ? View(std::move(details)) : View(std::move(list));
  }
  return Column{
      Flow{Text(l10n::plugins_installed_tab, TextRole::Label), import_action}
          .With(Spacing(12.0F), CrossAlign(CrossAxisAlignment::Center)),
      Divider(),
      std::move(browser).With(Grow()),
  }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Stretch));
}

} // namespace folio
