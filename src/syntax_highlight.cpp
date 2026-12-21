#include "source_highlight.h"

#include <atomic>

#include <algorithm>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>

#include <sweetline/sweetline.h>
#include <nlohmann/json.hpp>

namespace folio {
namespace {

struct SyntaxProfile {
  struct {
    std::string_view id;
    std::string_view label;
  } language;
  std::string_view syntax;
};

#include "freeide_syntax_profiles.inc"

std::optional<huxerui::Color> TokenColor(std::string_view name, bool dark) {
  using huxerui::Color;
  if (name == "keyword" || name == "preprocessor" || name == "macro") {
    return dark ? Color::Rgb(218, 178, 255) : Color::Rgb(105, 48, 149);
  }
  if (name == "string" || name == "character" || name == "escape") {
    return dark ? Color::Rgb(164, 214, 162) : Color::Rgb(36, 104, 54);
  }
  if (name == "number" || name == "constant") {
    return dark ? Color::Rgb(255, 193, 137) : Color::Rgb(151, 64, 15);
  }
  if (name == "punctuation") {
    return dark ? Color::Rgb(160, 177, 198) : Color::Rgb(83, 94, 112);
  }
  if (name == "variable") {
    return dark ? Color::Rgb(145, 215, 210) : Color::Rgb(11, 99, 102);
  }
  if (name == "comment") {
    return dark ? Color::Rgb(166, 174, 186) : Color::Rgb(88, 98, 113);
  }
  if (name == "class" || name == "type" || name == "annotation" || name == "function" ||
      name == "method" || name == "builtin" || name == "selector" || name == "url") {
    return dark ? Color::Rgb(143, 204, 251) : Color::Rgb(25, 91, 148);
  }
  return std::nullopt;
}

constexpr const char* style_names[] = {
    "keyword", "preprocessor", "macro", "string", "character", "escape", "number", "constant", "comment",
    "class", "type", "annotation", "function", "builtin", "selector", "url", "method", "punctuation", "variable"};
constexpr std::uint32_t style_base = 0x01000000U;

std::uint32_t CountBreaks(std::string_view text) {
  std::uint32_t breaks = 0;
  for (std::size_t i = 0; i < text.size(); ++i) {
    if (text[i] == '\r' || text[i] == '\n') ++breaks;
    if (text[i] == '\r' && i + 1 < text.size() && text[i + 1] == '\n') ++i;
  }
  return breaks;
}

class SnapshotLines final : public sweetline::LineSource {
 public:
  ce::DocumentSnapshot document;

  std::uint32_t lineCount() const override {
    return static_cast<std::uint32_t>(std::min<std::size_t>(document.GetLineCount(), UINT32_MAX));
  }

  bool readLine(std::uint32_t line, std::string_view& view, std::string& scratch) const override {
    if (line >= lineCount()) return false;
    constexpr std::size_t limit = 24576;
    scratch = document.GetLineColumns(line) > limit ? document.GetLineSlice(line, 0, limit)
                                                    : document.GetLineText(line);
    view = scratch;
    return true;
  }
};

} // namespace

void ConfigureSyntaxColors(ce::EditorTheme& theme) {
  const auto bg = theme.background_color;
  const bool dark = 0.2126F * bg.red + 0.7152F * bg.green + 0.0722F * bg.blue < 0.5F;
  for (std::uint32_t i = 0; i < std::size(style_names); ++i) {
    if (auto color = TokenColor(style_names[i], dark)) {
      theme.text_styles.insert_or_assign(style_base + i + 1, ce::EditorTextStyle{*color});
    }
  }
}

struct CompiledSyntax {
  sweetline::Engine engine;
  std::shared_ptr<const sweetline::Syntax> syntax;

