# OmniFile LSP

This optional desktop plugin connects an editor to a language server over standard input and output. The OmniFile application provides a document and a place to display results. The plugin owns all protocol messages, server processes and language profile parsing.

## Try C or C++

1. Install clangd on PATH. Use a desktop OmniFile build with the optional EditorTools interface in the editor SDK.
2. Install OmniFile-LSP.hpk in Settings → Plugins. Open a saved local C or C++ file in a trusted project.
3. Click **Start clangd** in the status bar. Type a partial name and press **Ctrl+Space**. Underlines show diagnostic ranges. Hover over the status count to see the first message.
4. Click the server status again to stop. Closing the tab or disabling the plugin also stops the server. Unsaved edits stay in the editor.

Opening a file alone does not start a server. Files above 2 MiB, untitled documents and read-only previews are skipped. The initial snapshot is sent once on start. Subsequent changes carry a revision, ordered UTF-16 ranges and replacement text. The host discards stale results. A server is scoped to one active session per opted-in document. Index sharing, definition navigation, hover and rename are outside this first version.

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
