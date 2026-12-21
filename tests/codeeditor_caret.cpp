#include <huxerui/codeeditor.h>
#include <huxerui/testing/ui_test.h>

#include <chrono>
#include <cmath>
#include <iostream>
#include <optional>
#include <regex>
#include <stdexcept>

namespace {
using namespace huxerui;
using namespace huxerui::testing;
using namespace std::chrono_literals;
namespace ce = huxerui::codeeditor;

void Check(bool condition, const char* message) {
  if (!condition) throw std::runtime_error(message);
}

bool Near(float a, float b) { return std::abs(a - b) < 0.01F; }

struct CaretPaint {
  Rect bounds;
  float alpha;
};

std::optional<CaretPaint> ReadCaret(const UiTest& ui) {
  // Identify the actual DrawRect by the fixture's unique magenta caret color.
  // UiSnapshot exports render intent, rather than the platform's rasterized pixels.
  static const std::regex pattern(
      R"(\n +rect \{\n +bounds \{\n +x=([^\n]+)\n +y=([^\n]+)\n +width=([^\n]+)\n +height=([^\n]+)\n +\}\n)"
      R"( +brush \{\n +kind="solid"\n +color \{\n +red=1\.000000\n +green=0\.000000\n +blue=1\.000000\n +alpha=([^\n]+))");
  const auto scene = ui.CaptureSnapshot().ToString();
  std::smatch match;
  if (!std::regex_search(scene, match, pattern)) return std::nullopt;
  return CaretPaint{{std::stof(match[1]), std::stof(match[2]), std::stof(match[3]), std::stof(match[4])},
                    std::stof(match[5])};
}

CaretPaint VisibleCaret(const UiTest& ui) {
  const auto caret = ReadCaret(ui);
  Check(caret.has_value(), "Expected a painted caret rectangle");
  return *caret;
}

ce::EditorTheme CaretTheme() {
  auto theme = ce::EditorTheme::Light();
  theme.cursor_color = Color::Rgb(255, 0, 255);
  return theme;
}

void CheckSavedChanges() {
  static const ce::EditorController editor;
  const Application app([] {
    return ce::CodeEditor(editor, {.document = "one\nsame\ntwo"});
  }, {.show_debug_overlay = false});
  UiTest ui(app, {.viewport = {400, 240}});
  ui.Pump();
  Check(editor.SetDiffOriginal("1\nsame\n2"), "Cannot compare against the saved contents");
  const auto changes = editor.GetDiffResult();
  Check(changes && changes->hunks.size() == 2, "Expected two separate changes");
  Check(editor.GoToDiffHunk(0) && editor.GoToNextDiffHunk() && editor.GetCursorPosition()->line == 2,
        "Cannot navigate to the following change");
  Check(editor.GoToPreviousDiffHunk() && editor.GetCursorPosition()->line == 0,
        "Cannot return to the previous change");
  Check(editor.SetDiffOriginal("one\nsame\ntwo"), "Cannot refresh the saved contents");
  const auto saved = editor.GetDiffResult();
  Check(saved && saved->hunks.empty(), "Saving should clear all changes");
  Check(editor.SetDiffOriginal(std::nullopt) && !editor.GetDiffResult(), "Cannot hide the comparison");
}

void CheckSymbolPress() {
  static const ce::EditorController editor;
  static std::optional<ce::TextPosition> pressed;
  const Application app([] {
    return ce::CodeEditor(editor, {.document = "call();\nvoid call() {}"})
        .On<ce::EditorEvents::PointerPressed>([](const PointerEvent& event) {
          if (event.changed_button != PointerButton::Primary || !event.modifiers.control) return false;
          pressed = editor.GetTextPositionAt(event.position);
          return true;
        }).With(Padding(20.0F));
  }, {.show_debug_overlay = false});
  UiTest ui(app, {.viewport = {400, 240}});
  ui.Pump();
  const auto location = editor.GetPositionRect({1, 6});
  Check(location.has_value(), "Cannot find the symbol on the second line");
  const Point point{20.0F + location->x, 20.0F + location->y + location->height / 2};
  for (const auto phase : {PointerEventType::Down, PointerEventType::Up}) {
    ui.SendPointer({.type = phase, .pointer_id = 7, .position = point, .device_kind = PointerDeviceKind::Mouse,
                    .changed_button = PointerButton::Primary,
                    .pressed_buttons = phase == PointerEventType::Down ? PointerButton::Primary : PointerButton::None,
                    .modifiers = {.control = true}});
  }
  ui.Pump();
  Check(pressed == ce::TextPosition{1, 6}, "Ctrl+click must report an editor-local position");
  Check(editor.GetCursorPosition() == ce::TextPosition{0, 0}, "A consumed press must skip normal selection");
  ui.TapAt(point, {.device_kind = PointerDeviceKind::Mouse});
  ui.Pump();
  Check(editor.GetCursorPosition() == pressed, "Plain click must still place the caret");
}

void CheckCaretShapes() {
  static const ce::EditorController editor;
  const auto theme = CaretTheme();
  const Application app([] {
    return ce::CodeEditor(editor, {.document = "a\tX\xCC\x81z\n", .theme = CaretTheme()});
  }, {.show_debug_overlay = false});
  UiTest ui(app, {.viewport = {400, 240}});
  Check(!ReadCaret(ui), "An unfocused editor does not paint the caret");
  ui.TapAt({200, 10}, {.device_kind = PointerDeviceKind::Mouse});
  const auto handle = editor.GetSettings();
  Check(handle.has_value(), "The editor must be mounted");
  const auto original_settings = handle->Get();
  Check(original_settings && original_settings->caret_shape == ce::CaretShape::Bar,
        "The CodeEditor default must remain Bar");

  const auto place = [&](std::size_t line, std::size_t column) {
    Check(editor.SetCursorPosition({line, column}), "Cannot place the cursor");
    ui.Pump();
  };
  const auto shape = [&](ce::CaretShape value) {
    auto settings = *original_settings;
    settings.caret_shape = value;
    Check(handle->Apply(settings), "Cannot switch the mounted editor's caret shape");
    ui.Pump();
  };

  place(0, 1);
  const auto geometry = editor.GetCursorRect();
  const auto tab_end = editor.GetPositionRect({0, 2});
  Check(geometry && tab_end, "Cannot read the tab's geometry");
  const auto bar = VisibleCaret(ui);
  Check(Near(bar.bounds.width, theme.caret_width) && Near(bar.bounds.height, geometry->height),
        "Bar must keep its themed width and full height");

  shape(ce::CaretShape::Block);
  const auto block = VisibleCaret(ui);
  Check(Near(block.bounds.x, bar.bounds.x) && Near(block.bounds.width, tab_end->x - bar.bounds.x) &&
            Near(block.bounds.height, bar.bounds.height), "Block must cover the rendered tab cell");
  Check(block.alpha > 0.0F && block.alpha < bar.alpha, "Block must remain translucent over text");
  Check(editor.GetCursorRect() == geometry, "Block must not change the input cursor geometry");

  shape(ce::CaretShape::Underline);
  const auto underline = VisibleCaret(ui);
  Check(Near(underline.bounds.x, block.bounds.x) && Near(underline.bounds.width, block.bounds.width) &&
            Near(underline.bounds.y + underline.bounds.height, block.bounds.y + block.bounds.height) &&
            Near(underline.bounds.height, theme.caret_width), "Underline must sit along the bottom of the cell");
  Check(editor.GetCursorRect() == geometry, "Underline must not change the input cursor geometry");

  place(0, 2);
  const auto grapheme = VisibleCaret(ui).bounds;
  const auto grapheme_end = editor.GetPositionRect({0, 4});
  Check(grapheme_end && Near(grapheme.x, tab_end->x) && Near(grapheme.width, grapheme_end->x - grapheme.x),
        "Underline must span the combining grapheme without including the following character");

  place(1, 0);
  const auto eol = VisibleCaret(ui).bounds;
  Check(eol.width > theme.caret_width && eol.width < block.bounds.width,
        "Underline must occupy a regular fallback cell at an empty end of line");
  ui.Pump(500ms);
  Check(!ReadCaret(ui), "The caret must disappear during the off phase of its blink");
  ui.Pump(500ms);
  Check(ReadCaret(ui).has_value(), "The caret must reappear during the on phase of its blink");
}
}  // namespace

int main() {
  try {
    CheckCaretShapes();
    CheckSavedChanges();
    CheckSymbolPress();
    return 0;
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