  CompiledSyntax() {
    for (std::uint32_t i = 0; i < std::size(style_names); ++i) engine.registerStyle(style_names[i], i + 1);
  }
};

SyntaxHighlighter CompileSyntaxHighlighter(const std::string& grammar, std::string_view name) {
  auto compiled = std::make_shared<CompiledSyntax>();
  try {
    compiled->syntax = compiled->engine.compileJson(grammar);
  } catch (const sweetline::SyntaxCompileError& error) {
    throw std::invalid_argument(error.what());
  }
  if (!compiled->syntax || compiled->syntax->name() != name) {
    throw std::invalid_argument("The syntax name does not match the grammar");
  }
  return compiled;
}

namespace {
// SweetLine resolves importSyntax while compiling, in the same engine.
SyntaxHighlighter CompileBuiltin(const SyntaxProfile& profile) {
  const auto id = profile.language.id;
  auto compiled = std::make_shared<CompiledSyntax>();
  for (const auto& dep : profiles) {
    const auto key = dep.language.id;
    if (key == id) break;
    if (id == "markdown" || ((id == "html" || id == "jsx") && key == "javascript") ||
        (id == "tsx" && key == "typescript") || (id == "tiecode" && (key == "java" || key == "cpp"))) {
      compiled->engine.compileJson(std::string(dep.syntax));
    }
  }
  if (id == "c" || id == "cpp") {
    // SweetLine ships brace scopes without branch keywords for C and C++.
    auto json = nlohmann::json::parse(profile.syntax);
    auto& branches = json.at("scopeRules").at("rules").at(0)["branches"];
    branches = {"if", "else", "case", "default"};
    if (id == "cpp") branches.push_back("catch");
    compiled->syntax = compiled->engine.compileJson(json.dump());
    return compiled;
  }
  if (id != "markdown") {
    compiled->syntax = compiled->engine.compileJson(std::string(profile.syntax));
    return compiled;
  }
  // Extend the bundled Markdown rules with tilde fences, info strings and CSS.
  auto json = nlohmann::json::parse(profile.syntax);
  auto& states = json["states"];
  auto& rules = states["default"];
  // A table state consumed the next line before returning to default.
  // Match each row independently so tags, links and fences remain visible.
  std::erase_if(rules.get_ref<nlohmann::json::array_t&>(), [](const auto& rule) {
    return rule.value("state", "") == "table";
  });
  auto& table = states.at("table");
  rules.push_back(table.at(0));
  rules.push_back(table.at(1));
  states.erase("table");
  auto fallback = std::find_if(rules.begin(), rules.end(), [](const auto& r) { return r.value("state", "") == "codeBlockPlain"; });
  if (fallback != rules.end()) {
    auto css = *fallback;
    css["state"] = "codeBlockCss";
    css["pattern"] = "^(```)[ \\t]*(css)[ \\t]*$";
    states["codeBlockCss"] = {{{"include", "fencedCodeBlockCloseRule"}}, {{"importSyntax", "css"}}};
    rules.insert(fallback, css);
  }
  auto& close = json["fragments"]["fencedCodeBlockCloseRule"][0]["pattern"];
  close = R"(^ {0,3}(`{3,})[ \t]*$)";
  json["fragments"]["tildeClose"] = json["fragments"]["fencedCodeBlockCloseRule"];
  json["fragments"]["tildeClose"][0]["pattern"] = R"(^ {0,3}(~{3,})[ \t]*$)";
  auto expanded = nlohmann::json::array();
  for (auto rule : rules) {
    const auto name = rule.value("state", "");
    if (name.starts_with("codeBlock")) {
      auto pattern = rule.at("pattern").get<std::string>();
      pattern.replace(0, 6, "^ {0,3}(`{3,})");
      pattern.replace(pattern.rfind(')'), std::string::npos, R"()(?:[ \t]+.*)?$)");
      if (name == "codeBlockPlain") pattern = R"(^ {0,3}(`{3,})[ \t]*(.*)$)";
      if (name != "codeBlockPlain") {
        const auto label = pattern.find('(', pattern.find(')') + 1);
        pattern.insert(pattern.find(')', label) + 1, R"(\}?)");
        pattern.insert(label, R"((?:language-|\{\.)?)");
      }
      rule["pattern"] = "(?i)" + pattern;
      expanded.push_back(rule);
      pattern.replace(pattern.find('`'), 1, "~");
      rule["pattern"] = "(?i)" + pattern;
      rule["state"] = name + "Tilde";
      states[name + "Tilde"] = states.at(name);
      states[name + "Tilde"][0]["include"] = "tildeClose";
    }
    expanded.push_back(std::move(rule));
  }
  rules = std::move(expanded);
  compiled->syntax = compiled->engine.compileJson(json.dump());
  return compiled;
}
} // namespace

SyntaxHighlighter BuiltinSyntax(std::string_view language) {
  static std::mutex mutex;
  static std::unordered_map<std::string_view, SyntaxHighlighter> cache;
  const auto profile = std::ranges::find_if(profiles, [&](const auto& p) { return p.language.id == language; });
  if (profile == std::end(profiles)) return {};
  const std::scoped_lock lock(mutex);
  auto& compiled = cache[profile->language.id];
  if (!compiled) compiled = CompileBuiltin(*profile);
  return compiled;
}

std::vector<CodeBlockToken> HighlightCodeBlock(std::string_view language, std::string_view code, bool dark) {
  std::vector<CodeBlockToken> result;
  if (code.empty() || code.size() > 65536 || language.empty() || language.size() > 32) return result;
  std::string key(language);
  for (auto& c : key) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
  static constexpr std::pair<std::string_view, std::string_view> aliases[]{
      {"js", "javascript"}, {"ts", "typescript"}, {"py", "python"}, {"c++", "cpp"}, {"cs", "csharp"},
      {"c#", "csharp"}, {"golang", "go"}, {"kt", "kotlin"}, {"rs", "rust"}, {"sh", "shell"},
      {"bash", "shell"}, {"zsh", "shell"}, {"yml", "yaml"}, {"htm", "html"}, {"t", "tiecode"}};
  for (const auto& [alias, name] : aliases) if (key == alias) key = name;
  if (key == "markdown") return result;
  const auto grammar = BuiltinSyntax(key);
  if (!grammar) return result;
  const auto tokens = grammar->engine.highlightText(key, code, sweetline::ColumnUnit::UTF8_BYTES,
      {.max_line_bytes = 16384, .enable_indent_guides = false, .enable_bracket_pairs = false});
  std::size_t offset = 0;
  for (std::size_t i = 0; i < tokens.lines.size() && offset < code.size(); ++i) {
    for (const auto& token : tokens.tokensOfLine(i)) {
      if (token.style_id <= 0 || token.style_id > static_cast<int>(std::size(style_names)) || !token.length) continue;
      if (const auto color = TokenColor(style_names[token.style_id - 1], dark)) {
        result.push_back({offset + token.start, token.length, *color});
      }
    }
    const auto eol = code.find_first_of("\r\n", offset);
    if (eol == code.npos) break;
    offset = eol + 1;
    if (code[eol] == '\r' && offset < code.size() && code[offset] == '\n') ++offset;
  }
  return result;
}

struct SourceAnalysis::State {
  std::string language;
  SyntaxHighlighter grammar;
  std::shared_ptr<SnapshotLines> lines = std::make_shared<SnapshotLines>();
  std::unique_ptr<sweetline::Analyzer> analyzer;
  sweetline::HighlightResult tokens;
  sweetline::IndentGuideResult guides;
  std::uint64_t generation = 0;
  std::uint64_t revision = 0;

