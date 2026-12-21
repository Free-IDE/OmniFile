# OmniFile LSP

The desktop app currently builds this extension in as its C and C++ language service. OmniFile uses Lib-CodeEditor’s `LspClient` and `LspEditorBinding` to launch the server, synchronize the document, display diagnostics and provide completion. The extension does not embed a second LSP client.

## Try C or C++

1. Install clangd on PATH. Linux and macOS builds need `-DFREEIDE_ENABLE_DESKTOP_PLUGINS=ON`.

2. Open a saved local C or C++ file.
3. Type a member access such as `point.` or pause while typing an identifier. Press **Ctrl+Space** for explicit completion and **Tab** to accept a suggestion. CodeEditor handles server trigger characters, edits and completion details. OmniFile also requests completion after 180 ms of idle identifier input.
4. Click **LSP** in the status bar to see the server and first diagnostic. A Braille spinner indicates startup and stays visible until clangd publishes its first diagnostics, including an empty result for a clean file. The panel shows amber while loading, green when connected and red if stopped or unavailable. Use the panel to stop, start or retry. Closing the tab releases the binding and stops its server. Unsaved edits stay in the editor.

The extension owns the editor-facing language-service commands. It requests hover information when the pointer moves over source and exposes the returned text through the LSP status item tooltip. F12 selects an in-file definition. Shift+F12 selects the first in-file reference. The host brokers asynchronous Lib-CodeEditor requests and rejects replies after the document revision or caret has changed. Definition and reference results in other files are currently skipped because the editor session does not yet expose workspace document navigation. A dedicated hover card and a navigable reference-results panel remain to be added.

Each matching editor starts one server. Untitled documents and read-only previews are skipped. OmniFile sets `max_document_bytes` to zero to allow files above the library's default 8 MiB limit. The library reads the initial snapshot on a worker and sends edits in order. Servers that use full synchronization can require considerably more time and memory on large files.

## Language profiles

Open **Settings → LSP language servers → Edit lsp.json** or choose **omnifile.lsp** in the plugin manager. The built-in extension creates `lsp.json` in OmniFile’s user data directory on first use. Saving that file in OmniFile reapplies the rules to open editors. For edits made in another application, reopen the source tab. A configuration error appears in the LSP status tooltip.

`schema` is `1`. The `servers` array is ordered. This example gives a project-specific service precedence over a single-file fallback.

```json
{
  "schema": 1,
  "servers": [
    {
      "id": "project-clangd",
      "enabled": true,
      "command": "clangd",
      "args": ["-j=2"],
      "env": {},
      "languages": [
        {"id": "cpp", "extensions": [".cpp", ".hpp"], "rootMarkers": ["CMakeLists.txt", "compile_commands.json"], "requireRootMarker": true}
      ]
    },
    {
      "id": "clangd",
      "command": "clangd",
      "languages": [
        {"id": "c", "extensions": [".c"]},
        {"id": "cpp", "extensions": [".cc", ".cpp", ".cxx", ".h", ".hpp", ".hh", ".hxx"]}
      ]
    }
  ]
}
```

- The first enabled server with a matching language wins. Use `"enabled": false` to skip a server. Server `id` names it in the status panel. Language `id` is sent to the server. File extensions include the dot and match case exactly.
- The nearest ancestor containing any `rootMarkers` file or directory becomes the workspace root. With `requireRootMarker` omitted or false, an unmatched file uses its parent. With true, an unmatched rule is skipped.
- `command` is an executable name on PATH or an absolute path. Each `args` item is a separate literal argument. No shell expansion takes place. Only the user configuration supplies commands. Project files serve as markers.
- On Linux and macOS, `env` overrides inherited variables for this server only, for example `{"LANG": "C.UTF-8"}`. Values are literal strings. Leave `env` empty on Windows. Keep secrets out of this file and arguments. The POSIX launcher briefly passes assignments to `/usr/bin/env` before it starts the server.
- The server must support UTF-16 positions and full or incremental synchronization. The separate downloadable plugin retains its manifest and installed language profiles for hosts without the built-in extension.

## Local build

Set HUXERUI_HOME and FREEIDE_PLUGIN_SDK to the matching desktop SDK directories. Install CMake 3.24+, Ninja, a C++20 compiler and nlohmann/json development files. Run these commands from the OmniFile repository root.

```sh
cmake -G Ninja -S plugins/lsp -B build/lsp -DCMAKE_BUILD_TYPE=Release
cmake --build build/lsp --target omnifile-lsp-package profile_test
ctest --test-dir build/lsp --output-on-failure
"$FREEIDE_PLUGIN_SDK/hpk" bundle build/lsp/packages/omnifile-lsp/Release --output build/lsp/OmniFile-LSP.hpk
```

The plugin tests cover profile selection. For the real clangd integration test, configure the Linux host with desktop plugins and tests enabled and set `OMNIFILE_TOOLS_TEST_PACKAGE` to the absolute path of the built Release package directory. Build `folio_desktop_plugin_tests` and run `ctest -R folio.editor_tools --output-on-failure` in the host build directory.
