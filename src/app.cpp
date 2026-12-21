#include <huxerui/huxerui.h>
#ifndef FREEIDE_UI_TEST
#include "freeide_browser_config.h"
#endif
#ifdef FREEIDE_HAS_WEBVIEW
#include <huxerui/webview.h>
#include <freeide_editor_provider.h>
namespace folio {
freeide::plugins::BrowserPreview BrowserService();
}
#endif

#include <algorithm>
#include <array>

#include "app_resources.h"
#include "appearance.h"
#include "settings.h"
#include "source_highlight.h"
#include "editor_plugins.h"
#include "status_bar.h"
#include "workbench.h"
#include "workbench_metrics.h"

using namespace huxerui;
using folio::FindField;
using folio::FindPanelState;
using folio::UiFontScale;

namespace l10n = app::strings;

namespace {

struct FindNavigation {
  std::size_t count;
  std::optional<std::size_t> selected;
  bool ready;
  std::function<void(bool forward)> move;
};

struct FindReplacement {
  State<TextEditingValue> value;
  bool enabled;
  std::function<void(bool all)> apply;
};

void SetFindFieldFocus(State<FindPanelState> find, FindField field, bool focused) {
  find.Update([field, focused](FindPanelState& state) {
    if (focused) {
      state.focused = field;
    } else if (state.focused == field) {
      state.focused = FindField::None;
    }
  });
}

[[huxerui::composable]]
View FindBar(State<TextEditingValue> query, ViewHandle focus, State<FindPanelState> find, FindNavigation navigation,
             FindReplacement replacement, bool read_only, std::function<void()> close) {
  const auto& theme = UseTheme();
  const auto& colors = theme.colors;
  const bool compact = UseViewportClass() == ViewportClass::Compact;
  const bool touch = !UseApplication().SupportsMultipleWindows();
  const float size = touch ? 44.0F : 36.0F;
  const Frame button_size{.width = compact ? 32.0F : size, .height = size};
  const Frame toggle_size{.width = compact ? 36.0F : size, .height = size};
  auto style = UseEnvironment<TextFieldStyle>();
  style.show_label = false;
  style.text_style.font = style.text_style.font.WithSize(theme.typography.body_medium);
  style.placeholder_style.font = style.placeholder_style.font.WithSize(theme.typography.body_medium);
  style.standard = {.border = Color::Transparent(), .hovered_border = Color::Transparent(),
                    .focused_border = Color::Transparent(), .minimum_height = size};
  style.padding = EdgeInsets::Symmetric(compact ? 7.0F : 9.0F, 5.0F);
  style.leading_icon_size = 15.0F;
  style.icon_spacing = 7.0F;

  auto search = TextField(query);
  if (!compact) {
    search = std::move(search).LeadingIcon(app::images::search);
  }
  const auto field = std::move(search)
      .Label(l10n::find_in_document)
      .Placeholder(compact ? l10n::find_text : l10n::find_in_document)
      .Variant(TextFieldVariant::Standard)
      .LineLimits(TextFieldLineLimits::SingleLine())
      .InputConfiguration({.action = TextInputAction::Search, .autocorrect = false})
      .OnChanged([query](const TextEditingValue& value) { query = value; })
      .OnSubmitted([move = navigation.move] { move(true); })
      .On<ViewEvents::FocusChanged>([find](bool value) {
        SetFindFieldFocus(find, FindField::Query, value);
      })
      .On<ViewEvents::KeyIntercept>([move = navigation.move, query](const KeyEvent& event) {
        if (event.type != KeyEventType::Down || event.key != Key::Enter || !event.modifiers.shift ||
            event.modifiers.control || event.modifiers.alt || event.modifiers.meta || query->composition) {
          return false;
        }
        move(false);
        return true;
      })
      .With(focus, Grow(), Semantics{.role = SemanticRole::SearchField, .identifier = "find-query"});
  StringVariant count;
  StringVariant announcement;
  if (!query->text.empty()) {
    if (!navigation.ready) {
      count = "…";
      announcement = l10n::searching;
    } else if (navigation.selected && *navigation.selected < navigation.count) {
      count = std::to_string(*navigation.selected + 1) + (compact ? "/" : " / ") + std::to_string(navigation.count);
      announcement = StringVariant::Format(l10n::match_position, *navigation.selected + 1, navigation.count);
    } else {
      count = navigation.count == 0 && !compact
          ? StringVariant{l10n::no_matches} : StringVariant{std::to_string(navigation.count)};
      announcement = StringVariant::Format(navigation.count == 1 ? l10n::match_count_one : l10n::match_count_many,
                                           navigation.count);
    }
  }
  const bool can_navigate = navigation.count != 0 && !query->composition;
  const auto arrow = [&](const ImageResource& icon, StringVariant label, bool forward) {
    return IconButton(icon, label).OnClick([move = navigation.move, forward] { move(forward); })
        .With(button_size, Focusable(!touch), Enabled(can_navigate), Tooltip(label));
  };
  const auto group = Row {
    ProvideEnvironment(style, field),
    Text(count, TextRole::Label).Align(TextAlign::Center).VerticalAlign(TextVerticalAlign::Center)
        .LineLimit(1).Overflow(TextOverflow::Ellipsis)
        .With(Frame{.height = 18.0F, .min_width = compact ? 24.0F : 72.0F,
                    .max_width = compact ? std::optional{52.0F} : std::nullopt},
              FontSize(11.0F * UiFontScale(theme)), ClipChildren(), Foreground(colors.on_surface_variant),
              Semantics{.label = announcement, .identifier = "find-count", .live_region = SemanticLiveRegion::Polite,
                        .hidden = query->text.empty()}),
    arrow(app::images::chevron_up, l10n::previous_match, false),
    arrow(app::images::chevron_down, l10n::next_match, true),
  }.With(Grow(), CrossAlign(CrossAxisAlignment::Center), Background(colors.surface),
         Border{find->focused == FindField::Query ? colors.primary : colors.outline, 1.0F},
         CornerRadius(theme.shapes.medium));
  const auto replace_open = !read_only && find->replace_open;
  const auto toggle_label = replace_open ? l10n::hide_replacement : l10n::find_and_replace;
  View replace_controls;
  if (replace_open) {
    const auto replacement_field = Row {
      ProvideEnvironment(style, TextField(replacement.value)
          .Label(l10n::replacement_text)
          .Placeholder(l10n::replacement_text)
          .Variant(TextFieldVariant::Standard)
          .LineLimits(TextFieldLineLimits::SingleLine())
          .InputConfiguration({.autocorrect = false})
          .OnChanged([value = replacement.value](const TextEditingValue& next) { value = next; })
          .On<ViewEvents::FocusChanged>([find](bool value) { SetFindFieldFocus(find, FindField::Replacement, value); })
          .With(Grow(), Semantics{.identifier = "replace-text"})),
    }.With(Frame{.height = size}, Background(colors.surface),
           Border{find->focused == FindField::Replacement ? colors.primary : colors.outline, 1.0F},
           CornerRadius(theme.shapes.medium));
    const auto action = [&](StringResource label, bool all) {
      return Button(label).OnClick([apply = replacement.apply, all] { apply(all); })
          .With(Frame{.min_height = size}, Enabled(replacement.enabled));
    };
    const auto buttons = Row {action(l10n::replace, false), action(l10n::replace_all, true)}
        .With(Spacing(5.0F), MainAlign(compact ? MainAxisAlignment::End : MainAxisAlignment::Start),
              CrossAlign(CrossAxisAlignment::Center));
    replace_controls = compact
        ? View(Column {replacement_field, buttons}.With(Spacing(4.0F), CrossAlign(CrossAxisAlignment::Stretch)))
        : View(Row {View(replacement_field).With(Grow()), buttons}
                   .With(Spacing(5.0F), CrossAlign(CrossAxisAlignment::Center)));
  }
  return Column {
    Row {
      read_only ? View{} : View(IconButton(replace_open ? app::images::chevron_down : app::images::chevron_right,
                                          toggle_label)
          .OnClick([find, focus, touch] {
            const bool restore_query = find->replace_open && find->focused == FindField::Replacement && !touch;
            find.Update([](FindPanelState& state) {
              state.replace_open = !state.replace_open;
              if (!state.replace_open && state.focused == FindField::Replacement) {
                state.focused = FindField::None;
              }
            });
            if (restore_query) {
              focus.RequestFocus();
            }
          }).With(toggle_size, Focusable(!touch), Tooltip(toggle_label),
                  Semantics{.identifier = "toggle-replace", .expanded = replace_open})),
      group,
      IconButton(app::images::close, l10n::close_find).OnClick(close).With(button_size, Tooltip(l10n::close_find)),
    }.With(Spacing(compact ? 3.0F : 5.0F), CrossAlign(CrossAxisAlignment::Center)).Key("query-row"),
    replace_controls ? std::move(replace_controls).Key("replace-controls") : View{},
  }.On<ViewEvents::KeyIntercept>([close, query, value = replacement.value](const KeyEvent& event) {
    if (event.type == KeyEventType::Down && event.key == Key::Escape && !query->composition && !value->composition) {
      close();
      return true;
    }
    return false;
  }).With(Padding(EdgeInsets::Symmetric(compact ? 8.0F : 14.0F, 6.0F)),
          Spacing(5.0F),
          CrossAlign(CrossAxisAlignment::Stretch),
          Background(colors.surface_container));
}

} // namespace

