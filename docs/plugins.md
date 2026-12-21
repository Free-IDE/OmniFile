# Native plugins

[OmniFile](../README.md) · [User guide](user-guide.md) · [Build the host and SDK](build.md#enable-linux-plugins)

## Choose a plugin

| Project | What it adds |
| --- | --- |
| [Markdown Preview](../plugins/markdown_preview/README.md) | Read a live preview beside the source, including tables, local images and highlighted code blocks. |
| [LeetCode](https://github.com/Free-IDE/Plugin-LeetCode) | Browse problems, open a solution beside its statement and use the practice tab’s run menu. Online commands are experimental. |
| [Language tools](../plugins/lsp/README.md) | Select clangd for C and C++ files and use CodeEditor’s built-in LSP diagnostics, automatic completion and Ctrl+Space. |
| [SVG](https://github.com/Free-IDE/Plugin-SVGPreview) | Preview a drawing beside the source and change the fill or stroke of individual nodes. |
| [Git](https://github.com/Free-IDE/Plugin-Git) | View the commit graph, review diffs, stage files, commit and push. Tested on Linux ARM64. |
| [Material File Icon](https://github.com/Free-IDE/Plugin-MaterFileIcon) | Recognize file types and folders by their icons. |
| [Everforest](https://github.com/Free-IDE/Plugin-Everforest) | Switch between warm ivory and dark forest palettes in Appearance. |
| [Ocean theme](../plugins/ocean_theme/plugin.json.in) | Add a dark palette with English, Chinese and French labels. |
| [Side panel example](../plugins/side_panel/README.md) | Build a panel that runs inside OmniFile. |

## Install a bundle

**Only install plugins you trust.** Native plugins run inside the editor with your account permissions. Check the target platform, architecture and SDK compatibility before installation. The Git and icon repositories include build instructions.

Open **Settings → Plugins → Install plugin…** and select a native `.hpk` bundle. PluginKit asynchronously inspects the package, selects the current target and presents metadata for approval. Installation binds the approved payload and complete ZIP digests, then reverifies them before commit. The Plugins page reports installation phases and errors.

On desktop builds with PluginKit, close all OmniFile windows before using the CLI. Run the executable from your build directory or put it on your path.

```sh
OmniFile plugin install ./my-plugin.hpk --yes
OmniFile plugin list
```

For a new version of the same plugin, run `OmniFile plugin update ./my-plugin.hpk --yes`, then reopen OmniFile. See the [desktop CLI](user-guide.md#desktop-command-line) for launch options.

## Develop a plugin

OmniFile supports in-process file handlers, icon themes, and side panels on Windows, Android and [opt-in Linux builds](build.md#enable-linux-plugins). Use CMake 3.24 or later. Build the `OmniFile-plugin-sdk` target to publish the headers and ABI stamp for your platform. Android plugin builds also use the shared runtime published by that target and `ANDROID_STL=c++_shared`. See the [standalone `.note` example](../plugins/note/README.md) for a Windows file handler.

Build each platform normally, then use the matching upstream `hpk bundle PACKAGE_DIR... --output my-plugin.hpk` tool. Distribution uses upstream `bundle.json` and `targets/<target>/` payloads directly. See the [native bundle migration guide](multiplatform-fpk.md).

OmniFile no longer accepts legacy `.fpk` packages. Rebuild plugins against the new SDK and distribute native bundles. Historical clients and releases remain unchanged. See the [Material Icon Theme](../plugins/material_icon/README.md) and [side panel](../plugins/side_panel/README.md) examples.

## Open a document with a companion view

On desktop, include `freeide_preview_actions.h` and read `PanelDocuments` from a mounted side panel with `UseEnvironment`. If `open` is available, call `(*documents.open)(file, "practice")` on the UI thread. The ID must identify an editor provider in the same package with a matching suffix. A `true` result means the host accepted the asynchronous open request. The host reuses existing tabs and reports file errors. `PanelTerminal::show`, when present, reveals the built-in terminal without sending input.

Side panels and desktop editor previews can use the same bottom-right notifications. Include `freeide_side_panel.h` and read `UseEnvironment<PanelNotifications>()` inside the mounted view. Check `notifications.show` before calling `(*notifications.show)(PanelNotifications::Tone::Error, message)` on the UI thread. The host adds the localized panel or preview title and a Details button for the full message. Older hosts may only provide this service to side panels.

A provider can also inherit `PreviewRunMenu`. Return up to 16 actions from `RunActions(language_tag)` with local IDs and single-line labels up to 128 bytes. The active preview supplies the run dropdown. `Invoke(id, revision)` runs on the UI thread. Compare the revision with `EditorPreview` before using the snapshot and dispatch longer work through a view-owned task. The [LeetCode plugin](https://github.com/Free-IDE/Plugin-LeetCode/blob/main/plugin.cpp) demonstrates both interfaces.

## Color themes and translations

The [Ocean example](../plugins/ocean_theme) builds against the published SDK. Use the same compiler, shared HuxerUI SDK and configuration as the host. Run these commands from the repository root with `HUXERUI_HOME` set to the framework SDK and `sdk` pointing to the directory containing `cpp-abi.txt`.

```sh
cmake -S plugins/ocean_theme -B build/ocean -G Ninja -DCMAKE_BUILD_TYPE=Release -DFREEIDE_PLUGIN_SDK="$sdk"
cmake --build build/ocean --target ocean-package
"$sdk/hpk" bundle build/ocean/packages/ocean/Release --output build/ocean/Ocean.hpk
```

Install the bundle and pick **Settings → Appearance → Dark → Ocean**. Disabling or removing the plugin restores the system palette. The saved choice returns when the same plugin and theme ID become available again.

Each `freeide.themes` entry needs a unique local `id`, a single-line `title` (up to 128 UTF-8 bytes), `brightness` (`light` or `dark`) and all twelve `#RRGGBB` values shown in the [manifest](../plugins/ocean_theme/plugin.json.in). The host uses the same palette mapping for previews, window contents and notifications. Export one `ColorThemeFactory` per theme, in manifest order. An optional single `freeide.i18n` entry requires one `TranslationBundleFactory`. See [ocean.cpp](../plugins/ocean_theme/ocean.cpp). The host reads both declarations without creating plugin instances.

Under `metadata.locales`, map language tags to dictionaries of UTF-8 strings. Keys use lowercase ASCII letters, digits, dots, underscores and hyphens, starting with a letter or digit (128 bytes maximum). Use at most 4096 bytes per translation. The host normalizes tags with HuxerUI and resolves each key independently, e.g. `zh-Hant-TW` → `zh-Hant` → `zh` → fallback text → key. Duplicate normalized tags are rejected. Each plugin owns its own dictionary.

| Key using the local extension ID | Where it appears |
| --- | --- |
| `theme.<id>` | Appearance card and accessibility label |
| `panel.<id>`, `file.<id>` | Panel title and panel file command |
| `command.<id>`, `menu.<id>` | Command label and top menu name |
| `preview.<id>`, `settings.<id>` | Preview title and settings navigation |

Keep these labels on one line within 128 bytes (64 for menu names). Missing or invalid labels use the manifest text, including legacy `titleZh` and `menuZh` where supported. Plugin translations cannot replace host resources.

Inside a side panel, editor preview or settings page, read the current locale and strings in a mounted HuxerUI scope. The host supplies a new snapshot on catalog or locale changes.

```cpp
#include <freeide_i18n.h>
#include <huxerui/huxerui.h>

huxerui::View Greeting() {
    return huxerui::Scope([] {
        const auto& strings = huxerui::UseEnvironment<freeide::plugins::I18n>();
        return huxerui::Text(strings.Translate("greeting", "Welcome"));
    });
}
```

## Further reading

[Command providers](command-provider.md) · [API audit](plugin-api-audit.md) · [Ecosystem plan](ecosystem-plan.md) · [Signing proposal](signing-plan.md) · [Test report](ecosystem-test-report.md)

## Edit from a companion preview

The `freeide.editor-providers` extension accepts text with placement `beside`. Providers defaulting to presentation only should declare `"mode": "read-only"`. For interactive previews, declare `"mode": "edit"` and read `PreviewEdits` from the UI environment. Check that `replace` is available before showing edit controls.

Use the revision and UTF-8 byte range from the same `EditorPreview` snapshot. Invoke `(*edits.replace)(revision, offset, length, replacement)` on the UI thread. If the document changed or the editor is busy, wait for an updated snapshot before trying again. The host applies accepted changes through CodeEditor, preserving undo and the normal save flow. See [SVG](https://github.com/Free-IDE/Plugin-SVGPreview/blob/main/preview.cpp) for an example.
