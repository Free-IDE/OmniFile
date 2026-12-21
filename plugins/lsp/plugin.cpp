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

class Extension final : public fp::EditorExtension {
 public:
#ifndef FREEIDE_LSP_BUILTIN
  explicit Extension(const hpk::PluginContext& context)
      : defaults_(fs::u8path(context.BundleDirectory().Path())/"plugin.json"),
        custom_(fs::u8path(context.DataDirectory().Path())/"languages") {}
#else
  Extension() = default;
#endif
  void Attach(std::shared_ptr<fp::EditorSession> session) override {
    const auto* tools = dynamic_cast<fp::EditorTools*>(session.get());
    service_ = dynamic_cast<fp::EditorLanguageServer*>(session.get());
    session_ = std::move(session);
    if (!tools || session_->ReadOnly()) return;
    const auto path = fs::u8path(tools->Path());
    current_uri_ = huxerui::File(tools->Path()).ToUri().ToString();
    const auto profile = Match(defaults_, custom_, path,
#ifdef FREEIDE_LSP_BUILTIN
        true
#else
        false
#endif
    );
    if (!profile) return;
    if (!service_ || !service_->StartLanguageServer(Options(*profile, path))) {
      session_->PublishStatus({.id="activity", .text="LSP", .tooltip="Requires an OmniFile host with CodeEditor LSP",
                              .side=fp::StatusBarSide::Right});
    }
  }
  void Detach() noexcept override { session_.reset(); service_ = nullptr; }
  std::string Status() const override { return {}; }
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
 private:
  fs::path defaults_, custom_;
  std::string current_uri_;
  std::shared_ptr<fp::EditorSession> session_;
  fp::EditorLanguageServer* service_ = nullptr;
};
#ifdef FREEIDE_LSP_BUILTIN
std::shared_ptr<fp::EditorExtension> CreateBuiltinExtension() {
  return std::make_shared<Extension>();
}
#else
constexpr auto factory=hpk::BindExtension<fp::EditorExtension,Extension>(fp::EditorExtensions);
} // namespace language
HPK_EXPORT_PLUGIN(nullptr,nullptr,language::factory)
#endif
} // namespace language