namespace folio {

namespace ce = huxerui::codeeditor;

namespace {

class SourceHighlighter final : public ce::DecorationProvider {
 public:
  SourceHighlighter(std::string language, SyntaxHighlighter syntax)
      : analysis_(std::make_shared<SourceAnalysis>(std::move(language), std::move(syntax))) {}

  std::set<ce::DecorationType> GetCapabilities() const override {
    return {ce::DecorationType::SyntaxHighlight, ce::DecorationType::IndentGuide, ce::DecorationType::FlowGuide,
            ce::DecorationType::SeparatorGuide};
  }

  Task<void> ProvideDecorations(ce::DecorationContext context, ce::DecorationReceiver receiver) override {
    const auto analyze = [](std::stop_token stop, std::shared_ptr<SourceAnalysis> analysis,
                            ce::DecorationContext request, ce::DecorationReceiver target) {
      analysis->Analyze(request, [&](ce::DecorationResult result) { return target.Accept(std::move(result)); },
                        [&] { return target.IsCancelled(); }, stop);
    };
#if defined(__EMSCRIPTEN__) && !defined(__EMSCRIPTEN_PTHREADS__)
    analyze({}, analysis_, std::move(context), receiver);
    co_return;
#else
    co_await worker_.Run(analyze, analysis_, std::move(context), receiver);
#endif
  }

