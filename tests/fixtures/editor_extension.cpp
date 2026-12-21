#include "fixture_ui_resources.h"
#include <freeide_command.h>
#include <freeide_theme.h>
#include <freeide_i18n.h>
#include <freeide_editor.h>
#include <freeide_editor_provider.h>
#include <freeide_project.h>
#include <freeide_settings_page.h>
#include <freeide_settings_ui.h>
#include <freeide_side_panel.h>
#include <huxerui/huxerui.h>
#include <huxerui/pluginkit/plugin.h>

#include <fstream>

namespace {
using namespace huxerui;
namespace fp = freeide::plugins;
namespace hpk = huxerui::pluginkit;

void Record(const hpk::PluginContext& context, const char* event) {
  (void)context.DataDirectory().CreateDirectories();
  std::ofstream(context.DataDirectory().Child("events.log").Path(), std::ios::app) << event << '\n';
}
void Activate(const hpk::PluginContext& context) { Record(context, "activate"); }
void Deactivate(const hpk::PluginContext& context) { Record(context, "deactivate"); }

class ModalEditor final : public fp::EditorExtension {
public:
  explicit ModalEditor(const hpk::PluginContext& context) : context_(context) { Record(context_, "editor-create"); }
  ~ModalEditor() override { Record(context_, "editor-destroy"); }
  void Attach(std::shared_ptr<fp::EditorSession> session) override {
    session_ = std::move(session);
    insert_ = false;
    session_->SetTextInputEnabled(false);
    PublishMode();
    // A valid encoded one-pixel image exercises an icon-only publication.
    static constexpr unsigned char png[] = {
      137,80,78,71,13,10,26,10,0,0,0,13,73,72,68,82,0,0,0,1,0,0,0,1,
      8,6,0,0,0,31,21,196,137,0,0,0,11,73,68,65,84,120,156,99,96,0,
      2,0,0,5,0,1,122,94,171,63,0,0,0,0,73,69,78,68,174,66,96,130
    };
    fp::StatusItem icon;
    icon.id = "icon";
    icon.tooltip = "Fixture icon action";
    icon.icon = ImageAsset::CopyEncoded(std::as_bytes(std::span(png)));
    icon.side = fp::StatusBarSide::Right;
    icon.activate = [this] { Record(context_, "status-icon-activate"); };
    if (!session_->PublishStatus(std::move(icon))) Record(context_, "status-publish-failed");
    Record(context_, "attach");
  }
  bool HandleKey(const KeyEvent& event) override {
    Record(context_, "key");
    if (event.type != KeyEventType::Down || !session_ || !session_->Alive()) return false;
    if (event.key == Key::Escape) {
      session_->CancelComposition();
      session_->SetTextInputEnabled(false);
      insert_ = false;
      PublishMode();
      return true;
    }
    if (insert_) return false;
    if (event.key == Key::I) {
      insert_ = true;
      session_->SetTextInputEnabled(true);
      PublishMode();
      return true;
    }
    if (event.key == Key::H) {
      auto cursor = session_->Cursor();
      if (cursor.column) --cursor.column;
      session_->Move(cursor);
      return true;
    }
    return !event.text.empty() || (event.key >= Key::A && event.key <= Key::Z);
  }
  std::string Status() const override { return insert_ ? "FIXTURE INSERT" : "FIXTURE NORMAL"; }
  void Detach() noexcept override {
    if (session_) {
      const bool inert = !session_->Alive() && session_->Text().empty() && !session_->Move({0, 0}) &&
          !session_->Replace({{0, 0}, {0, 0}}, "late") && !session_->SetTextInputEnabled(false) &&
          !session_->SetCaretShape(fp::EditorCaretShape::Underline) &&
          !session_->PublishStatus(fp::StatusItem{.id = "late", .text = "late"}) &&
          !session_->RemoveStatus("mode");
      Record(context_, inert ? "detach-inert" : "detach-live-session");
    }
    session_.reset();
  }
private:
  void PublishMode() {
    if (!session_->SetCaretShape(insert_ ? fp::EditorCaretShape::Underline : fp::EditorCaretShape::Block)) {
      Record(context_, "caret-set-failed");
    }

    fp::StatusItem item;
    item.id = "mode";
    item.text = Status();
    item.tooltip = "Fixture editor mode";
    item.priority = 20;
    item.activate = [this] {
      Record(context_, "status-mode-activate");
      insert_ = !insert_;
      session_->SetTextInputEnabled(insert_);
      PublishMode();
    };
    if (!session_->PublishStatus(std::move(item))) Record(context_, "status-publish-failed");
  }
  const hpk::PluginContext& context_;
  std::shared_ptr<fp::EditorSession> session_;
  bool insert_ = false;
};

class Preferences final : public fp::SettingsPage {
public:
  explicit Preferences(const hpk::PluginContext& context) : context_(context) { Record(context_, "settings-create"); }
  ~Preferences() override { Record(context_, "settings-destroy"); }
  View Content() override {
    Record(context_, "settings-content");
    const auto value = value_;
    const auto applied = applied_;
    return Scope([this, value, applied] {
      namespace ui = fp::settings;
      Views controls;
      controls.Add(ui::TextInput("fixture-settings-field", "Type preference", "", value));
      controls.Add(ui::SettingRow(Text(applied.Get(), TextRole::Label),
          ui::ApplyText("Apply preference", value,
              [](const std::string& text) { return !text.empty() && text.size() <= 32; },
              [applied](std::string text) { applied = std::move(text); }).Key("fixture-apply")));
      auto config = context_.Resources().Configuration();
      config.locale = UseEnvironment<Locale>();
      const auto title = context_.Resources().GetString(fixture_ui::strings::heading, config);
      return ui::Section(title, UseTheme(), std::move(controls));
    });
  }
private:
  const hpk::PluginContext& context_;
  State<TextEditingValue> value_{TextEditingValue{}};
  State<std::string> applied_{std::string{"No applied preference"}};
};

class BottomPanel final : public fp::SidePanel {
public:
  explicit BottomPanel(const hpk::PluginContext& context) : context_(context) { Record(context_, "bottom-create"); }
  ~BottomPanel() override { Record(context_, "bottom-destroy"); }
  View Content() override {
    Record(context_, "bottom-content");
    return Scope([] {
      const auto project = UseEnvironment<fp::ProjectContext>();
      const auto file = UseEnvironment<fp::PanelFileContext>();
      const auto label = file.relative_path.empty() ? "Native bottom panel" : project.name + ":" + file.relative_path;
      return Text(label).Key("fixture-bottom-body");
    });
  }
private:
  const hpk::PluginContext& context_;
};

class Preview final : public fp::EditorProvider {
public:
  explicit Preview(const hpk::PluginContext& context) : context_(context) { Record(context_, "preview-create"); }
  ~Preview() override { Record(context_, "preview-destroy"); }
  View Content() override {
    return Scope([] {
      const auto& preview = UseEnvironment<fp::EditorPreview>();
      const auto notifications = UseEnvironment<fp::PanelNotifications>();
      return Text(preview.text ? preview.filename + ":" + *preview.text : "Detached")
          .OnClick([notifications] {
            if (notifications.show) (*notifications.show)(fp::PanelNotifications::Tone::Error, "Fixture preview error");
          }).Key("fixture-preview");
    });
  }
private:
  const hpk::PluginContext& context_;
};

class TestCommand final : public fp::CommandProvider {
public:
  explicit TestCommand(const hpk::PluginContext& context) : context_(context) { Record(context_, "command-create"); }
  ~TestCommand() override { Record(context_, "command-destroy"); }
  fp::CommandResult Execute(const fp::CommandRequest& request) override {
    if (request.window_id.empty()) return {fp::CommandOutcome::Failed, {}};
    const auto event = "invoke:" + request.id + ":" + request.project.name + ":" + request.relative_path;
    Record(context_, event.c_str());
    return {fp::CommandOutcome::Completed, "Command completed"};
  }
private:
  const hpk::PluginContext& context_;
};

constexpr auto CommandFactory = hpk::BindExtension<fp::CommandProvider, TestCommand>(fp::Commands);
constexpr auto PreviewFactory = hpk::BindExtension<fp::EditorProvider, Preview>(fp::EditorProviders);
constexpr auto BottomFactory = hpk::BindExtension<fp::SidePanel, BottomPanel>(fp::SidePanels);
constexpr auto EditorFactory = hpk::BindExtension<fp::EditorExtension, ModalEditor>(fp::EditorExtensions);
constexpr auto SettingsFactory = hpk::BindExtension<fp::SettingsPage, Preferences>(fp::SettingsPages);
} // namespace

// Each declaration needs its own factory entry, even with a shared implementation.
HPK_EXPORT_PLUGIN(Activate, Deactivate, EditorFactory, SettingsFactory, BottomFactory, PreviewFactory,
                  CommandFactory, CommandFactory, fp::ColorThemeFactory, fp::TranslationBundleFactory)
