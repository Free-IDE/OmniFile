#include "client.h"
#include <huxerui/pluginkit/plugin.h>
#include <cctype>
#include <string_view>

namespace language {
namespace hpk = huxerui::pluginkit;
static_assert(std::string_view(EXPECTED_ABI)==hpk::detail::CppAbi);

namespace {
bool IsSingleTypedCharacter(std::string_view text) {
  if (text.size()==1) {
    const auto c=static_cast<unsigned char>(text.front());
    return std::isalnum(c) || std::string_view("_.:>#@\"/<\\").find(c)!=std::string_view::npos;
  }
  if (text.size()<2 || text.size()>4) return false;
  const auto first=static_cast<unsigned char>(text.front());
  const std::size_t expected=first>=0xC2 && first<=0xDF ? 2 :
      first>=0xE0 && first<=0xEF ? 3 : first>=0xF0 && first<=0xF4 ? 4 : 0;
  if (expected!=text.size()) return false;
  for (std::size_t i=1;i<text.size();++i)
    if ((static_cast<unsigned char>(text[i])&0xC0)!=0x80) return false;
  return true;
}
} // namespace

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
    // Installing the extension is the user's opt-in. Start the matching server
    // as soon as this saved document is attached, as editors do for language
    // services. Keep the status item as the explicit stop/restart control.
    ObserveChanges();
    Start();
  }
  void Detach() noexcept override {
    client_.reset();
    session_.reset();
    tools_=nullptr;
  }
  std::string Status() const override { return {}; }
  bool HandleKey(const huxerui::KeyEvent& e) override {
    if (e.type!=huxerui::KeyEventType::Down || !e.modifiers.control || e.key!=huxerui::Key::Space) return false;
    if (!client_ || !client_->Running() || session_->IsComposing()) return false;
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
    ObserveChanges();
    Start();
  }
  void ObserveChanges() {
    tools_->Observe([this](std::uint64_t revision,const std::vector<fp::DocumentEdit>& edits) {
      if (tools_->ByteLength()>limit) {
        client_.reset();
        tools_->Observe({});
        session_->RemoveStatus("activity");
      } else if (edits.empty()) Start();
      else if (client_ && client_->Running()) {
        std::optional<fp::EditorPosition> automatic;
        if (edits.size()==1 && IsSingleTypedCharacter(edits.front().text) && !session_->IsComposing()) {
          // UTF-16 position after this one scalar. The host checks the actual
          // caret again on delivery, outside the input callback.
          automatic=edits.front().range.start;
          automatic->column+=edits.front().text.size()==4 ? 2 : 1;
        }
        client_->Change(revision,edits,automatic);
      }
    });
  }
  void Start() {
    if (!session_ || !tools_ || !session_->Alive() || tools_->ByteLength()>limit) return;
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