 private:
  std::shared_ptr<SourceAnalysis> analysis_;
  WorkerSequence worker_;
};

} // namespace

[[huxerui::composable]]
View WindowStatusBar(std::shared_ptr<EditorStatusSource> source, std::string message, View trail) {
  const auto read = source ? source->reader.Get() : nullptr;
  return EditorStatusBar(read ? (*read)() : std::vector<StatusBarEntry>{}, message, std::move(trail))
      .With(Frame{.min_height = 26.0F});
}

[[huxerui::composable]]
View ComparisonPane(std::shared_ptr<const Comparison> comparison, std::string language,
                    std::function<void(ce::DocumentSnapshot)> changed) {
  const auto controller = ce::UseDiffEditor();
  const auto& theme = UseTheme();
  const auto settings = UseService<SettingsStore>();
  const auto& prefs = settings->Get().editor;
  const auto syntax = settings->SyntaxFor(comparison->filename, language);
  const auto id = syntax ? syntax->name : language;
  const auto providers = UseState(std::array<std::shared_ptr<SourceHighlighter>, 2>{});
  Lifecycle([providers, id, syntax] {
    if (id.empty() || id == "text") return;
    const auto make = [&] { return std::make_shared<SourceHighlighter>(id, syntax ? syntax->highlight : nullptr); };
    providers = std::array{make(), make()};
  }, id, syntax);
  const auto split = UseState(true);
  const auto folded = UseState(false);
  const auto stats = UseState(ce::DiffStats{});
  ce::DiffOptions options;
  options.original.document = comparison->original;
  options.modified.document = comparison->modified;
  options.original.read_only = true;
  options.modified.read_only = false;
  options.diff_settings.show_hunk_actions = true;
  options.diff_settings.alignment_mode = ce::DiffAlignmentMode::JetBrains;
  options.diff_settings.view_mode = split.Get() ? ce::DiffViewMode::SideBySide : ce::DiffViewMode::Unified;
  options.diff_settings.collapse_unchanged_regions = folded.Get();
  options.editor_settings.editor_text_size = static_cast<float>(prefs.text_size);
  options.editor_settings.font_family = CodeFontFamily(prefs);
  options.editor_settings.line_spacing_mult = desktop::editor_line_spacing;
  options.editor_settings.line_number_margin = desktop::inset;
  options.editor_settings.content_start_padding = desktop::inset;
  const bool dark = theme.brightness == ThemeBrightness::Dark;
  options.theme = dark ? ce::EditorTheme::Dark() : ce::EditorTheme::Light();
  ConfigureSyntaxColors(*options.theme);
  if (providers.Get()[0]) {
    options.original.decoration_providers.push_back(providers.Get()[0]);
    options.modified.decoration_providers.push_back(providers.Get()[1]);
  }
  const auto fold = folded.Get() ? l10n::diff_expand : l10n::diff_collapse;
  const auto& count = stats.Get();
  auto mode_style = UseEnvironment<SegmentedButtonStyle>();
  mode_style.minimum_height = IsMobilePlatform() ? 36.0F : 24.0F;
  mode_style.minimum_segment_width = 42.0F;
  mode_style.padding = EdgeInsets::Symmetric(8.0F, 2.0F);
  mode_style.corner_radii = CornerRadii{5.0F};
  mode_style.background = theme.colors.surface;
  mode_style.selected_background = theme.colors.surface_container_high;
  mode_style.selected_label = theme.colors.on_surface;
  mode_style.border = mode_style.selected_border = Border{theme.colors.outline, 1.0F};
  mode_style.label_style = TextStyle{Font::System(theme.typography.label_large), theme.colors.on_surface_variant};
  const auto modes = SegmentedButton({"Split", "Unified"}, split.Get() ? 0U : 1U)
      .OnChanged([controller, split](std::size_t index) {
        split = index == 0;
        controller.SetViewMode(split.Get() ? ce::DiffViewMode::SideBySide : ce::DiffViewMode::Unified);
      }).Key("diff-layout");
  const auto added = dark ? Color::Rgb(119, 201, 150) : Color::Rgb(15, 119, 65);
  const auto removed = dark ? Color::Rgb(246, 117, 133) : Color::Rgb(178, 41, 55);
  const auto modified = dark ? Color::Rgb(130, 166, 248) : Color::Rgb(35, 86, 176);
  return Column{
      Row{
        Text(comparison->title, TextRole::Label).LineLimit(1).Overflow(TextOverflow::Ellipsis)
            .With(Grow(), Tooltip(comparison->title)),
        ProvideEnvironment(mode_style, modes),
        IconButton(app::images::indent, fold).OnClick([controller, folded] {
          folded = !folded.Get();
          if (folded.Get()) controller.CollapseAllUnchangedRegions();
          else controller.ExpandAllUnchangedRegions();
        }).With(Tooltip(fold)),
        IconButton(app::images::chevron_up, l10n::previous_change)
            .OnClick([controller] { controller.GoToPreviousHunk(); })
            .With(Enabled(count.hunk_count > 0), Tooltip(l10n::previous_change)),
        IconButton(app::images::chevron_down, l10n::next_change)
            .OnClick([controller] { controller.GoToNextHunk(); })
            .With(Enabled(count.hunk_count > 0), Tooltip(l10n::next_change)),
      }.With(Padding(EdgeInsets::Symmetric(desktop::inset, 0.0F)), CrossAlign(CrossAxisAlignment::Center)),
      Divider(),
      ce::DiffEditor(controller, std::move(options))
          .On<ce::DiffEvents::DiffUpdated>([stats](const ce::DiffUpdatedEvent& event) {
            stats = event.result.stats;
          })
          .On<ce::DiffEvents::ModifiedTextChanged>([controller, changed](const ce::TextChangedEvent&) {
            if (const auto document = controller.GetModifiedDocument()) changed(document->CreateSnapshot());
          }).With(Grow()).Key("plugin-comparison"),
      Divider(),
      Row{
        Text(StringVariant::Format(l10n::diff_count, std::to_string(count.hunk_count)), TextRole::Label)
            .LineLimit(1).Overflow(TextOverflow::Ellipsis).With(Grow()),
        Text("+" + std::to_string(count.added_lines), TextRole::Label).With(Foreground(added)),
        Text("−" + std::to_string(count.deleted_lines), TextRole::Label).With(Foreground(removed)),
        Text("~" + std::to_string(count.modified_lines), TextRole::Label).With(Foreground(modified)),
        Text(id.empty() ? "text" : id, TextRole::Label).With(Foreground(theme.colors.on_surface_variant)),
      }.With(Padding(EdgeInsets::Symmetric(8.0F, 3.0F)), Spacing(8.0F), CrossAlign(CrossAxisAlignment::Center)),
  }.With(Grow(), CrossAlign(CrossAxisAlignment::Stretch), ClipChildren());
}

[[huxerui::composable]]
View SourceEditorPane(ce::EditorController editor, SourceEditorOptions options) {
  const auto find_focus = UseViewHandle();
  const auto query = UseState(TextEditingValue{});
  const auto replacement = UseState(TextEditingValue{});
  const auto ready = UseState(false);
  const auto revision = UseState(std::uint64_t{0});
  const auto search = UseState(std::optional<ce::SearchState>{});
  const auto cursor = UseState(ce::TextPosition{});
  const auto find = options.find;
  const auto& theme = UseTheme();
  const auto settings = UseService<SettingsStore>();
  const bool showing_find = options.active && find->open;
  const auto refresh = [=] {
    if (!ready.Get() || query->composition) return;
    if (find->open && !query->text.empty()) {
      editor.Search({.pattern = query->text, .options = {.case_sensitive = true}});
    } else {
      editor.ClearSearch();
    }
    search = editor.GetSearchState();
  };
  Lifecycle([find_focus, showing_find] {
    if (showing_find) find_focus.RequestFocus();
  }, showing_find, find->focus_request);
  Lifecycle(refresh, ready.Get(), find->open, query->text, query->composition.has_value(), revision.Get());

  View find_bar;
  if (showing_find) {
    const auto& matches = search.Get();
    const bool current = matches && matches->pattern == query->text;
    const std::size_t count = current ? matches->match_count : 0;
    std::optional<std::size_t> selected;
    if (current && matches->current_index >= 0) selected = static_cast<std::size_t>(matches->current_index);
    find_bar = FindBar(query, find_focus, find, {count, selected, current, [=](bool forward) {
      if (query->composition) return;
      if (forward) editor.FindNextSearchMatch();
      else editor.FindPreviousSearchMatch();
      search = editor.GetSearchState();
    }}, {replacement, options.available && !options.read_only && count > 0 && !query->composition &&
        !replacement->composition && query->text != replacement->text, [=](bool all) {
      const auto matches = editor.GetSearchState();
      if (!matches || matches->pattern != query->text || query->composition || replacement->composition) return;
      if (all) editor.ReplaceAllSearchMatches(replacement->text);
      else if (matches->has_current_match || editor.FindNextSearchMatch()) editor.ReplaceCurrentSearchMatch(replacement->text);
      search = editor.GetSearchState();
    }}, options.read_only, [find, focus = options.focus, desktop = UseApplication().SupportsMultipleWindows()] {
      find.Update([](FindPanelState& state) {
        state.open = false;
        state.focused = FindField::None;
      });
      if (desktop) focus.RequestFocus();
    });
  }

#ifdef FREEIDE_HAS_DESKTOP_PLUGINS
  const auto editor_service = UseService<EditorPluginService>();
  const auto plugins = editor_service->plugins;
  const auto editor_focused = UseState(false);
  const auto mount = UseState(std::shared_ptr<EditorPluginMount>{});
  const auto document_load_revision = UseState(std::uint64_t{0});
  const bool plugin_available = plugins && plugins->ready.Get() &&
      plugins->package_work.Get() != FilePlugins::PackageWork::Changing &&
      plugins->package_work.Get() != FilePlugins::PackageWork::Installing;
  const auto plugin_revision = plugins ? plugins->revision.Get() : 0;
#ifdef FREEIDE_HAS_BUILTIN_LSP
  const language::EditorUi language_ui{UsePopup(), options.focus, options.open_location,
      UseString(l10n::lsp_definition), UseString(l10n::lsp_references), UseString(l10n::lsp_documentation),
      UseString(l10n::lsp_format), UseString(l10n::lsp_format_selection), UseString(l10n::lsp_no_definition),
      UseString(l10n::lsp_no_references), UseString(l10n::lsp_no_documentation), UseString(l10n::lsp_no_edits),
      UseString(l10n::lsp_not_ready), UseString(l10n::lsp_cut), UseString(l10n::lsp_copy), UseString(l10n::lsp_paste),
      UseString(l10n::lsp_select_all), UseString(l10n::lsp_open_link), UseString(l10n::lsp_copy_link)};
#endif
  Lifecycle([=] {
    // A catalog revision can add factories to a previously empty mount. Release
    // the old sessions before attaching replacements, without depending on mount
    // itself (writing that state must not restart this lifecycle).
    if (mount.Get()) mount.Get()->Detach();
    mount = nullptr;
    if (ready.Get() && plugin_available) {
      mount = std::make_shared<EditorPluginMount>(plugins, editor, options.local_path,
          editor_service->lsp_configuration
#ifdef FREEIDE_HAS_BUILTIN_LSP
          , language_ui
#endif
          );
    }
  }, ready, document_load_revision, plugin_available, plugin_revision, settings->lsp_revision.Get(), plugins, editor, options.local_path,
     std::string(UseEnvironment<Locale>().LanguageTag()));
  Lifecycle([mount] {
    return [mount] { if (mount.Get()) mount.Get()->Detach(); };
  });
  Lifecycle([=] {
    if (editor_focused.Get() && options.active && options.available && !showing_find) {
      editor_service->focused_editor_key = [=](const KeyEvent& event) {
        const auto instance = mount.Get();
        return instance && instance->HandleKey(event);
      };
      return std::function<void()>([editor_service] { editor_service->focused_editor_key = {}; });
    }
    return std::function<void()>([] {});
  }, editor_focused.Get(), options.active, options.available, showing_find);

#endif
  ce::EditorOptions editor_options;
  editor_options.document = options.document;
  editor_options.focus_handle = options.focus;
  const auto& preferences = settings->Get().editor;
  editor_options.settings.editor_text_size = static_cast<float>(preferences.text_size);
  editor_options.settings.font_family = CodeFontFamily(preferences);
  editor_options.settings.read_only = options.read_only;
#ifdef FREEIDE_HAS_DESKTOP_PLUGINS
  editor_options.settings.text_input_enabled = !mount.Get() || mount.Get()->TextInputEnabled();
  if (const auto& extension = mount.Get()) editor_options.settings.caret_shape = extension->CaretShape();
#endif
  editor_options.theme = ce::EditorTheme::FromThemeSpec(theme);
  const bool desktop = UseApplication().SupportsMultipleWindows();
  if (desktop) {
    editor_options.settings.line_spacing_mult = desktop::editor_line_spacing;
    editor_options.settings.line_number_margin = desktop::inset;
    editor_options.settings.content_start_padding = desktop::inset;
    editor_options.theme->gutter_background = theme.colors.surface;
    editor_options.theme->current_line_number_color = theme.colors.primary;
  }
  const auto language = UseState(std::shared_ptr<const ce::LanguageConfiguration>{});
  const auto highlighter = UseState(std::shared_ptr<SourceHighlighter>{});
  ConfigureSyntaxColors(*editor_options.theme);
  const auto syntax = settings->SyntaxFor(options.filename, options.language);
  const auto id = syntax ? syntax->name : options.language;
  Lifecycle([=] {
    language = std::make_shared<const ce::LanguageConfiguration>(ce::LanguageConfiguration{.language_id = id});
  }, id);
  Lifecycle([=] {
    highlighter = id == "text" ? nullptr : std::make_shared<SourceHighlighter>(id, syntax ? syntax->highlight : nullptr);
  }, editor, id, syntax);
  editor_options.language_configuration = language.Get();
  if (const auto& provider = highlighter.Get()) editor_options.decoration_providers.push_back(provider);
  const auto source = options.status_source;
  const auto navigation = source ? source->navigation : nullptr;
  Lifecycle([navigation, editor, focus = options.focus] {
    if (navigation) {
      navigation->line = editor.GetCursorPosition().value_or(ce::TextPosition{}).line;
      navigation->jump = [editor, focus](std::size_t line) {
        editor.SetCursorPosition({line, 0});
        editor.ScrollToLine(line);
        focus.RequestFocus();
      };
    }
    return [navigation] { if (navigation) navigation->jump = {}; };
  }, navigation, editor, options.focus);
  const auto target = navigation ? navigation->target.Get() : std::nullopt;
  Lifecycle([=] {
    if (!target || !options.active || !ready.Get()) return;
    navigation->target = std::nullopt;
    if (editor.GotoPosition(target->start)) editor.SetSelection(*target);
    options.focus.RequestFocus();
  }, target, ready.Get(), options.active, navigation, editor);
  const auto language_tip = UseString(l10n::status_language);
  const auto position_tip = UseString(l10n::status_cursor);
  Lifecycle([=] {
    auto read = std::make_shared<EditorStatusSource::Read>([=] {
      const auto position = cursor.Get();
      std::vector<StatusBarEntry> items{
          {.id = "freeide.language", .text = id, .tooltip = language_tip, .right = true},
          {.id = "freeide.position", .text = std::to_string(position.line + 1) + ":" + std::to_string(position.column + 1),
           .tooltip = position_tip, .right = true},
      };
#ifdef FREEIDE_HAS_DESKTOP_PLUGINS
      if (const auto instance = mount.Get()) {
        for (auto& item : instance->StatusItems()) items.push_back(std::move(item));
      }
#endif
      return items;
    });
    if (source) source->reader = read;
    return [source, read] {
      if (source && source->reader.Get() == read) source->reader = nullptr;
    };
  }, source, id, language_tip, position_tip);
  const bool can_undo = editor.CanUndo();
  const bool can_redo = editor.CanRedo();
  const bool editable = options.available && !options.read_only;
  const auto compare = options.compare_saved;
  const auto tools = [editor, compare, ready, can_undo, can_redo, editable, desktop] {
    const float size = desktop ? desktop::button : 44.0F;
    const auto tool = [&](const ImageResource& icon, StringVariant label, bool enabled, auto execute) {
      return IconButton(icon, label).OnClick(std::move(execute)).With(
          Enabled(editable && enabled), Tooltip(label), Frame{.width = size, .height = size});
    };
    return Row {
      tool(app::images::undo, l10n::undo, can_undo, [editor] { editor.Undo(); }),
      tool(app::images::redo, l10n::redo, can_redo, [editor] { editor.Redo(); }),
      compare ? tool(app::images::compare, l10n::show_changes, ready.Get(), compare) : View{},
    }.With(CrossAlign(CrossAxisAlignment::Center));
  };
  // Leave room for the tabs in compact windows and keep touch controls on mobile.
  const auto viewport = UseViewportClass();
  const bool in_tabs = desktop && source && viewport != ViewportClass::Compact;
  Lifecycle([source, in_tabs, tools] {
    auto current = in_tabs ? std::make_shared<EditorStatusSource::Tools>(tools) : nullptr;
    if (current) source->tools = current;
    return [source, current] {
      if (current && source->tools.Get() == current) source->tools = nullptr;
    };
  }, source, in_tabs, editor, can_undo, can_redo, editable, static_cast<bool>(compare));
  return Column {
    in_tabs ? View{} : Row{tools(), Spacer().With(Grow())}.With(
        Padding(EdgeInsets::Symmetric(4.0F, 2.0F)), Background(theme.colors.surface)),
    in_tabs ? View{} : Divider(),
    find_bar,
    ce::CodeEditor(editor, std::move(editor_options))
        .On<ce::EditorEvents::DocumentLoaded>([=] {
          ready = true;
#ifdef FREEIDE_HAS_DESKTOP_PLUGINS
          ++document_load_revision;
#endif
        })
#ifdef FREEIDE_HAS_DESKTOP_PLUGINS
        .On<ViewEvents::FocusChanged>([editor_focused, mount](bool focused) {
          editor_focused = focused;
          if (!focused && mount.Get()) mount.Get()->CancelCompletion();
        })
#ifdef FREEIDE_HAS_BUILTIN_LSP
        .On<ce::EditorEvents::PointerPressed>([mount](const PointerEvent& event) {
          const auto instance = mount.Get();
          return instance && instance->language_editor && instance->language_editor->Pointer(event);
        })
        .On<ce::EditorEvents::ContextMenuItemClicked>([mount](const ce::ContextMenuItemClickEvent& event) {
          if (const auto instance = mount.Get(); instance && instance->language_editor) instance->language_editor->Menu(event);
        })
        .On<ce::EditorEvents::ScrollChanged>([mount](const ce::ScrollChangedEvent&) {
          if (const auto instance = mount.Get(); instance && instance->language_editor) instance->language_editor->Dismiss();
        })
#endif
        .On<ViewEvents::Hover>([editor, mount](const HoverEvent& event) {
          if (const auto instance = mount.Get()) {
            const auto position = event.type == HoverEventType::Leave ? std::nullopt : editor.GetTextPositionAt(event.position);
            instance->Hover(position ? std::optional<freeide::plugins::EditorPosition>(
                freeide::plugins::EditorPosition{position->line, position->column}) : std::nullopt);
          }
        })
        .On<ViewEvents::KeyIntercept>([=](const KeyEvent& event) {
          if (const auto instance = mount.Get(); instance && options.active && options.available) {
            if (event.type == KeyEventType::Down && (event.modifiers.control || event.modifiers.meta) &&
                options.command_shortcut && !editor.IsComposing() && options.command_shortcut(event)) return true;

            return instance->HandleKey(event);
          }
          return false;
        })
#endif
        .On<ce::EditorEvents::TextChanged>([=](const ce::TextChangedEvent& change) {
#ifdef FREEIDE_HAS_DESKTOP_PLUGINS
          if (const auto instance = mount.Get()) instance->Changed(change);
#endif
          if (const auto document = editor.GetDocument()) options.changed(document->CreateSnapshot());
          ++revision;
        })
        .On<ce::EditorEvents::CursorChanged>([cursor, navigation](const ce::CursorChangedEvent& event) {
          cursor = event.cursor_position;
          if (navigation && navigation->line.Get() != event.cursor_position.line) navigation->line = event.cursor_position.line;
        })
        .With(Grow(), Enabled(options.available),
              Semantics{.role = SemanticRole::TextField, .label = l10n::document_editor,
                        // Match CodeEditor's full-text accessibility limit. For large documents
                        // the editor itself publishes a bounded window of visible text.
                        .value = options.document.GetByteLength() <= 16 * 1024 ? options.document.GetText() : std::string{},
                        .identifier = "article-editor"}).Key("source-editor"),
  }.With(CrossAlign(CrossAxisAlignment::Stretch), Background(theme.colors.background));
}

} // namespace folio

