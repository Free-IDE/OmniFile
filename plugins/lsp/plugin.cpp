#include "client.h"
#include <huxerui/pluginkit/plugin.h>

namespace language {
namespace hpk = huxerui::pluginkit;
static_assert(std::string_view(EXPECTED_ABI)==hpk::detail::CppAbi);

class Extension final : public fp::EditorExtension {
 public:
  explicit Extension(const hpk::PluginContext& context)
      : defaults_(fs::u8path(context.BundleDirectory().Path())/"plugin.json"),
        custom_(fs::u8path(context.DataDirectory().Path())/"languages") {}
  void Attach(std::shared_ptr<fp::EditorSession> session) override {
    tools_=dynamic_cast<fp::EditorTools*>(session.get());
    if (!tools_ || session->ReadOnly()) return;
    auto profile=Match(defaults_,custom_,fs::u8path(tools_->Path()),tools_->ByteLength());
    if (!profile) return;
    profile_=std::move(*profile);
    session_=std::move(session);
    Idle();
  }
  void Detach() noexcept override {
    client_.reset();
    session_.reset();
    tools_=nullptr;
  }
  std::string Status() const override { return {}; }
  bool HandleKey(const huxerui::KeyEvent& e) override {
    if (!client_ || !client_->Running() || session_->IsComposing() ||
        e.type!=huxerui::KeyEventType::Down || !e.modifiers.control || e.key!=huxerui::Key::Space) return false;
    client_->Complete(session_->Cursor());
    return true;
  }
 private:
  void Idle() {
    session_->PublishStatus({.id="activity",.text="Start "+profile_.server,
        .tooltip="Enable language tools for this file",.side=fp::StatusBarSide::Right,.activate=[this]{Toggle();}});
  }
  void Toggle() {
    if (client_ && client_->Running()) {
      client_.reset();
      tools_->Observe({});
      tools_->Deliver({.revision=tools_->Revision(),.issues=std::vector<fp::Issue>{}});
      Idle();
      return;
    }
    if (tools_->ByteLength()>limit) { session_->RemoveStatus("activity"); return; }
    Start();
    tools_->Observe([this](std::uint64_t revision,const std::vector<fp::DocumentEdit>& edits) {
      if (tools_->ByteLength()>limit) {
        client_.reset();
        tools_->Observe({});
        session_->RemoveStatus("activity");
      } else if (edits.empty()) Start();
      else if (client_ && client_->Running()) client_->Change(revision,edits);
    });
  }
  void Start() {
    client_.reset();
    session_->PublishStatus({.id="activity",.text=profile_.server+" …",
        .tooltip="Click to stop",.side=fp::StatusBarSide::Right,.activate=[this]{Toggle();}});
    client_=std::make_unique<Client>(profile_,fs::u8path(tools_->Path()),tools_->Revision(),
        session_->Text(),[tools=tools_](fp::EditorResult result){ tools->Deliver(std::move(result)); });
  }
  fs::path defaults_,custom_;
  Profile profile_;
  fp::EditorTools* tools_=nullptr;
  std::shared_ptr<fp::EditorSession> session_;
  std::unique_ptr<Client> client_;
};
constexpr auto factory=hpk::BindExtension<fp::EditorExtension,Extension>(fp::EditorExtensions);
} // namespace language
HPK_EXPORT_PLUGIN(nullptr,nullptr,language::factory)
