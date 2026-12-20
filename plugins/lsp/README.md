# OmniFile LSP

This optional desktop plugin connects an editor to a language server over standard input and output. The OmniFile application provides a document and a place to display results. The plugin owns all protocol messages, server processes and language profile parsing.

## Try C or C++

1. Install clangd on PATH. Use a desktop OmniFile build with the optional EditorTools interface in the editor SDK.
2. Install OmniFile-LSP.hpk in Settings → Plugins. Open a saved local C or C++ file.
3. clangd starts automatically for a matching document. Typing identifier characters or common triggers such as `.`, `:` and `>` requests completions after a short pause. Consecutive typing is debounced. Press **Ctrl+Space** to request completions immediately. Underlines show diagnostic ranges. Hover over the status count to see the first message.
4. Click the server status to stop or restart clangd. Closing the tab or disabling the plugin also stops the server. Unsaved edits stay in the editor.

Opening a matching file starts the server automatically after the user installs the plugin. There is no document size cutoff. Untitled documents and read-only previews are skipped. The plugin sends the full initial snapshot once on start, so very large files can take more time and memory to analyze. The worker batches incremental edits in their original order, using UTF-16 ranges and the latest revision. It synchronizes after 180 ms of idle time or about every 600 ms during continuous input. Automatic completion waits for a pause. Ctrl+Space flushes pending edits before requesting completion. The host discards stale results. A server is scoped to one active session per document. The current editor extension contract exposes diagnostics and completion. Definition navigation, hover, rename and semantic tokens need additional editor-host APIs before this plugin can present them as native editor interactions.

## Language profiles

The [C and C++ profile](languages/clangd.json) is the example for adding another language. Each profile is a JSON file. It names the server executable on PATH, its argument list, exact extension mappings and markers used to find the nearest project directory. Servers must support incremental synchronization and UTF-16 positions.

Place additional trusted profiles in the languages subdirectory of this plugin's PluginKit data directory. Reopen the tab to reload profiles. The first matching file in alphabetical order wins, with user profiles taking precedence over bundled defaults. Profiles can launch programs with your account permissions. The plugin does not read launch profiles from project folders. Language profiles are not native packages and require no host registration or rebuild.

## Local build

Set HUXERUI_HOME and FREEIDE_PLUGIN_SDK to the matching desktop SDK directories. Install CMake 3.24+, Ninja, a C++20 compiler, libuv and nlohmann/json development files. From the OmniFile repository root run

```sh
cmake -G Ninja -S plugins/lsp -B build/lsp -DCMAKE_BUILD_TYPE=Release
cmake --build build/lsp --target omnifile-lsp-package client_test
ctest --test-dir build/lsp --output-on-failure
"$FREEIDE_PLUGIN_SDK/hpk" bundle build/lsp/packages/omnifile-lsp/Release --output build/lsp/OmniFile-LSP.hpk
```

The integration test requires clangd. Set OMNIFILE_TOOLS_TEST_PACKAGE to the absolute path of the built Release package directory in a Linux host test configuration and run the folio.editor_tools test.