View App() {
  const auto settings = UseService<folio::SettingsStore>();
  const auto dispatch = UseState(folio::WorkbenchKeyHandler{});
#ifdef FREEIDE_HAS_DESKTOP_PLUGINS
  const auto editor_service = UseService<folio::EditorPluginService>();
#endif
  View workbench = folio::Workbench(dispatch);
#ifdef FREEIDE_HAS_WEBVIEW
  workbench = ProvideEnvironment(folio::BrowserService(), std::move(workbench));
#endif
  // The application root receives keys even when no child control owns focus.
  return Stack {
    ProvideEnvironment(Locale::FromLanguageTag(settings->Get().locale),
        Theme(folio::FolioTheme(settings->CurrentTheme(UseSystemThemeBrightness()), settings->Get().ui_font_percent),
              std::move(workbench))),
  }.On<ViewEvents::KeyIntercept>([=](const KeyEvent& event) {
#ifdef FREEIDE_HAS_DESKTOP_PLUGINS
    if (event.key == Key::R && event.modifiers.control && !event.modifiers.alt && !event.modifiers.meta &&
        editor_service->focused_editor_key && editor_service->focused_editor_key(event)) return true;
#endif
    const auto& handler = dispatch.Get();
    return handler && handler(event);
  });
}

#ifndef FREEIDE_UI_TEST
const Application application{
    App,
    {
        .window = folio::FolioWindowOptions(),
        .show_debug_overlay = false,
        .application_hooks = {
#ifdef FREEIDE_HAS_WEBVIEW
            huxerui::InstallWebView,
#endif
            folio::InstallFolio,
        },
        .window_hooks = {folio::InstallWorkbench},
    }
};
#endif
