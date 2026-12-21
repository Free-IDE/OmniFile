#include "navigation_dialog.h"
#include "workbench_metrics.h"
#include "app_resources.h"
#include <algorithm>

using namespace huxerui;
namespace folio {
namespace l10n = app::strings;
namespace {
std::string Fold(std::string text) {
  const auto begin = text.find_first_not_of(" \t\n\r");
  if (begin == text.npos) return {};
  text = text.substr(begin, text.find_last_not_of(" \t\n\r") - begin + 1);
  for (char& c : text) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
  return text;
}

[[huxerui::composable]]
View SettingsControls(View panel, const ThemeSpec& theme) {
  if (IsMobilePlatform()) return panel;
  auto field = UseEnvironment<TextFieldStyle>();
  field.outlined.minimum_height = 38.0F;
  field.padding = EdgeInsets::Symmetric(9.0F, 6.0F);
  field.text_style.font = field.text_style.font.WithSize(theme.typography.body_medium);
  field.placeholder_style.font = field.placeholder_style.font.WithSize(theme.typography.label_large);
  field.label_style.font = field.label_style.font.WithSize(theme.typography.label_large);

  auto button = UseEnvironment<ButtonStyle>();
  button.minimum_height = desktop::TabStrip(theme);
  button.padding = EdgeInsets::Symmetric(10.0F, 4.0F);
  button.corner_radii = CornerRadii{theme.shapes.extra_small};

  auto select = UseEnvironment<SelectStyle>();
  select.minimum_height = desktop::TabStrip(theme) + 2.0F;
  select.minimum_item_height = desktop::TabStrip(theme);
  select.trigger_padding = select.item_padding = EdgeInsets::Symmetric(8.0F, 4.0F);
  select.indicator_size = desktop::file_icon;
  select.corner_radii = CornerRadii{theme.shapes.extra_small};

  auto slider = UseEnvironment<SliderStyle>();
  slider.height = desktop::button;
  slider.track_height = 5.0F;
  slider.thumb_width = slider.thumb_height = 13.0F;
  slider.hovered_thumb_width = slider.hovered_thumb_height = 15.0F;
  slider.pressed_thumb_width = slider.pressed_thumb_height = 16.0F;
  slider.thumb_track_gap = 0.0F;
  slider.tick_size = slider.stop_indicator_size = 2.0F;

  auto toggle = UseEnvironment<SwitchStyle>();
  toggle.width = 34.0F;
  toggle.height = toggle.state_layer_size = 20.0F;
  toggle.minimum_interactive_height = desktop::TabStrip(theme);
  toggle.unchecked_thumb_radius = toggle.checked_thumb_radius = 7.0F;
  toggle.corner_radius = 10.0F;
  Environment controls;
  controls.Set(field);
  controls.Set(button);
  controls.Set(select);
  controls.Set(slider);
  controls.Set(toggle);
  return ProvideEnvironment(std::move(controls), std::move(panel));
}
} // namespace

[[huxerui::composable]]
View SettingsSearch(State<TextEditingValue> query, StringVariant label, std::string identifier, std::string key) {
  const auto& theme = UseTheme();
  auto style = UseEnvironment<TextFieldStyle>();
  style.show_label = false;
  style.outlined.minimum_height = IsMobilePlatform() ? 44.0F : desktop::TabStrip(theme) + 2.0F;
  style.outlined.background = theme.colors.surface_container_low;
  style.outlined.corner_radii = CornerRadii{theme.shapes.extra_small};
  style.padding = EdgeInsets::Symmetric(8.0F, 4.0F);
  style.leading_icon_size = style.trailing_icon_size = desktop::file_icon;
  style.icon_spacing = desktop::inset;
  style.text_style.font = style.text_style.font.WithSize(theme.typography.label_large);
  style.placeholder_style.font = style.placeholder_style.font.WithSize(theme.typography.label_large);

  auto field = TextField(query).Label(label).Placeholder(label).LeadingIcon(app::images::search)
      .Variant(TextFieldVariant::Outlined).LineLimits(TextFieldLineLimits::SingleLine())
      .InputConfiguration({.action = TextInputAction::Search, .autocorrect = false})
      .OnChanged([query](const TextEditingValue& value) { query = value; });
  if (!query->text.empty()) {
    field = std::move(field).TrailingIcon(app::images::close, l10n::clear_search)
        .OnTrailingIconClick([query] { query = TextEditingValue{}; });
  }
  return ProvideEnvironment(style, std::move(field).With(
      Semantics{.role = SemanticRole::SearchField, .identifier = std::move(identifier)}).Key(key));
}

[[huxerui::composable]]
View NavigationDialog(DialogContext context, StringVariant title, std::vector<NavigationPage> pages,
                      std::string initial_page, View footer) {
  const auto& theme = UseTheme();
  const auto& colors = theme.colors;
  const auto resources = UseService<Resources>();
  auto configuration = resources->Configuration();
  configuration.locale = UseEnvironment<Locale>();
  const auto selected = UseState(std::move(initial_page));
  const auto query = UseState(TextEditingValue{});
  const bool compact = UseViewportClass() == ViewportClass::Compact;
  const bool touch = IsMobilePlatform();
  const auto search = Fold(query->text);
  std::vector<std::size_t> matches;
  for (std::size_t i = 0; i < pages.size(); ++i) {
    const auto& page = pages[i];
    if (Fold(resources->GetString(page.title, configuration)).find(search) != std::string::npos ||
        Fold(page.id).find(search) != std::string::npos ||
        std::ranges::any_of(page.keywords, [&](const auto& keyword) {
          return Fold(resources->GetString(keyword, configuration)).find(search) != std::string::npos;
        })) matches.push_back(i);
  }
  // Filtering must not instantiate a matched plugin or discard a draft on the current page.
  const auto active = std::ranges::find(pages, selected.Get(), &NavigationPage::id);
  const auto index = active == pages.end() ? std::size_t{0} : static_cast<std::size_t>(active - pages.begin());
  std::vector<View> links;
  if (matches.empty()) links.push_back(Text(l10n::no_matches, TextRole::Label)
      .With(Foreground(colors.on_surface_variant), Semantics{.live_region = SemanticLiveRegion::Polite}));
  for (auto i : matches) {
    const auto& page = pages[i];
    const bool current = i == index;
    const auto tint = current ? colors.on_primary_container : colors.on_surface_variant;
    auto label = Text(page.title, TextRole::Label).LineLimit(1).Overflow(TextOverflow::Ellipsis);
    links.push_back(Row{
        compact ? View{} : Image(page.icon.value_or(app::images::extensions)).Tint(tint)
            .With(Frame{.width = desktop::icon, .height = desktop::icon}, Semantics{.hidden = true}),
        compact ? View(label) : std::move(label).With(Grow()),
    }.With(Frame{.min_height = (touch || compact) ? 44.0F : desktop::TabStrip(theme)},
              Padding(EdgeInsets::Symmetric(9.0F, 4.0F)), Spacing(8.0F),
              CrossAlign(CrossAxisAlignment::Center), CornerRadius(theme.shapes.extra_small),
              Background(current ? colors.primary_container : Color::Transparent()),
              Foreground(current ? colors.on_primary_container : colors.on_surface), Tooltip(page.title),
              Focusable{}, theme.interactions.indication, PointerCursor(PointerCursorKind::Hand),
              Semantics{.role = SemanticRole::Tab, .label = page.title, .identifier = "navigation-" + page.id,
                        .selected = current, .descendants = SemanticDescendantPolicy::Exclude})
        .OnClick([selected, id = page.id] { selected = id; }).Key("nav-" + page.id));
  }
  auto search_field = SettingsSearch(query, l10n::navigation_search, "navigation-search",
                                     "navigation-search-field");
  View navigation;
  if (compact) {
    auto tabs = ScrollView(Row{std::move(links)}.With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Center)))
        .ScrollAxis(Axis::Horizontal).With(ScrollBar()).Key("navigation-tabs");
    navigation = Column{std::move(search_field), std::move(tabs)}
        .With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Stretch));
  } else {
    navigation = Column{std::move(search_field),
        ScrollView(Column(std::move(links)).With(Spacing(2.0F), CrossAlign(CrossAxisAlignment::Stretch)))
            .With(Grow(), ScrollBar())}
        .With(Frame{.width = 176.0F}, Spacing(8.0F), CrossAlign(CrossAxisAlignment::Stretch));
  }
  View content = index < pages.size() ? pages[index].content(context) : Text(l10n::no_matches);
  const auto page_key = index < pages.size() ? pages[index].id : std::string("no-results");
  const bool manages_scrolling = index < pages.size() && pages[index].manages_scrolling;
  View page_body = manages_scrolling
      ? View(Column{std::move(content).With(Grow())}.With(CrossAlign(CrossAxisAlignment::Stretch)))
      : View(ScrollView(Column{std::move(content)}.With(Spacing(10.0F), Padding(EdgeInsets{.right = 6.0F}),
          CrossAlign(CrossAxisAlignment::Stretch))).With(ScrollBar()));
  auto detail = std::move(page_body).With(Grow(), Semantics{.identifier = page_key}).Key(page_key);
  View body = compact
      ? View(Column{std::move(navigation), std::move(detail)}
          .With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Stretch)))
      : View(Row{std::move(navigation), Row{}.With(Frame{.width = 1.0F}, Background(colors.outline)),
                 std::move(detail)}.With(Spacing(12.0F), CrossAlign(CrossAxisAlignment::Stretch)));

  const auto dismiss = [context] { context.Dismiss(); };
  const auto heading = Font::FromFamily(theme.typography.family, theme.typography.body_medium);
  auto header = Row{
      Text(title).Style(TextStyle{heading, colors.on_surface_variant}),
      Image(app::images::chevron_right).Tint(colors.on_surface_variant)
          .With(Frame{.width = desktop::file_icon, .height = desktop::file_icon}, Semantics{.hidden = true}),
      Text(index < pages.size() ? pages[index].title : StringVariant{l10n::no_matches})
          .Style(TextStyle{heading.WithWeight(FontWeight::SemiBold), colors.on_surface})
          .LineLimit(1).Overflow(TextOverflow::Ellipsis)
          .With(Grow(), Semantics{.role = SemanticRole::Heading, .heading_level = 1}),
      IconButton(app::images::close, l10n::close).OnClick(dismiss),
  }.With(Spacing(desktop::inset), CrossAlign(CrossAxisAlignment::Center));
  auto actions = Row{
      Row{footer}.With(Grow()),
      PrimaryAction(Button(l10n::done).OnClick(dismiss), theme)
          .With(Frame{.min_width = 72.0F, .min_height = touch ? 44.0F : desktop::TabStrip(theme)},
                Semantics{.identifier = "settings-done"}),
  }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center));
  auto panel = ScrollableDialogPanel(
      Column{std::move(header), Divider()}.With(Spacing(6.0F), CrossAlign(CrossAxisAlignment::Stretch)),
      std::move(body).With(Frame{.height = compact ? 480.0F : 444.0F}, ClipChildren()),
      Column{Divider(), std::move(actions)}.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Stretch)),
      theme, compact ? 420.0F : 816.0F).With(Padding(EdgeInsets::Symmetric(14.0F, 10.0F)), Spacing(12.0F));
  return SettingsControls(std::move(panel), theme);
}
} // namespace folio
