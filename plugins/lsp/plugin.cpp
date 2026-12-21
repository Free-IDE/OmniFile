#include "profile.h"
#ifdef FREEIDE_LSP_BUILTIN
#include "builtin.h"
#else
#include <huxerui/pluginkit/plugin.h>
#endif
#include <huxerui/file.h>
#include <string_view>

namespace language {
#ifndef FREEIDE_LSP_BUILTIN
namespace hpk = huxerui::pluginkit;
static_assert(std::string_view(EXPECTED_ABI)==hpk::detail::CppAbi);
#endif

#ifdef FREEIDE_LSP_BUILTIN
using ExtensionBase = BuiltinEditor;
#else
using ExtensionBase = fp::EditorExtension;
#endif
class Extension final : public ExtensionBase {
 public:
#ifndef FREEIDE_LSP_BUILTIN
  explicit Extension(const hpk::PluginContext& context)
      : defaults_(fs::u8path(context.BundleDirectory().Path())/"plugin.json"),
        custom_(fs::u8path(context.DataDirectory().Path())/"languages") {}
#else
  Extension(std::string config, Launch launch, ce::EditorController editor, EditorUi ui, Binding binding)
      : BuiltinEditor(std::move(editor), std::move(ui), std::move(binding)), config_(fs::u8path(config)), launch_(std::move(launch)) {
    EnsureConfiguration(config_);
  }
#endif
  void Attach(std::shared_ptr<fp::EditorSession> session) override {
    const auto* tools = dynamic_cast<fp::EditorTools*>(session.get());
    service_ = dynamic_cast<fp::EditorLanguageServer*>(session.get());
    session_ = std::move(session);
    if (!tools || session_->ReadOnly()) return;
    const auto path = fs::u8path(tools->Path());
#ifdef FREEIDE_LSP_BUILTIN
    std::string config_error;
    const auto profile = MatchConfiguration(config_, path, &config_error);
    if (!config_error.empty()) {
      session_->PublishStatus({.id="activity", .text="LSP", .tooltip="LSP configuration error: " + config_error,
                               .side=fp::StatusBarSide::Right});
      return;
    }
#else
    current_uri_ = huxerui::File(tools->Path()).ToUri().ToString();
    const auto profile = Match(defaults_, custom_, path);
#endif
    if (!profile) return;
#ifdef FREEIDE_LSP_BUILTIN
    if (launch_(Options(*profile, path), profile->id)) {
      Enable(tools->Path());
    } else {
#else
    if (!service_ || !service_->StartLanguageServer(Options(*profile, path))) {
#endif
      session_->PublishStatus({.id="activity", .text="LSP", .tooltip="Requires an OmniFile host with CodeEditor LSP",
                              .side=fp::StatusBarSide::Right});
    }
  }
  void Detach() noexcept override {
#ifdef FREEIDE_LSP_BUILTIN
    Disable();
#endif
    session_.reset();
    service_ = nullptr;
  }
  std::string Status() const override { return {}; }
#ifndef FREEIDE_LSP_BUILTIN
  bool HandleKey(const huxerui::KeyEvent& event) override {
    if (!session_ || !service_ || event.type != huxerui::KeyEventType::Down) return false;
    const auto modifiers = event.modifiers;
    const auto position = session_->Cursor();
    if (modifiers == huxerui::KeyModifiers{} && event.key == huxerui::Key::F12) {
      const auto current_uri = current_uri_;
      return service_->RequestDefinition(position, [session = session_, current_uri](std::vector<fp::LanguageServerLocation> locations) {
        if (!session->Alive()) return;
        for (const auto& location : locations) {
          if (location.path != current_uri) continue;
          session->Move(location.range.start);
          session->Select(location.range);
          return;
        }
      });
    }
    if (modifiers == huxerui::KeyModifiers{.shift = true} && event.key == huxerui::Key::F12) {
      const auto current_uri = current_uri_;
      return service_->RequestReferences(position, [session = session_, current_uri](std::vector<fp::LanguageServerLocation> locations) {
        if (!session->Alive()) return;
        for (const auto& location : locations) {
          if (location.path != current_uri) continue;
          session->Move(location.range.start);
          session->Select(location.range);
          session->SetStatusTooltip("activity", "Reference located");
          return;
        }
        session->SetStatusTooltip("activity", "No references in this file");
      });
    }
    return false;
  }
  void HandleHover(std::optional<fp::EditorPosition> position) override {
    if (!service_ || !session_ || !session_->Alive()) return;
    if (!position) {
      service_->RequestHover(std::nullopt, {});
      return;
    }
    service_->RequestHover(position, [session = session_](std::string text) {
      if (!session->Alive() || text.empty()) return;
      session->SetStatusTooltip("activity", std::move(text));
    });
  }
#endif
 private:
#ifdef FREEIDE_LSP_BUILTIN
  fs::path config_;
  Launch launch_;
#else
  fs::path defaults_, custom_;
  std::string current_uri_;
#endif
  std::shared_ptr<fp::EditorSession> session_;
  fp::EditorLanguageServer* service_ = nullptr;
};
#ifdef FREEIDE_LSP_BUILTIN
std::shared_ptr<BuiltinEditor> CreateBuiltinExtension(std::string config_path, Launch launch,
    ce::EditorController editor, EditorUi ui, BuiltinEditor::Binding binding) {
  return std::make_shared<Extension>(std::move(config_path), std::move(launch), std::move(editor),
                                     std::move(ui), std::move(binding));
}
bool EnsureBuiltinConfiguration(std::string config_path) {
  return EnsureConfiguration(fs::u8path(config_path));
}
#else
constexpr auto factory=hpk::BindExtension<fp::EditorExtension,Extension>(fp::EditorExtensions);
#endif
} // namespace language
#ifndef FREEIDE_LSP_BUILTIN
HPK_EXPORT_PLUGIN(nullptr,nullptr,language::factory)
#endif
