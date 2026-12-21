# Build OmniFile

[OmniFile](../README.md) · [User guide](user-guide.md) · [Plugin development](plugins.md)

The `OmniFile` CMake target in the repository root builds the app with HuxerUI 0.8.0. Use CMake 3.24 or later. Clone the editor submodule with the app.

```sh
git clone --recurse-submodules https://github.com/Free-IDE/OmniFile.git
cd OmniFile
```

For an existing checkout, run `git submodule update --init --recursive`.

## Desktop builds on GitHub Actions

[CI](../.github/workflows/ci.yml) validates the workflows and scripts before running the Linux C++ suite and [desktop packaging](../.github/workflows/desktop.yml). A version tag reuses that packaging workflow for releases. The [HTML preview](../.github/workflows/html-preview.yml) and standalone plugin repositories call the [plugin workflow](../.github/workflows/plugin.yml) on push or manual dispatch. Each job uploads its own artifacts for 14 days.

The [desktop setup action](../.github/actions/setup-desktop/action.yml) selects the compiler and checks the host with `huxerui doctor`. OmniFile uses the [CMake build system](https://github.com/HuxerUI/HuxerUI/blob/v0.8.0/docs/guide/getting-started.md#select-the-build-system). The [mcpp setup action](https://github.com/mcpp-community/setup-mcpp/tree/v1.0.1) is for the modules build, so desktop jobs skip mcpp and xlings.

The [official plugin workflow](../.github/workflows/official-plugins.yml) builds the six repositories in the [revision list](../.github/official-plugins.lock) and the HTML preview against the release SDK. All seven plugins cover five desktop targets. LeetCode 0.3.1 adds Windows x64 support and runs its offline workflow tests before packaging. On Linux and macOS, run `uname -m` before choosing an archive. Use `arm64` for `aarch64` or `arm64`, and `x86_64` for Intel or AMD x64. Install plugins matching the running app. The Windows SDK in [HuxerUI 0.8.0](https://github.com/HuxerUI/HuxerUI/releases/tag/v0.8.0) ships x64 only. Windows on ARM requires x64 emulation for both the app and its plugins.

To stage plugins for v0.2.0, tag the successful official plugin build commit `plugins-v0.2.0-r2` and push the tag. Run [Prepare official plugin release](../.github/workflows/plugin-release.yml) on `main` with that build's run ID. The workflow checks the tag, combines the packages and uploads them to a new or empty draft. It stops if the release is public or already has assets. Verify `SHA256SUMS` before publishing and leave `v0.2.0` marked as the latest app release. Run [Pages](../.github/workflows/pages.yml) from `main` after publishing the plugin revision.

| Runner | Setup and upstream requirements |
| --- | --- |
| [Ubuntu 24.04 x64 and ARM64](https://github.com/actions/runner-images/blob/main/images/ubuntu/Ubuntu2404-Readme.md) | [Linux setup](../.github/scripts/setup_linux.sh) selects Clang 19 for both host and plugins. The [GTK backend](https://github.com/HuxerUI/HuxerUI/blob/v0.8.0/docs/guide/platforms.md#linux) needs GTK 4.14+. App and test builds use [WebKitGTK 6.0](https://github.com/HuxerUI/Lib-WebView#linux-backend). Only tests need Xvfb. |
| [Windows Server 2022 x64](https://github.com/actions/runner-images/blob/main/images/windows/Windows2022-Readme.md) | [MSVC developer shell](https://github.com/ilammy/msvc-dev-cmd) and the runner's .NET runtime for automatic WiX restoration. Lib-WebView downloads the WebView2 SDK at configure time. The HTML plugin uses the [vcpkg CMake toolchain](https://learn.microsoft.com/vcpkg/users/buildsystems/cmake-integration) with [x64-windows-static-md](https://learn.microsoft.com/vcpkg/users/platforms/windows) for static libxml2 and the shared CRT. Its [binary cache](https://learn.microsoft.com/vcpkg/reference/binarycaching) is separate from the SDK cache. |
| [macOS 15 ARM64 and Intel](https://github.com/actions/runner-images/blob/main/images/macos/macos-15-arm64-Readme.md) | Select Xcode 26.2 via `DEVELOPER_DIR`, with [macOS 12](https://github.com/HuxerUI/HuxerUI/blob/v0.8.0/docs/guide/platforms.md#macos) as the deployment target. |

### Install and update the SDK

The [official installers](https://github.com/HuxerUI/HuxerUI/blob/v0.8.0/docs/guide/installation.md) default to the latest SDK. For a local installation matching CI, download the installer for your host from the [0.8.0 release](https://github.com/HuxerUI/HuxerUI/releases/tag/v0.8.0) and run the corresponding command.

```sh
sh install.sh --version 0.8.0 --yes
```

```powershell
.\install.ps1 -Version 0.8.0 -Yes
```

CI unpacks the official archives under the runner's temporary directory and sets `HUXERUI_HOME` and `PATH` for the job. Update the version and all five SDK SHA-256 values in [setup_huxerui.sh](../.github/scripts/setup_huxerui.sh) together using each release asset's matching `.sha256` file. [Actions cache](https://github.com/actions/cache) stores downloads by target and installer digest. Every restore is checked before extraction. The script also checks the installed CLI version.

[Linux packaging](https://github.com/HuxerUI/HuxerUI/blob/v0.8.0/docs/guide/packaging.md#linux-package-formats) uses the pinned [patchelf 0.19.0](https://github.com/NixOS/patchelf/releases/tag/0.19.0) and [appimagetool 1.9.1](https://github.com/AppImage/appimagetool/releases/tag/1.9.1) binaries. The former must take precedence over older copies bundled with CMake. CPack also needs dpkg-dev for DEB and rpmbuild for RPM. Use a native target distribution for release testing.

### Plugin builds and checks

The [plugin script](../.github/scripts/package_plugin.sh) builds only the host SDK export, then uses [PluginKit](https://github.com/HuxerUI/Lib-PluginKit) to bundle each native target with its notices. The SDK export skips the browser engine. The app packages include it. [Lib-Git](https://github.com/HuxerUI/Lib-Git) and [md4c](https://github.com/mity/md4c) versions are pinned in the corresponding plugin CMake projects. Keep the workflow reference and `host-ref` at the same published OmniFile commit when updating standalone plugins.

Run [actionlint](https://github.com/rhysd/actionlint/blob/v1.7.12/docs/install.md), [ShellCheck](https://github.com/koalaman/shellcheck#installing) and the offline tests from the repository root.

```sh
actionlint
shellcheck .github/scripts/*.sh
python3 -m unittest discover -s tests -p 'test_*.py'
```

## Linux development

On Ubuntu 24.04 (ARM64 or x86-64), install the native tools and libraries, then extract the matching [HuxerUI 0.8.0 SDK](https://github.com/HuxerUI/HuxerUI/releases/tag/v0.8.0). Set `HUXERUI_HOME` to the directory containing `bin`, `include` and `lib`. The first configure needs network access for the pinned dependencies.

```sh
sudo apt-get update
sudo apt-get install build-essential cmake ninja-build pkg-config git libgtk-4-dev \
  libepoxy-dev libsoup-3.0-dev libpango1.0-dev libfontconfig-dev libssl-dev libgles2
export HUXERUI_HOME="$HOME/.local/share/HuxerUI"
"$HUXERUI_HOME/bin/huxerui" doctor linux --operation build
cmake -S . -B build/linux -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_CXX_FLAGS_RELEASE="-O2 -DNDEBUG" -DCMAKE_C_FLAGS_RELEASE="-O2 -DNDEBUG" \
  -DFREEIDE_BUILD_TESTS=ON
cmake --build build/linux --parallel 2
ctest --test-dir build/linux --output-on-failure
./build/linux/OmniFile
```

Use `xvfb-run -a ctest --test-dir build/linux --output-on-failure` with Xvfb and xauth on a headless machine.

### Enable Linux plugins

To try the Git and icon plugins, configure a separate build with the **shared** HuxerUI 0.8.0 SDK. Linux plugin hosting is experimental and off by default. Run these commands after setting `HUXERUI_HOME` above.

```sh
cmake -S . -B build/plugins -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DFREEIDE_ENABLE_DESKTOP_PLUGINS=ON
cmake --build build/plugins --parallel 2 --target OmniFile OmniFile-plugin-sdk
export FREEIDE_PLUGIN_SDK="$PWD/build/plugins/plugin-sdk/OmniFile/Release"
./build/plugins/OmniFile
```

Use the exported SDK to [build and install a plugin](plugins.md). In a Linux container that blocks loading plugins via `/proc/self/fd`, add `-DFREEIDE_PLUGIN_FD_FALLBACK=ON` to the configure command.

### Check large-file performance

On Linux, local files of at least 1 MiB use a private memory-backed mapping when available. OmniFile reads and validates the source once before opening the editor, keeping the original revision independent of external overwrites. Unavailable mappings fall back to buffered input. Editing, undo checks and regular saves share immutable document pages. Explicit comparisons and plugin previews can still request the full text.

For large-file measurements, check the compiler flags with `ninja -C build/linux -t commands OmniFile`. A reused CMake cache may retain `-O0` even in Release. Configure a fresh Release directory or clear cached overrides with `cmake -S . -B build/linux -U CMAKE_C_FLAGS_RELEASE -U CMAKE_CXX_FLAGS_RELEASE` and rebuild.

## Run on macOS

From the repository root, run the following command.

```sh
huxerui run macos --config debug
```

## Build from a separate app directory

Copy the repository root as the app source root, keeping its platform directories, resources, and plugin SDK sources together. Include the repository's [LICENSE](../LICENSE) and [THIRD_PARTY_NOTICES](../THIRD_PARTY_NOTICES) at the new app root for Linux DEB/RPM packages.

| Dependency | Default in this repository | Use a local checkout | Fetch the pinned source |
| --- | --- | --- | --- |
| Lib-CodeEditor | `third_party/Lib-CodeEditor` submodule | `FOLIO_CODEEDITOR_SOURCE_DIR` | `FOLIO_FETCH_CODEEDITOR=ON` |

A nonempty CMake cache value takes precedence over the environment variable of the same name. An explicit checkout takes precedence over fetching. Use absolute paths for external checkouts. CodeEditor now includes its editing core. OmniFile independently pins [SweetLine 2.0.0](https://github.com/FinalScave/SweetLine/releases/tag/2.0.0) at `0d0868064a4571406db9f5d4fd640dd27ce61b6b` for both the engine and the bundled language profiles. The CodeEditor preview has its own dependency pin. If you previously set `FETCHCONTENT_SOURCE_DIR_FREEIDE_SWEETLINE`, update that checkout or clear the override before configuring.

For example, configure and build the extracted app on Linux with an installed HuxerUI SDK. Use the SDK's supported compiler and Linux system development dependencies, including GTK 4.14 or later.

```sh
CC=clang-19 CXX=clang++-19 cmake -S /path/to/freeide-app -B /path/to/build -G Ninja \
  -DHUXERUI_HOME=/path/to/huxerui-sdk \
  -DFOLIO_FETCH_CODEEDITOR=ON
cmake --build /path/to/build --target OmniFile
```

When using `huxerui` to build or package, export the same values in the invoking shell so library graph discovery and the native build use the same editor choices. Start with clean build directories if they contain different explicit CMake overrides.

The Lib-CodeEditor fetch uses upstream commit `265aa782f0590274f9c5d6bcd32ea864d6fe06b6`, matching the repository's submodule. The private build copy adds two small LSP integration hooks. They distinguish a clean diagnostic publication from pending analysis and let idle typing request completion without replacing an active request or stealing focus.
