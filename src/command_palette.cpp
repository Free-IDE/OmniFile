#include "command_palette.h"

#include <algorithm>
#include <utility>

#include <huxerui/huxerui.h>

#include "appearance.h"
#include "settings.h"
#include "app_resources.h"

using namespace huxerui;

namespace l10n = app::strings;

namespace folio {
namespace {

using MatchRank = std::pair<int, std::size_t>;

std::string NormalizeSearch(std::string_view text) {
  std::string normalized;
  normalized.reserve(text.size());
  bool space = false;
  for (const auto character : text) {
    if (character == ' ' || character == '\t' || character == '\r' || character == '\n') {
      space = !normalized.empty();
      continue;
    }
    if (space) {
      normalized += ' ';
      space = false;
    }
    normalized += character >= 'A' && character <= 'Z' ? static_cast<char>(character + ('a' - 'A')) : character;
  }
  return normalized;
}

std::size_t Utf8CharacterLength(unsigned char lead) {
  if (lead < 0x80) {
    return 1;
  }
  if (lead < 0xe0) {
    return 2;
  }
  return lead < 0xf0 ? 3 : 4;
}

std::optional<MatchRank> RankMatch(std::string_view query, std::string_view text) {
  const auto candidate = NormalizeSearch(text);
  if (candidate == query) {
    return MatchRank{0, 0};
  }
  if (candidate.starts_with(query)) {
    return MatchRank{1, candidate.size() - query.size()};
  }
  if (const auto match = candidate.find(query); match != candidate.npos) {
    return MatchRank{2, match};
  }
  std::size_t start = candidate.npos;
  std::size_t end = 0;
  std::size_t matched = 0;
  while (!query.empty()) {
    const auto character = query.substr(0, Utf8CharacterLength(static_cast<unsigned char>(query.front())));
    query.remove_prefix(character.size());
    if (character == " ") {
      continue;
    }
    const auto offset = candidate.find(character, end);
    if (offset == candidate.npos) {
      return std::nullopt;
    }
    start = std::min(start, offset);
    end = offset + character.size();
    matched += character.size();
  }
  return MatchRank{3, end - start - matched};
}

std::optional<MatchRank> RankCommand(std::string_view query, const ShortcutCommand& command,
                                     std::string_view label, std::string_view group_label) {
  auto rank = RankMatch(query, label);
  if (const auto original = RankMatch(query, command.label); original && (!rank || *original < *rank)) {
    rank = original;
  }
  auto aliases = command.search_aliases;
  while (!aliases.empty()) {
    const auto separator = aliases.find('|');
    if (const auto alias = RankMatch(query, aliases.substr(0, separator)); alias && (!rank || *alias < *rank)) {
      rank = alias;
    }
    if (separator == aliases.npos) {
      break;
    }
    aliases.remove_prefix(separator + 1);
  }
  const auto group = RankMatch(query, group_label);
  if (group && !rank) {
    return MatchRank{4, group->second};
  }
  return rank;
}

struct CommandResult {
  std::string id;
  std::string label;
  CommandState state;
  MatchRank rank;
  const ShortcutCommand* builtin = nullptr;
  std::function<void()> execute;
  std::optional<KeyCombination> shortcut;
};

std::vector<CommandResult> FindCommands(std::string_view query, const CommandPaletteOptions& options,
                                        const Resources& resources, const ResourceConfiguration& configuration) {
  const auto normalized = NormalizeSearch(query);
  std::vector<CommandResult> results;
  for (const auto& command : ShortcutCommands()) {
    if (command.command == FolioCommand::OpenCommandPalette) {
      continue;
    }
    auto label = resources.GetString(CommandLabel(command), configuration);
    const auto rank = normalized.empty() ? std::optional{MatchRank{}} : RankCommand(
        normalized, command, label, resources.GetString(l10n::workbench, configuration));
    if (rank) {
      const auto state = options.state(command);
      if (state.enabled || !normalized.empty()) {
        results.push_back({std::string(command.id), std::move(label), state, *rank, &command, {}});
      }
    }
  }
  for (const auto& action : options.actions) {
    if (!action.enabled()) continue;
    auto rank = normalized.empty() ? std::optional{MatchRank{}} : RankMatch(normalized, action.label);
    if (!action.alias.empty()) {
      const auto other = RankMatch(normalized, action.alias);
      if (other && (!rank || *other < *rank)) rank = other;
    }
    if (rank) {
      results.push_back({action.id, action.label, {true}, *rank, nullptr, action.execute,
                         action.shortcut ? action.shortcut() : std::nullopt});
    }
  }
  std::stable_sort(results.begin(), results.end(), [](const auto& left, const auto& right) {
    return left.rank < right.rank;
  });
  return results;
}

void RevealResult(const ScrollController& scroll, std::size_t index, float row_height) {
  const auto metrics = scroll.Metrics();
  const float top = static_cast<float>(index) * row_height;
  const float bottom = top + row_height;
  if (top < metrics.offset) {
    scroll.ScrollTo(top);
  } else if (bottom > metrics.offset + metrics.viewport_extent) {
    scroll.ScrollTo(bottom - metrics.viewport_extent);
  }
}

View CommandRow(const CommandResult& result, std::span<const KeyCombination> keys, bool selected,
                float height, const ThemeSpec& theme, std::function<void()> run) {
  const auto& colors = theme.colors;
  const auto& name = result.label;
  const auto shortcut = keys.empty() ? std::string{} : PreferredShortcutLabel(keys);
  const auto id = "palette-" + result.id;
  View status;
  if (!result.state.enabled) {
    status = Text(l10n::unavailable_here, TextRole::Label)
        .With(FontSize(11.0F * UiFontScale(theme)), Foreground(colors.on_surface_variant));
  }
  const auto shortcut_view = shortcut.empty() ? View{} : View(
      Text(shortcut, TextRole::Label)
          .Style(TextStyle{Font::Monospace(11.0F * UiFontScale(theme)), colors.on_surface_variant})
          .With(Padding(EdgeInsets::Symmetric(6.0F, 4.0F)),
                Background(colors.surface_container_high), CornerRadius(theme.shapes.extra_small)));
  return Row {
    Column {
      Text(name, TextRole::Label).With(Foreground(result.state.enabled ? colors.on_surface : colors.on_surface_variant)),
      status,
    }.With(Grow(), Spacing(2.0F), CrossAlign(CrossAxisAlignment::Start)),
    shortcut_view,
  }.OnClick(std::move(run)).With(
      Frame{.height = height}, Padding(EdgeInsets::Symmetric(9.0F, 2.0F)), Spacing(7.0F),
      CrossAlign(CrossAxisAlignment::Center), CornerRadius(theme.shapes.small), Focusable{},
      Background(selected && result.state.enabled ? colors.primary_container : Color::Transparent()),
      Enabled(result.state.enabled), PointerCursor(PointerCursorKind::Hand), theme.interactions.indication,
      Semantics{.role = SemanticRole::Button, .label = name,
                .value = shortcut.empty() ? std::nullopt : std::optional<StringVariant>{shortcut},
                .state_description = result.state.enabled ? std::nullopt
                    : std::optional<StringVariant>{l10n::unavailable_in_context},
                .identifier = id, .selected = selected,
                .descendants = SemanticDescendantPolicy::Exclude}
  ).Key(id);
}

} // namespace

[[huxerui::composable]]
View CommandPalette(DialogContext context, CommandPaletteOptions options) {
  const auto& theme = UseTheme();
  const auto& colors = theme.colors;
  const bool compact = UseViewportClass() == ViewportClass::Compact;
  const auto search = UseState(TextEditingValue{});
  const auto selected = UseState(std::string{});
  const auto scroll = UseScrollController();
  const auto completion = UseState(std::make_shared<std::function<void()>>()).Get();
  // Let the dialog finish restoring focus before requesting a new target or opening another layer.
  Lifecycle([completion, tasks = options.window_tasks, closed = options.on_closed] {
    return [completion, tasks, closed] {
      tasks.Post([completion, closed] {
        closed(static_cast<bool>(*completion));
        if (*completion) {
          std::exchange(*completion, {})();
        }
      });
    };
  }, completion);
  const auto query = search->text;
  const auto resources = UseService<Resources>();
  auto configuration = resources->Configuration();
  configuration.locale = UseEnvironment<Locale>();
  const auto results = FindCommands(query, options, *resources, configuration);
  const auto current = std::ranges::find_if(results, [id = selected.Get()](const auto& result) {
    return result.id == id;
  });
  const std::size_t index = current == results.end() ? 0 : static_cast<std::size_t>(current - results.begin());
  const auto invoke = [search, completion, context, run = options.invoke](const CommandResult& result) {
    if (search->composition || *completion || !result.state.enabled) {
      return;
    }
    auto after_dismiss = result.builtin ? run(*result.builtin) : result.execute;
    if (after_dismiss && context.Dismiss()) {
      *completion = std::move(after_dismiss);
    }
  };
  const float row_height = compact ? 51.0F : 46.0F;
  const auto on_key = [search, query, selected, scroll, row_height, results, index, invoke](const KeyEvent& event) {
    if (event.type != KeyEventType::Down || event.modifiers.shift || event.modifiers.control || event.modifiers.alt ||
        event.modifiers.meta || search->composition ||
        (event.key != Key::ArrowUp && event.key != Key::ArrowDown && event.key != Key::Enter)) {
      return false;
    }
    if (results.empty() || query != search->text) {
      return true;
    }
    if (event.key == Key::Enter) {
      if (!event.repeat && results[index].state.enabled) {
        invoke(results[index]);
      }
      return true;
    }
    const int step = event.key == Key::ArrowDown ? 1 : -1;
    for (auto next = static_cast<std::ptrdiff_t>(index) + step;
         next >= 0 && next < static_cast<std::ptrdiff_t>(results.size()); next += step) {
      const auto& result = results[static_cast<std::size_t>(next)];
      if (result.state.enabled) {
        selected = result.id;
        RevealResult(scroll, static_cast<std::size_t>(next), row_height);
        break;
      }
    }
    return true;
  };
  const float header_height = 40.0F;
  auto field_style = UseEnvironment<TextFieldStyle>();
  field_style.show_label = false;
  field_style.padding = EdgeInsets::Symmetric(12.0F, 8.0F);
  field_style.leading_icon_size = 16.0F;
  field_style.outlined = {
      .background = colors.surface_container_low, .border = colors.outline, .hovered_border = colors.outline,
      .focused_border = colors.primary, .corner_radii = CornerRadii{theme.shapes.medium}, .minimum_height = header_height,
  };
  const auto field = TextField(search).Label(l10n::search_commands).Placeholder(l10n::search_commands)
      .LeadingIcon(app::images::search)
      .Variant(TextFieldVariant::Outlined)
      .InputConfiguration({.action = TextInputAction::Search, .autocorrect = false})
      .OnChanged([search, selected, scroll](const TextEditingValue& value) {
        if (search->text != value.text) {
          selected = std::string{};
          scroll.ScrollTo(0.0F);
        }
        search = value;
      })
      .On<ViewEvents::KeyIntercept>(on_key)
      .With(options.initial_focus, Grow(), Frame{.height = header_height},
            Semantics{.role = SemanticRole::SearchField, .identifier = "palette-query"})
      .Key("palette-query");
  auto close_style = UseEnvironment<IconButtonStyle>();
  close_style.minimum_interactive_size = header_height;
  close_style.state_layer_size = header_height;
  close_style.corner_radius = theme.shapes.medium;
  const auto close = IconButton(app::images::close, l10n::close_palette).OnClick([context] { context.Dismiss(); })
      .With(Frame{.width = header_height, .height = header_height}, Background(colors.surface_container_high),
            CornerRadius(theme.shapes.medium), Tooltip(l10n::close_palette), Semantics{.identifier = "palette-close"});
  const auto header = Row {
    ProvideEnvironment(field_style, field),
    ProvideEnvironment(close_style, close),
  }.With(Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center));
  const auto& overrides = UseService<SettingsStore>()->Get().shortcuts;
  Views rows;
  for (std::size_t i = 0; i < results.size(); ++i) {
    const auto& result = results[i];
    auto keys = result.builtin ? EffectiveShortcuts(overrides, *result.builtin) : std::span<const KeyCombination>{};
    if (result.shortcut) keys = std::span<const KeyCombination>(&*result.shortcut, 1);
    rows.Add(CommandRow(result, keys, i == index, row_height, theme,
                        [invoke, result] { invoke(result); }));
  }
  if (results.empty()) {
    rows.Add(Text(l10n::no_matching_commands, TextRole::Label)
        .With(Padding(EdgeInsets::Symmetric(9.0F, 14.0F)), Foreground(colors.on_surface_variant),
              Semantics{.live_region = SemanticLiveRegion::Polite}));
  }
  const auto list = ScrollView(Column {rows}.With(CrossAlign(CrossAxisAlignment::Stretch)))
      .Controller(scroll).With(Frame{.max_height = compact ? 460.0F : 380.0F}, ScrollBar());
  return ScrollableDialogPanel(header, list, {}, theme, compact ? 420.0F : 570.0F)
      .With(Semantics{.label = l10n::command_palette, .identifier = "command-palette"}).Key("command-palette");
}

} // namespace folio
