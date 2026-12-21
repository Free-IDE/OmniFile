# OmniFile Git History

Install the native `.hpk` bundle for your platform in **Settings → Plugins → Install plugin…**. Open a project folder in OmniFile, then open **Git** in the left rail of a desktop-size or tablet-size workbench. Starting with version 0.2.0, Git history automatically follows the project's selected root when it changes. Click a commit to see its full ID, message and branch references. **Refresh** reads the current project again. A host without project context support shows the same prompt as a workbench with no open project.

The panel reads up to 200 commits reachable from HEAD, local branches and locally stored remote-tracking branches. It shows parent and merge edges in topological order. The plugin runs locally with a statically linked libgit2 and requires no Git executable. It reads commit history without changing the repository.

The plugin reads local project directories directly.

## Build

Use CMake 3.24 or newer and the same HuxerUI SDK, compiler ABI and configuration as the target OmniFile build. Publish the app SDK with `OmniFile-plugin-sdk`. Configure this directory with the matching platform toolchain and set `HUXERUI_HOME` and `FREEIDE_PLUGIN_SDK`.

```sh
cmake --build BUILD_DIR --config CONFIG --target freeide-git-history-package
hpk bundle BUILD_DIR/packages/freeide-git-history/CONFIG \
  --output freeide-git-history.hpk
```

Use the upstream `hpk` executable for your build machine; the Windows SDK provides `hpk.exe`. The generated package directory retains its native schema-1 `plugin.json`; the distribution bundle has root `bundle.json`. OmniFile 0.2.0 requires native bundles and does not accept old `.fpk` archives. Rebuild with the matching SDK.

The build pins libgit2 1.9.2. An offline build can pass a matching source checkout through `-DFETCHCONTENT_SOURCE_DIR_GIT2=/path/to/libgit2`. To run the history and graph tests without a OmniFile SDK, configure with `-DFREEIDE_GIT_HISTORY_PLUGIN=OFF -DFREEIDE_GIT_HISTORY_TESTS=ON`, build `git_history_tests` and run CTest. The package includes the license notices for libgit2 and Lib-PluginKit.
