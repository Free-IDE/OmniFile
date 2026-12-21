#pragma once

#include <huxerui/file.h>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace freeide::plugins {

// Desktop side-panel environment. Open a local document with a matching
// provider from this package. The second argument is a package-local ID.
struct PanelDocuments {
    using Open = std::function<bool(huxerui::File, std::string)>;
    std::shared_ptr<const Open> open;
    static PanelDocuments Default() { return {}; }
    bool operator==(const PanelDocuments&) const = default;
};

// Only reveals the built-in terminal. Input remains under the user's control.
struct PanelTerminal {
    using Show = std::function<void()>;
    std::shared_ptr<const Show> show;
    static PanelTerminal Default() { return {}; }
    bool operator==(const PanelTerminal&) const = default;
};

// Optional companion to EditorProvider. The host retains only strings and a
// weak mount. Implementations receive clicks on the UI thread and should
// dispatch work through their mounted view, checking the document revision.
struct PreviewAction {
    std::string id;
    std::string title;
};
class PreviewRunMenu {
public:
    virtual ~PreviewRunMenu() = default;
    virtual std::vector<PreviewAction> RunActions(std::string_view language_tag) const = 0;
    virtual void Invoke(std::string id, std::uint64_t revision) = 0;
};

} // namespace freeide::plugins
