#include "profile.h"
#include <huxerui/pluginkit/plugin.h>
#include <string_view>

namespace language {
namespace hpk = huxerui::pluginkit;
static_assert(std::string_view(EXPECTED_ABI)==hpk::detail::CppAbi);

class Extension final : public fp::EditorExtension {
 public:
  explicit Extension(const hpk::PluginContext& context)
      : defaults_(fs::u8path(context.BundleDirectory().Path())/"plugin.json"),
        custom_(fs::u8path(context.DataDirectory().Path())/"languages") {}
  void Attach(std::shared_ptr<fp::EditorSession> session) override {
    const auto* tools = dynamic_cast<fp::EditorTools*>(session.get());
    auto* service = dynamic_cast<fp::EditorLanguageServer*>(session.get());
    if (!tools || session->ReadOnly()) return;
    const auto path = fs::u8path(tools->Path());
    const auto profile = Match(defaults_, custom_, path);
    if (!profile) return;
    if (!service || !service->StartLanguageServer(Options(*profile, path))) {
      session->PublishStatus({.id="activity", .text="LSP", .tooltip="Requires an OmniFile host with CodeEditor LSP",
                              .side=fp::StatusBarSide::Right});
    }
  }
  void Detach() noexcept override {}
  std::string Status() const override { return {}; }
  bool HandleKey(const huxerui::KeyEvent&) override { return false; }
 private:
  fs::path defaults_, custom_;
};
constexpr auto factory=hpk::BindExtension<fp::EditorExtension,Extension>(fp::EditorExtensions);
} // namespace language
HPK_EXPORT_PLUGIN(nullptr,nullptr,language::factory)
