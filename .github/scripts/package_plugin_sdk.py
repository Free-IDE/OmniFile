"""Package the OmniFile plugin SDK from the CMake build used for the host app."""

import argparse
import json
from pathlib import Path
import re
import subprocess
from zipfile import ZIP_DEFLATED, ZipFile

from package_desktop import REPO_ROOT, read_app_version, require_file


TARGETS = {
    "windows-x86_64": ("windows-x86_64-msvc", "Release"),
}
SDK_FILES = (
    "cpp-abi.txt",
    "freeide_contract_identity.h",
    "freeide_editor.h",
    "freeide_editor_provider.h",
    "freeide_preview_actions.h",
    "freeide_command.h",
    "freeide_top_bar.h",
    "freeide_settings_ui.h",
    "settings-ui.md",
    "freeide_status_bar.h",
    "freeide_settings_page.h",
    "freeide_file_handler.h",
    "freeide_icon_theme.h",
    "freeide_theme.h",
    "freeide_i18n.h",
    "freeide_project.h",
    "freeide_side_panel.h",
    "freeide_tool_window.h",
    "freeide_tool_focus.h",
    "freeide_terminal_preferences.h",
    "huxerui/pluginkit.h",
    "huxerui/pluginkit/contract.h",
    "huxerui/pluginkit/detail/abi.h",
    "huxerui/pluginkit/detail/extension.h",
    "huxerui/pluginkit/detail/invocation.h",
    "huxerui/pluginkit/detail/remote_view.h",
    "huxerui/pluginkit/detail/streams.h",
    "huxerui/pluginkit/detail/wire.h",
    "huxerui/pluginkit/plugin.h",
    "PluginKit.cmake",
    "PluginKitHostTool.cmake",
    "hpk.sources",
    "THIRD_PARTY_NOTICES-hpk.txt",
    "LICENSE-Lib-PluginKit.txt",
)


def read_cmake_cache(path):
    text = path.read_text(encoding="utf-8")
    return dict(re.findall(r"^([^#/\s:][^:\n]*):[^=\n]+=(.*)$", text, re.MULTILINE))


def find_host_build(preview, platform, version):
    _, config = TARGETS[platform]
    caches = preview.glob(".huxerui/build/*/windows/release/CMakeCache.txt")
    matches = []
    for path in sorted(caches):
        cache = read_cmake_cache(path)
        if (cache.get("CMAKE_PROJECT_NAME") == "OmniFile"
                and cache.get("CMAKE_PROJECT_VERSION") == version
                and cache.get("CMAKE_BUILD_TYPE") == config
                and Path(cache.get("CMAKE_HOME_DIRECTORY", "")).resolve() == preview.resolve()
                and cache.get("HUXERUI_PACKAGE") == "ON"):
            matches.append((path.parent, cache))
    if len(matches) != 1:
        paths = [str(path) for path, _ in matches]
        raise RuntimeError(f"Expected one {platform} app build at {config}, found {paths}")
    return matches[0]


def read_metadata(sdk, platform, version, cache):
    target, config = TARGETS[platform]
    cpp_abi = require_file(sdk / "cpp-abi.txt").read_text(encoding="utf-8").strip()
    if not cpp_abi or len(cpp_abi.splitlines()) != 1:
        raise RuntimeError(f"Invalid C++ ABI stamp in {sdk}")

    cmake_version = Path(cache["HuxerUI_DIR"]) / "HuxerUIConfigVersion.cmake"
    package_version = re.search(r'^set\(PACKAGE_VERSION "([^"\n]+)"\)',
                                require_file(cmake_version).read_text(encoding="utf-8"), re.MULTILINE)
    if not package_version:
        raise RuntimeError(f"Could not read HuxerUI SDK version from {cmake_version}")

    metadata = {
        "schema": 1,
        "freeide_version": version,
        "target": target,
        "configuration": config,
        "cpp_abi": cpp_abi,
        "huxerui_version": package_version.group(1),
    }
    return metadata


def package_sdk(sdk, platform, version, cache, dist):
    files = SDK_FILES + ("hpk.exe",)
    inputs = {name: require_file(sdk / name) for name in files}
    with inputs["hpk.exe"].open("rb") as executable:
        if executable.read(2) != b"MZ":
            raise RuntimeError("The Windows plugin SDK requires the Windows prebuilt hpk.exe")
    fingerprint = inputs["hpk.sources"].read_text(encoding="utf-8").strip()
    if not re.fullmatch(r"[0-9a-f]{64}", fingerprint):
        raise RuntimeError("Invalid upstream hpk source fingerprint")
    for header in sorted((sdk / "huxerui").rglob("*.h")):
        inputs[header.relative_to(sdk).as_posix()] = require_file(header)
    inputs["LICENSE"] = require_file(REPO_ROOT / "LICENSE")
    metadata = read_metadata(sdk, platform, version, cache)

    dist.mkdir(parents=True, exist_ok=True)
    name = f"OmniFile-plugin-sdk-{version}-{platform}"
    archive = dist / f"{name}.zip"
    with ZipFile(archive, "w", compression=ZIP_DEFLATED) as sdk_zip:
        for member, path in sorted(inputs.items()):
            sdk_zip.write(path, f"{name}/{member}")
        sdk_zip.writestr(f"{name}/sdk.json", json.dumps(metadata, indent=2) + "\n")
    return archive


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("platform", choices=TARGETS)
    parser.add_argument("--dist", type=Path, default=REPO_ROOT / "dist")
    args = parser.parse_args()

    version = read_app_version()
    build_dir, cache = find_host_build(REPO_ROOT, args.platform, version)
    _, config = TARGETS[args.platform]
    print(f"Building OmniFile-plugin-sdk in {build_dir} ({config})", flush=True)
    subprocess.run([cache["CMAKE_COMMAND"], "--build", str(build_dir), "--config", config,
                    "--target", "OmniFile-plugin-sdk"], check=True)
    sdk = build_dir / "plugin-sdk" / "OmniFile" / config
    archive = package_sdk(sdk, args.platform, version, cache, args.dist)
    print(f"Packaged {archive} ({archive.stat().st_size} bytes)")


if __name__ == "__main__":
    main()