  void Update(const ce::DecorationContext& context, const std::atomic<bool>& cancelled) {
    lines->document = context.document;
    const bool same = analyzer && context.document_generation == generation;
    if (same && revision == context.text_revision) return;
    if (same && revision == context.previous_text_revision && !context.text_changes.empty()) {
      std::vector<sweetline::LineEdit> edits;
      edits.reserve(context.text_changes.size());
      for (const auto& change : context.text_changes) {
        const auto start = static_cast<std::uint32_t>(change.range.start.line);
        edits.push_back({start, static_cast<std::uint32_t>(change.range.end.line), start + CountBreaks(change.new_text)});
      }
      analyzer->applyEdits(edits.data(), edits.size(), {32, 0, 2000, &cancelled});
    } else {
      // A cancelled request may have consumed an intervening edit batch.
      analyzer = grammar->engine.createAnalyzer(grammar->syntax, lines,
          {.max_line_bytes = 16384, .enable_indent_guides = true, .enable_bracket_pairs = false});
    }
    generation = context.document_generation;
    revision = context.text_revision;
  }

  ce::DecorationResult Decorations(const ce::DecorationContext& context) const {
    ce::DecorationResult result;
    auto& spans = result.syntax_spans;
    spans.mode = ce::ApplyMode::ReplaceRange;
    for (std::size_t i = 0; i < tokens.lines.size(); ++i) {
      for (const auto& token : tokens.tokensOfLine(i)) {
        if (!token.length || token.style_id <= 0 || token.style_id > static_cast<int>(std::size(style_names))) continue;
        spans.values[tokens.start_line + i].push_back({token.start, token.length, style_base + token.style_id});
      }
    }
    result.indent_guides.mode = ce::ApplyMode::ReplaceAll;
    result.flow_guides.mode = ce::ApplyMode::ReplaceAll;
    result.separator_guides.mode = ce::ApplyMode::ReplaceAll;
    result.indent_guides.values.reserve(guides.guide_lines.size());
    for (const auto& guide : guides.guide_lines) {
      if (guide.start_line < 0 || guide.end_line < guide.start_line || guide.column < 0) continue;
      const auto start_line = static_cast<std::size_t>(guide.start_line);
      const auto end_line = static_cast<std::size_t>(guide.end_line);
      const auto column = static_cast<std::size_t>(guide.column);
      result.indent_guides.values.push_back({{start_line, column}, {end_line, column}});
      for (const auto& branch : guide.branches) {
        if (branch.line < guide.start_line || branch.line > guide.end_line || branch.column < 0) continue;
        result.flow_guides.values.push_back(
            {{start_line, column}, {static_cast<std::size_t>(branch.line), static_cast<std::size_t>(branch.column > 0 ? branch.column - 1 : 0)}});
      }
    }

    // A blank run between code blocks receives one visual separator.
    const auto line_count = context.document.GetLineCount();
    const auto visible_start = static_cast<std::size_t>(std::max(0, context.visible_line_range.start));
    const auto visible_end = std::min<std::size_t>(
        visible_start + static_cast<std::size_t>(context.visible_line_range.length()), line_count);
    bool has_code_before = visible_start > 0;
    std::size_t line = visible_start;
    while (line < visible_end) {
      if (!context.document.GetLineText(line).empty()) {
        has_code_before = true;
        ++line;
        continue;
      }
      const std::size_t blank_start = line;
      while (line < visible_end && context.document.GetLineText(line).empty()) ++line;
      if (!has_code_before || line >= line_count || context.document.GetLineText(line).empty()) continue;
      const auto separator_line = blank_start + (line - blank_start - 1) / 2;
      result.separator_guides.values.push_back(
          {static_cast<std::int32_t>(separator_line), ce::SeparatorStyle::SINGLE, 8, 0});
    }
    return result;
  }
};

SourceAnalysis::SourceAnalysis(std::string language, SyntaxHighlighter syntax) : state_(std::make_unique<State>()) {
  state_->language = std::move(language);
  state_->grammar = std::move(syntax);
}

SourceAnalysis::~SourceAnalysis() = default;

void SourceAnalysis::Analyze(const ce::DecorationContext& context,
                             const std::function<bool(ce::DecorationResult)>& publish,
                             const std::function<bool()>& cancelled, std::stop_token stop) {
  auto& state = *state_;
  const auto visible = context.visible_line_range;
  if (!context.document.IsValid() || visible.isEmpty() || stop.stop_requested() || cancelled()) return;
  if (!state.grammar) state.grammar = BuiltinSyntax(state.language);
  if (!state.grammar) {
    ce::DecorationResult plain;
    plain.syntax_spans.mode = ce::ApplyMode::ReplaceAll;
    publish(std::move(plain));
    return;
  }
  std::atomic<bool> halted{false};
  std::stop_callback on_stop(stop, [&] { halted.store(true); });
  state.Update(context, halted);
  if (halted || cancelled()) return;
  const auto start = static_cast<std::uint32_t>(visible.start);
  const auto count = static_cast<std::uint32_t>(visible.length());
  sweetline::HighlightQueryOptions options{sweetline::ColumnUnit::UTF16_CODE_UNITS,
                                         sweetline::HighlightMode::APPROXIMATE, {0, 0, 6000, &halted}};
  state.analyzer->queryIndentGuides(start, count, state.guides, {0, 0, 4000, &halted});
  if (halted || cancelled()) return;
  state.analyzer->queryHighlight(start, count, state.tokens, options);
  if (halted || cancelled() || !publish(state.Decorations(context)) || !state.tokens.is_approximate) return;

  // As in CodeEditor Preview, limit convergence work per jump and retain the frontier.
  for (int pass = 0; pass < 16 && !halted && !cancelled(); ++pass) {
    const auto progress = state.analyzer->advanceHighlight(visible.end, {0, 0, 15000, &halted});
    if (progress.status == sweetline::AdvanceStatus::CANCELLED) return;
    if (progress.exact_frontier_line <= static_cast<std::uint32_t>(visible.end)) continue;
    options.mode = sweetline::HighlightMode::EXACT;
    state.analyzer->queryHighlight(start, count, state.tokens, options);
    if (!halted && !cancelled() && !state.tokens.is_approximate) publish(state.Decorations(context));
    break;
  }
}

} // namespace folio
