#pragma once

#include "freeide_contract_identity.h"
#include "freeide_status_bar.h"
#include <string_view>
#include <cstdint>
#include <vector>
#include <huxerui/event.h>
#include <memory>
#include <optional>
#include <string>

namespace freeide::plugins {

// Coordinates are zero-based logical lines and UTF-16 columns, never UTF-8 byte offsets.
struct EditorPosition {
    std::size_t line = 0;
    std::size_t column = 0;
    bool operator==(const EditorPosition&) const = default;
};
struct EditorRange {
    EditorPosition start;
    EditorPosition end;
    bool operator==(const EditorRange&) const = default;
};

enum class EditorCaretShape { Bar, Block, Underline };

// UI-thread-only host facade. Retaining this object never pins an editor mount or plugin.
// After detachment all queries are inert and edits return false.
class EditorSession {
public:
    virtual ~EditorSession() = default;
    virtual bool Alive() const = 0;
    virtual bool ReadOnly() const = 0;
    virtual std::string Text() const = 0;
    virtual std::string Line(std::size_t index) const = 0;
    virtual std::size_t LineCount() const = 0;
    virtual EditorPosition Cursor() const = 0;
    virtual bool Move(EditorPosition position) = 0;
    virtual std::optional<EditorRange> Selection() const = 0;
    virtual bool Select(EditorRange range) = 0;
    virtual bool Replace(EditorRange range, std::string text) = 0;
    virtual bool Undo() = 0;
    virtual bool Redo() = 0;
    virtual bool Copy() = 0;
    virtual bool Paste() = 0;
    virtual bool IsComposing() const = 0;
    virtual bool CancelComposition() = 0;
    // Controls native typing/IME only. Plugin/controller commands remain available.
    virtual bool SetTextInputEnabled(bool enabled) = 0;
    virtual bool PublishStatus(StatusItem item) = 0;
    virtual bool SetStatusTooltip(std::string_view id, std::string tooltip) = 0;
    virtual bool RemoveStatus(std::string_view id) = 0;
    // Sets the caret for this editor only. The host releases the override on
    // detach; if multiple extensions set it, the most recent active override wins.
    virtual bool SetCaretShape(EditorCaretShape shape) = 0;
};

// Optional companion interface. Query with dynamic_cast on EditorSession.
// Revisions are scoped to this mount. All positions are UTF-16. The host
// destroys the observer before Detach. Only Deliver() may run off the UI thread.
struct DocumentEdit {
    EditorRange range;
    std::string text;
};
struct Completion {
    std::string label, detail, insert;
    std::optional<EditorRange> replace;
};
struct Issue {
    EditorRange range;
    enum Severity { Error, Warning, Info, Hint } severity;
};
struct EditorResult {
    std::uint64_t revision;
    std::optional<EditorPosition> cursor;
    std::vector<Completion> completions;
    std::optional<std::vector<Issue>> issues;
    std::string status, tooltip;
};
class EditorTools {
public:
    using Observer = std::function<void(std::uint64_t revision, const std::vector<DocumentEdit>& edits)>;
    virtual ~EditorTools() = default;
    virtual std::string Path() const = 0;
    virtual std::size_t ByteLength() const = 0;
    virtual std::uint64_t Revision() const = 0;
    // An empty edit list requests a fresh snapshot.
    virtual void Observe(Observer observer) = 0;
    // Results from old revisions, detached sessions and moved cursors are ignored.
    virtual void Deliver(EditorResult result) = 0;
};

// Optional companion to EditorSession. Track a published status item on the UI
// thread. Its reporter can be called from a worker, including during edits. A new
// tracker for the same item supersedes earlier reporters. Removal or detach
// invalidates them. The item's activation callback controls the service.
class EditorServiceStatus {
public:
    enum class Phase { Loading, Running, Stopped, Failed };
    using Report = std::function<void(Phase, std::string detail)>;
    virtual ~EditorServiceStatus() = default;
    virtual Report TrackService(std::string item, std::string name) = 0;
};

// Optional desktop companion. The host owns the CodeEditor binding, completion
// provider and async tasks. Pass only trusted installed profiles, never a command
// supplied by the workspace. Detaching the extension releases its server.
struct LanguageServerOptions {
    std::string executable, language, root;
    std::vector<std::string> arguments;
};
struct LanguageServerLocation {
    std::string path;
    EditorRange range;
};
class EditorLanguageServer {
public:
    using HoverResult = std::function<void(std::string)>;
    using LocationsResult = std::function<void(std::vector<LanguageServerLocation>)>;
    virtual ~EditorLanguageServer() = default;
    virtual bool StartLanguageServer(LanguageServerOptions options) = 0;
    // Requests are cancelled when the document revision or caret changes. Callbacks
    // are delivered on the UI thread and may be retained only for the duration
    // of the callback.
    virtual bool RequestHover(std::optional<EditorPosition> position, HoverResult result) = 0;
    virtual bool RequestDefinition(EditorPosition position, LocationsResult result) = 0;
    virtual bool RequestReferences(EditorPosition position, LocationsResult result) = 0;
};

// One instance per editor mount, not per process. Handles and callbacks stay pinned
// until Detach finishes; the session becomes inert before Detach is called.
class EditorExtension {
public:
    virtual ~EditorExtension() = default;
    virtual void Attach(std::shared_ptr<EditorSession> session) = 0;
    virtual bool HandleKey(const huxerui::KeyEvent& event) = 0;
    virtual void HandleHover(std::optional<EditorPosition>) {}
    virtual std::string Status() const = 0;
    virtual void Detach() noexcept = 0;
};
inline constexpr huxerui::pluginkit::ExtensionPoint<EditorExtension> EditorExtensions{"freeide.editor-extensions"};

} // namespace freeide::plugins

namespace huxerui::pluginkit {
template<> struct Contract<freeide::plugins::EditorExtension> {
    // v5 exposes document-aware language-server requests and hover events.
    static constexpr ContractInfo Info{"freeide.editor-extension", 5,
        "acac3d83e40ed0fcd8c1f71f82e541eeed4d36d2336c05eb2a24c0750c13c43e"};
};
static_assert(freeide::plugins::detail::ValidContract(freeide::plugins::EditorExtensions.id,
    Contract<freeide::plugins::EditorExtension>::Info));
} // namespace huxerui::pluginkit
