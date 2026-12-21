# LeetCode for OmniFile

This native desktop plugin adds a problem browser to the left rail. Select a language and a problem to open a solution in OmniFile’s text editor with the statement on the right. The **Run** icon in the title bar offers **Run test**, **Submit…** and **Refresh problem** while the practice view is active. In narrow windows, look in the overflow menu.

## Try it offline

Open the code icon on the left and select a practice problem. The plugin includes short bilingual descriptions and C++, Python 3 and Java templates for problems 1, 3 and 42. Search by number or title, or filter by difficulty.

Solutions are regular files in `LeetCode/` under the application data directory. Hover over the problem count to see the directory. Selecting the same problem and language reopens the file, including any unsaved changes still in the editor. Save edits normally. Keep the `<id>.lc.cpp`, `<id>.lc.py` or `<id>.lc.java` filename and `@lc` markers intact.

## Online operations (experimental)

Problem sync, statement refresh, test and submission depend on a separately installed `leetcode` executable compatible with the `vsc-leetcode-cli` command format. The adapter has been tested with a simulated CLI. Live service compatibility remains unverified.

1. Make `leetcode` available on OmniFile’s `PATH`, or set `OMNIFILE_LEETCODE_CLI` to the absolute path of a trusted executable before launching the editor.
2. Choose **Sign in** and open the integrated terminal if available. Run `leetcode user -l` in the terminal. Use the same executable and account configuration as the plugin.
3. Choose **Sync problems**. The plugin reads a profile URL from `leetcode user` and loads numbered problems from `leetcode list -q L`. The avatar shows an initial. Authentication stays with the CLI.
4. Select a problem. For a new solution, the plugin requests the language template with `show ID -c -l LANGUAGE`. **Refresh problem** requests `show ID -x`. The bundled examples initially show their offline summaries.
5. For a custom test, separate arguments with literal `\n`. **Run test** sends the current source, including unsaved changes, through the CLI. **Submit…** asks for confirmation. Editing the code invalidates confirmation. Neither operation performs local judging.

The plugin writes a temporary copy of the current editor snapshot for each test or submission, then removes it. The source limit is 1 MiB and the optional input limit is 8 KiB. CLI commands time out after 60 seconds. After a submission timeout, check the site before submitting again.

## Build and install

Use the [desktop host and SDK](../../docs/build.md#enable-linux-plugins) from this revision with HuxerUI 0.8 and a matching C++ ABI. The host must provide `freeide_preview_actions.h` and the corresponding runtime services. The process adapter uses POSIX APIs on Linux and macOS. Linux ARM64 is the tested target.

From the repository root, set `HUXERUI_HOME` to the HuxerUI SDK and `FREEIDE_PLUGIN_SDK` to the directory containing `PluginKit.cmake` and `cpp-abi.txt`. The following commands assume Ninja and a Release SDK.

```sh
cmake -S plugins/leetcode -B build/leetcode -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build/leetcode --target omnifile-leetcode-package leetcode_tests
ctest --test-dir build/leetcode --output-on-failure
"$FREEIDE_PLUGIN_SDK/hpk" bundle build/leetcode/packages/omnifile-leetcode/Release --output build/leetcode/LeetCode.hpk
```

Install `LeetCode.hpk` from **Settings → Plugins → Install plugin…** in the updated host. For standalone CLI adapter tests without either SDK, configure with `-DLEETCODE_BUILD_PLUGIN=OFF`.
