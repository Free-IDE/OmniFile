# OmniFile LSP

This optional desktop plugin selects a trusted language profile for each editable local file. OmniFile uses Lib-CodeEditor’s `LspClient` and `LspEditorBinding` to launch the server, synchronize the document, display diagnostics and provide completion. The plugin does not embed a second LSP client.

## Try C or C++

1. Install clangd on PATH. Use an OmniFile desktop host built with PluginKit and the `EditorLanguageServer` SDK interface. Linux and macOS builds need `-DFREEIDE_ENABLE_DESKTOP_PLUGINS=ON`.

2. Install OmniFile-LSP.hpk in Settings → Plugins. Open a saved local C or C++ file.
3. Type a member access such as `point.` or pause while typing an identifier. Press **Ctrl+Space** for explicit completion and **Tab** to accept a suggestion. CodeEditor handles server trigger characters, edits and completion details. OmniFile also requests completion after 180 ms of idle identifier input.
4. Click **LSP** in the status bar to see the server and first diagnostic. A Braille spinner indicates startup and stays visible until clangd publishes its first diagnostics, including an empty result for a clean file. The panel shows amber while loading, green when connected and red if stopped or unavailable. Use the panel to stop, start or retry. Closing the tab or disabling the plugin releases the binding and stops its server. Unsaved edits stay in the editor.

The extension owns the editor-facing language-service commands. It requests hover information when the pointer moves over source and exposes the returned text through the LSP status item tooltip. F12 selects an in-file definition. Shift+F12 selects the first in-file reference. The host brokers asynchronous Lib-CodeEditor requests and rejects replies after the document revision or caret has changed. Definition and reference results in other files are currently skipped because the editor session does not yet expose workspace document navigation. A dedicated hover card and a navigable reference-results panel remain to be added.

Each matching editor starts one server. Untitled documents and read-only previews are skipped. OmniFile sets `max_document_bytes` to zero to allow files above the library's default 8 MiB limit. The library reads the initial snapshot on a worker and sends edits in order. Servers that use full synchronization can require considerably more time and memory on large files.

## Language profiles

The [C and C++ profile](languages/clangd.json) names the server executable on PATH, its arguments, exact extension mappings and markers used to find the nearest project directory. The server must support UTF-16 positions and full or incremental synchronization.

Place additional trusted JSON profiles in the `languages` subdirectory of this plugin's PluginKit data directory. Reopen the tab to reload profiles. The first matching file in alphabetical order wins, with user profiles taking precedence over bundled defaults. Profiles can launch programs with your account permissions. The plugin does not read launch profiles from project folders.

## Local build

Set HUXERUI_HOME and FREEIDE_PLUGIN_SDK to the matching desktop SDK directories. Install CMake 3.24+, Ninja, a C++20 compiler and nlohmann/json development files. Run these commands from the OmniFile repository root.

```sh
cmake -G Ninja -S plugins/lsp -B build/lsp -DCMAKE_BUILD_TYPE=Release
cmake --build build/lsp --target omnifile-lsp-package profile_test
ctest --test-dir build/lsp --output-on-failure
"$FREEIDE_PLUGIN_SDK/hpk" bundle build/lsp/packages/omnifile-lsp/Release --output build/lsp/OmniFile-LSP.hpk
```

The plugin tests cover profile selection. For the real clangd integration test, configure the Linux host with desktop plugins and tests enabled and set `OMNIFILE_TOOLS_TEST_PACKAGE` to the absolute path of the built Release package directory. Build `folio_desktop_plugin_tests` and run `ctest -R folio.editor_tools --output-on-failure` in the host build directory.
