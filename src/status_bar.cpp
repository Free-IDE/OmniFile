#include "status_bar.h"
#include "labels.h"
#include "settings.h"
#include <algorithm>
#include <array>
#include <chrono>

namespace folio {
namespace {
using namespace huxerui;
void Place(const std::shared_ptr<SettingsStore>& store, const std::string& id, const std::string& side) {
  auto value = store->Get();
  if (side.empty()) value.status_bar.positions.erase(id);
  else value.status_bar.positions[id] = side;
  store->Set(std::move(value));
}
std::vector<MenuEntry> ItemOptions(const StatusBarEntry& item, const std::shared_ptr<SettingsStore>& settings) {
  return {
    MenuItem("Move to left", [=] { Place(settings, item.id, "left"); }),
    MenuItem("Move to right", [=] { Place(settings, item.id, "right"); }),
    MenuItem("Hide", [=] { Place(settings, item.id, "hidden"); }),
    MenuItem("Restore default position", [=] { Place(settings, item.id, ""); }),
  };
}
std::vector<MenuEntry> ItemActions(const StatusBarEntry& item) {
  std::vector<MenuEntry> entries;
  for (const auto& action : item.actions) {
    auto entry = MenuItem(action.text, [activate = action.activate, enabled = item.enabled && action.enabled] {
      if (enabled && activate) activate();
    }).Enabled(item.enabled && action.enabled);
    if (action.checked) entry = std::move(entry).Checked(*action.checked);
    entries.emplace_back(std::move(entry));
  }
  return entries;
}
// Only this small leaf subscribes to frame changes. Unmounting it cancels the timer.
[[huxerui::composable]]
View ServiceSpinner() {
  static constexpr std::array frames{"⠋", "⠙", "⠹", "⠸", "⠼", "⠴", "⠦", "⠧", "⠇", "⠏"};
  const auto frame = UseState(std::size_t{0});
  const auto tasks = UseTaskScope();
  Lifecycle([=] {
    auto task = tasks.Launch([frame]() -> Task<void> {
      while (true) {
        co_await Delay(std::chrono::milliseconds(90));
        frame = (frame.Get() + 1) % frames.size();
      }
    });
    return [task] { task.Cancel(); };
  });
  return Text(frames[frame.Get()]).With(FontSize(13.0F), Foreground(UseTheme().colors.primary),
      Frame{.width=11.0F}, Semantics{.hidden=true}).Key("service-spinner");
}

const char* ServiceLabel(StatusService::Phase phase, bool zh) {
  using Phase = StatusService::Phase;
  switch (phase) {
    case Phase::Loading: return zh ? "加载中" : "Loading";
    case Phase::Running: return zh ? "运行中" : "Running";
    case Phase::Failed: return zh ? "服务异常" : "Failed";
    case Phase::Stopped: return zh ? "已停止" : "Stopped";
  }
  return "";
}

[[huxerui::composable]]
View ServicePanel(StatusBarEntry item) {
  const auto& theme = UseTheme();
  const auto& colors = theme.colors;
  const bool zh = UseEnvironment<Locale>().LanguageTag().starts_with("zh");
  const auto& service = item.service->Get();
  using Phase = StatusService::Phase;
  const bool loading = service.phase == Phase::Loading;
  const bool running = service.phase == Phase::Running;
  const bool failed = service.phase == Phase::Failed;
  const bool active = running || loading;
  const auto label = ServiceLabel(service.phase,zh);
  const auto action = active ? (zh ? "停止" : "Stop") : failed ? (zh ? "重试" : "Retry") : (zh ? "启动" : "Start");
  const auto dot = loading ? Color::Rgb(225, 157, 35) :
      running ? Color::Rgb(32, 172, 99) : Color::Rgb(222, 72, 72);
  auto style = ButtonStyle::Default();
  style.padding = EdgeInsets::Symmetric(10.0F, 5.0F);
  style.background = colors.surface_container_high;
  style.label_style.foreground = colors.primary;
  return Column{
    Text(zh ? "语言服务器" : "Language servers", TextRole::Label)
        .With(FontSize(12.0F), Foreground(colors.on_surface_variant)),
    Divider(),
    Row{
      Text(service.name, TextRole::Label).LineLimit(1).Overflow(TextOverflow::Ellipsis)
          .With(FontSize(14.0F), Foreground(colors.on_surface), Frame{.max_width=112.0F}),
      Row{}.With(Frame{.width=8.0F,.height=8.0F}, Background(dot), CornerRadius(4.0F),
          Semantics{.hidden=true}).Key(loading ? "service-loading" : running ? "service-running" :
              failed ? "service-failed" : "service-stopped"),
      Text(label).With(FontSize(12.0F), Foreground(colors.on_surface_variant)),
      Spacer().With(Grow()),
      ProvideEnvironment(style, Button(action).OnClick([activate=item.activate] {
        if (activate) activate();
      }).Key("service-toggle")),
    }.With(Spacing(7.0F), CrossAlign(CrossAxisAlignment::Center)),
    service.detail.empty() ? View{} : View(Text(service.detail).LineLimit(3).Overflow(TextOverflow::Ellipsis)
        .With(FontSize(12.0F), Foreground(failed ? colors.error : colors.on_surface_variant), Tooltip(service.detail))
        .Key("service-detail")),
  }.With(Frame{.width=296.0F}, Padding(14.0F), Spacing(10.0F), CrossAlign(CrossAxisAlignment::Stretch),
      Background(colors.surface), CornerRadius(theme.shapes.medium), Border{colors.outline, 0.5F},
      Shadow{.color=Color::Rgb(0,0,0,0.16F),.offset={0,2},.blur_radius=10.0F}).Key("service-panel");
}

void ShowService(const PopupHandle& popup, const ViewHandle& anchor, const StatusBarEntry& item) {
  popup.Show(anchor, [item] { return ServicePanel(item); },
      {.placement={AnchorSide::Above, item.right ? AnchorAlignment::End : AnchorAlignment::Start}, .gap=6.0F});
}

[[huxerui::composable]]
View StatusItemView(StatusBarEntry item, std::shared_ptr<SettingsStore> settings) {
  const auto menu = UseMenu();
  const auto popup = UsePopup();
  const auto anchor = UseViewHandle();
  const auto& theme = UseTheme();
  Views content;
  Semantics semantics{.role=SemanticRole::Button,.label=item.text,.identifier="status-"+item.id};
  if (item.service) {
    const auto& service = item.service->Get();
    const bool zh = UseEnvironment<Locale>().LanguageTag().starts_with("zh");
    semantics.value = service.name + " · " + ServiceLabel(service.phase,zh);
    semantics.hint = service.detail.empty() ? item.tooltip : service.detail;
    if (service.phase == StatusService::Phase::Loading) content.Add(ServiceSpinner());
  }
  if (item.icon) content.Add(Image(*item.icon).With(Frame{.width=13.0F,.height=13.0F}));
  content.Add(Text(item.text, TextRole::Label).LineLimit(1).Overflow(TextOverflow::Ellipsis)
      .With(FontSize(11.0F), Foreground(item.enabled ? theme.colors.on_surface : theme.colors.on_surface_variant)));
  return Row{std::move(content)}.With(Spacing(4.0F), Padding(EdgeInsets::Symmetric(7.0F, 3.0F)),
      CrossAlign(CrossAxisAlignment::Center), anchor, Focusable{}, theme.interactions.indication,
      std::move(semantics),
      Tooltip(item.tooltip.empty() ? item.text : item.tooltip),
      PointerCursor(item.enabled ? PointerCursorKind::Hand : PointerCursorKind::Default))
    .OnClick([=] {
      if (!item.enabled) return;
      if (item.service) ShowService(popup, anchor, item);
      else if (!item.actions.empty()) menu.Show(anchor, ItemActions(item));
      else if (item.enabled && item.activate) item.activate();
      else menu.Show(anchor, ItemOptions(item, settings));
    })
    .On<ViewEvents::ContextMenuRequested>([=](Point point) { menu.ShowAt(point, ItemOptions(item, settings)); })
    .Key("status-"+item.id);
}
[[huxerui::composable]]
View StatusGroup(std::vector<StatusBarEntry> items, int limit, bool right, std::shared_ptr<SettingsStore> settings) {
  const auto menu = UseMenu();
  const auto popup = UsePopup();
  const auto anchor = UseViewHandle();
  const auto visible = std::min(items.size(), static_cast<std::size_t>(limit));
  Views children;
  for (std::size_t i=0;i<visible;++i) children.Add(StatusItemView(items[i], settings).Key(items[i].id));
  if (visible < items.size()) {
    children.Add(Text("⋯ " + std::to_string(items.size()-visible), TextRole::Label)
      .With(FontSize(11.0F), Padding(EdgeInsets::Symmetric(7.0F,3.0F)),anchor,
            Focusable{}, UseTheme().interactions.indication,
            Tooltip("More status items"), PointerCursor(PointerCursorKind::Hand),
            Semantics{.role=SemanticRole::Button,.label="More status items"})
      .OnClick([=] {
        std::vector<MenuEntry> entries;
        for (std::size_t i=visible;i<items.size();++i) {
          const auto item=items[i];
          const auto invoke=[=] {
            if (!item.enabled) return;
            if (item.service) ShowService(popup, anchor, item);
            else if (item.activate) item.activate();
          };
          if (!item.actions.empty()) {
            if (item.icon) entries.emplace_back(MenuItem(*item.icon,item.text,ItemActions(item)).Enabled(item.enabled));
            else entries.emplace_back(MenuItem(item.text,ItemActions(item)).Enabled(item.enabled));
          } else if (item.icon) entries.emplace_back(MenuItem(*item.icon,item.text,invoke).Enabled(item.enabled));
          else entries.emplace_back(MenuItem(item.text,invoke).Enabled(item.enabled));
          entries.emplace_back(MenuItem("Configure " + item.text, ItemOptions(item,settings)));
        }
        menu.Show(anchor,std::move(entries));
      }).Key(right ? "status-more-right" : "status-more-left"));
  }
  return Row{std::move(children)}.With(CrossAlign(CrossAxisAlignment::Center));
}
}
[[huxerui::composable]]
huxerui::View EditorStatusBar(std::vector<StatusBarEntry> entries, std::string message, huxerui::View trail) {
  using namespace huxerui;
  const auto settings=UseService<SettingsStore>();
  const auto preferences=settings->Get().status_bar;
  const auto configure_entries=entries;
  std::vector<StatusBarEntry> left,right;
  auto sorted_entries=entries;
  std::stable_sort(sorted_entries.begin(),sorted_entries.end(),[](const auto& a,const auto& b){return a.priority>b.priority;});
  for (auto& item:sorted_entries) {
    const auto found=preferences.positions.find(item.id);
    if (found!=preferences.positions.end()) {
      if(found->second=="hidden") continue;
      item.right=found->second=="right";
    }
    (item.right ? right : left).push_back(std::move(item));
  }
  const auto menu=UseMenu();
  const auto& colors=UseTheme().colors;
  return Column{
    Divider(),
    Row{StatusGroup(std::move(left),preferences.left_limit,false,settings),
        (message.empty() && trail ? View(trail) : StatusMessage(message)).With(Grow()),
        StatusGroup(std::move(right),preferences.right_limit,true,settings)}
      .With(Frame{.min_height=25.0F},CrossAlign(CrossAxisAlignment::Center),Background(colors.surface))
      .OnClick([] {})
      .On<ViewEvents::ContextMenuRequested>([=](Point point) {
        std::vector<MenuEntry> entries;
        for (const bool side : {false,true}) {
          std::vector<MenuEntry> counts;
          for (const int count : {0,2,4,6,8,12}) counts.emplace_back(MenuItem(std::to_string(count),[=]{
            auto value=settings->Get();
            (side ? value.status_bar.right_limit : value.status_bar.left_limit)=count;
            settings->Set(std::move(value));
          }).Checked((side ? preferences.right_limit : preferences.left_limit)==count));
          entries.emplace_back(MenuItem(side ? "Right visible count" : "Left visible count",std::move(counts)));
        }
        for (const auto& item : configure_entries)
          entries.emplace_back(MenuItem("Configure " + item.text, ItemOptions(item,settings)));
        entries.emplace_back(MenuItem("Restore all positions",[=]{auto value=settings->Get();value.status_bar.positions.clear();settings->Set(std::move(value));}));
        menu.ShowAt(point,std::move(entries));
      }),
  }.Key("editor-status-bar");
}
} // namespace folio
