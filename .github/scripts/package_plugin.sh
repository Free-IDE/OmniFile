#!/usr/bin/env bash
# Build from a fresh runner workspace. Resolve the SDK host relative to this script.
set -euo pipefail
scripts=$(cd "$(dirname "$0")" && pwd)
host=$(cd "${3:-$scripts/../..}" && pwd)
plugin=${1:?Pass a plugin target name}
source_dir=${2:-.}
sdk="$PWD/host-build/plugin-sdk/OmniFile/Release"
args=(-DBUILD_TESTING=OFF)
if [[ "$plugin" == omnifile-leetcode ]]; then args=(-DBUILD_TESTING=ON); fi
suffix=

case "$FREEIDE_TARGET" in
    windows-x86_64)
        sdk=$(cygpath -m "$sdk")
        suffix=.exe
        if [[ "$plugin" == freeide-html-preview || "$plugin" == omnifile-svg || "$plugin" == omnifile-leetcode ]]; then
            args+=("-DCMAKE_TOOLCHAIN_FILE=$(cygpath -m "$VCPKG_INSTALLATION_ROOT")/scripts/buildsystems/vcpkg.cmake"
                   -DVCPKG_TARGET_TRIPLET=x64-windows-static-md)
        fi ;;
    linux-x86_64|linux-arm64)
        if [[ "$plugin" == freeide-git ]]; then
            # Verify the glibc field before supplying libgit2's feature check.
            printf '%s\n' '#include <sys/stat.h>' 'long mtime(struct stat *s) { return s->st_mtim.tv_nsec; }' |
                "$CC" -x c -fsyntax-only -
            args+=(-DHAVE_STRUCT_STAT_ST_MTIM=1)
        fi ;;
    macos-arm64|macos-x86_64) ;;
    *) echo "Unsupported plugin platform: $FREEIDE_TARGET" >&2; exit 2 ;;
esac

common=(-G Ninja -DCMAKE_BUILD_TYPE=Release "-DHUXERUI_HOME=$HUXERUI_HOME")
bash "$scripts/build_step.sh" cmake -S "$host" -B host-build "${common[@]}" \
    -DFREEIDE_ENABLE_DESKTOP_PLUGINS=ON -DFREEIDE_ENABLE_WEBVIEW=OFF
bash "$scripts/build_step.sh" cmake --build host-build --target OmniFile-plugin-sdk --parallel 2

bash "$scripts/build_step.sh" cmake -S "$source_dir" -B "plugin-build-$plugin" "${common[@]}" \
    "-DFREEIDE_PLUGIN_SDK=$sdk" "${args[@]}"
bash "$scripts/build_step.sh" cmake --build "plugin-build-$plugin" --target "$plugin-package" --parallel 2

if [[ "$plugin" == omnifile-leetcode ]]; then
    bash "$scripts/build_step.sh" cmake --build "plugin-build-$plugin" --target leetcode_tests --parallel 2
    ctest --test-dir "plugin-build-$plugin" --output-on-failure --no-tests=error
fi

output="$RUNNER_TEMP/freeide-plugins"
if [[ "$RUNNER_OS" == Windows ]]; then output=$(cygpath -u "$output"); fi
mkdir -p "$output"
package="plugin-build-$plugin/packages/$plugin/Release"
file="$output/$plugin-$FREEIDE_TARGET.hpk"
"$sdk/hpk$suffix" bundle "$package" --output "$file"
test -s "$file"
python "$scripts/verify_native.py" "$FREEIDE_TARGET" "$file"
cp "$sdk/LICENSE-Lib-PluginKit.txt" "$output/"
case "$plugin" in
    freeide-git)
        cp "plugin-build-$plugin"/_deps/hui_git-src/LICENSE "$output/LICENSE-Lib-Git.txt"
        cp "plugin-build-$plugin"/_deps/libgit2-src/COPYING "$output/COPYING-libgit2.txt" ;;
    freeide-markdown-preview) cp "$package/LICENSE-md4c.md" "$output/" ;;
    freeide-material-icon) cp "$source_dir/resources/raw/LICENSE" "$output/LICENSE-icons.txt" ;;
esac
