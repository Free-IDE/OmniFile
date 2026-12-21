"""Build the OmniFile download site and signed Linux repositories."""

import argparse
import hashlib
import html
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
from urllib.parse import quote


STABLE_VERSION = re.compile(r"v(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)")
LABELS = {
    "windows-x86_64-setup.exe": "Windows x86_64 · EXE 安装包",
    "windows-x86_64.zip": "Windows x86_64 · 便携 ZIP",
    "linux-x86_64.tar.xz": "Linux x86_64 · 便携归档 (tar.xz)",
    "linux-x86_64.AppImage": "Linux x86_64 · AppImage",
    "linux-arm64.tar.xz": "Linux ARM64 · 便携归档 (tar.xz)",
    "linux-arm64.AppImage": "Linux ARM64 · AppImage",
    "linux-arm64.deb": "Debian / Ubuntu arm64 · deb",
    "linux-aarch64.rpm": "Fedora / RPM aarch64 · rpm",
    "macos-x86_64.dmg": "macOS Intel · DMG 镜像",
    "macos-x86_64.tar.xz": "macOS Intel · 归档 (tar.xz)",
    "linux-amd64.deb": "Debian / Ubuntu amd64 · deb",
    "linux-x86_64.rpm": "Fedora / RPM x86_64 · rpm",
    "macos-arm64.dmg": "macOS arm64 · DMG 镜像",
    "macos-arm64.tar.xz": "macOS arm64 · 归档 (tar.xz)",
}


def stable_releases(releases):
    selected = []
    tags = set()
    for release in releases:
        if release.get("draft") or release.get("prerelease"):
            continue
        tag = release["tag_name"]
        if not STABLE_VERSION.fullmatch(tag):
            continue
        if tag in tags:
            raise ValueError(f"Duplicate stable release: {tag}")
        tags.add(tag)
        selected.append(release)
    return sorted(selected, key=lambda item: tuple(map(int, item["tag_name"][1:].split("."))), reverse=True)


def parse_checksums(text):
    sums = {}
    for line in text.splitlines():
        match = re.fullmatch(r"([0-9a-f]{64})  ([A-Za-z0-9][A-Za-z0-9._+-]*)", line)
        if match is None or match[2] in sums:
            raise ValueError("Malformed or duplicate SHA256SUMS entry")
        sums[match[2]] = match[1]
    if not sums:
        raise ValueError("Empty SHA256SUMS")
    return sums


def verify_package(path, expected):
    if not path.is_file() or path.is_symlink() or path.stat().st_size == 0:
        raise ValueError(f"Missing, empty or symlinked release asset: {path}")
    with path.open("rb") as stream:
        digest = hashlib.file_digest(stream, "sha256").hexdigest()
    if digest != expected:
        raise ValueError(f"Release checksum mismatch: {path.name}")


def download_assets(repository, release, destination, names):
    command = ["gh", "release", "download", release["tag_name"], "--repo", repository, "--dir", str(destination)]
    for name in names:
        command += ["--pattern", name]
    subprocess.run(command, check=True)


def collect_releases(repository, releases, directory):
    """Download only repository packages; leave large portable binaries on Releases."""
    selected = stable_releases(releases)
    for release in selected:
        version = release["tag_name"][1:]
        assets = {asset["name"] for asset in release["assets"]}
        if len(assets) != len(release["assets"]):
            raise ValueError(f"Duplicate assets in {release['tag_name']}")
        # Keep original URLs and checksums for releases published before the rename.
        brands = {brand for brand in ("OmniFile", "FreeIDE")
                  if any(f"{brand}-{version}-{suffix}" in assets for suffix in LABELS)}
        if len(brands) > 1:
            raise ValueError(f"Mixed product names in release: {version}")
        brand = next(iter(brands), "OmniFile")
        expected = {f"{brand}-{version}-{suffix}" for suffix in LABELS}
        visible = sorted(assets & expected)
        if not visible:
            raise ValueError(f"Stable release has no recognized OmniFile assets: {version}")
        native = {f"{brand}-{version}-linux-amd64.deb", f"{brand}-{version}-linux-x86_64.rpm"}
        if assets & native and not native <= assets:
            raise ValueError(f"Incomplete deb/rpm release: {version}")
        if "SHA256SUMS" not in assets:
            raise ValueError(f"Missing SHA256SUMS for stable release: {version}")
        folder = directory / version
        folder.mkdir(parents=True)
        download_assets(repository, release, folder, ["SHA256SUMS", *sorted(assets & native)])
        sums = parse_checksums((folder / "SHA256SUMS").read_text(encoding="utf-8"))
        if not set(visible) <= sums.keys():
            raise ValueError(f"Release assets are missing checksums: {version}")
        for name in sorted(assets & native):
            verify_package(folder / name, sums[name])
        release["downloads"] = visible
    return selected


PLUGIN_LABELS = {
    "omnifile-leetcode.hpk": "LeetCode · 刷题、运行与提交",
    "freeide-git.hpk": "Git · 提交记录与差异对照",
    "freeide-markdown-preview.hpk": "Markdown · 实时预览",
    "freeide-html-preview.hpk": "HTML · 静态网页预览",
    "omnifile-svg.hpk": "SVG · 预览与配色",
    "freeide-material-icon.hpk": "Material · 文件图标",
    "everforest.hpk": "Everforest · 浅色与深色主题",
}


def plugin_downloads(repository, app_tag, releases):
    # A plugin-only revision keeps the original packages and checksums available.
    prefix = f"plugins-{app_tag}"
    public = {r["tag_name"]: r for r in releases if not r.get("draft") and not r.get("prerelease")}
    release = public.get(f"{prefix}-r2") or public.get(prefix)
    if not release:
        return ""
    tag = release["tag_name"]
    names = {a["name"] for a in release["assets"] if a["state"] == "uploaded" and a["size"] > 0}
    if not (set(PLUGIN_LABELS) | {"SHA256SUMS"}) <= names:
        raise ValueError(f"Incomplete plugin release: {tag}")
    root = f"https://github.com/{repository}/releases/download/{tag}"
    cards = []
    for name, title in PLUGIN_LABELS.items():
        legacy = tag == "plugins-v0.2.0" and name == "omnifile-leetcode.hpk"
        systems = "Linux、macOS" if legacy else "Windows、Linux、macOS"
        cards.append(f'<li><a href="{root}/{name}">{title}<span>{systems}</span></a></li>')
    return (f'<p>适用于 OmniFile {app_tag}。每个 HPK 包含所列系统的多个架构。'
            'Linux 和 macOS 支持 x86_64 与 ARM64，Windows 支持 x86_64。</p>'
            '<ul class="downloads">' + "".join(cards) + '</ul>'
            f'<p><a href="{root}/SHA256SUMS">插件 SHA256 校验清单</a> · '
            f'<a href="https://github.com/{repository}/releases/tag/{tag}">插件版本与许可</a></p>')


def render_site(repository, base_url, releases, output, fingerprint, plugins=""):
    source = Path(__file__).resolve().parents[2]
    shutil.copy2(source / "website" / "style.css", output / "style.css")
    shutil.copy2(source / "platform" / "web" / "favicon.svg", output / "icon.svg")
    shutil.copy2(source / "LICENSE", output / "LICENSE")
    shutil.copy2(source / "THIRD_PARTY_NOTICES", output / "THIRD_PARTY_NOTICES")

    template = (source / "website" / "index.html").read_text(encoding="utf-8")
    cards = []
    if releases:
        release = releases[0]
        version = release["tag_name"][1:]
        status = f"最新稳定版：v{version}。请先核对同一 Release 的 SHA256SUMS。"
        if release["downloads"][0].startswith("FreeIDE-"):
            status += " 此版本发布于更名前，下载文件和应用仍使用旧名称 FreeIDE。"
        order = list(LABELS)
        sorted_downloads = sorted(
            release["downloads"],
            key=lambda n: order.index(n.split("-", 2)[2]),
        )
        for name in sorted_downloads:
            label = LABELS[name.split("-", 2)[2]]
            url = f"https://github.com/{repository}/releases/download/v{version}/{quote(name)}"
            cards.append(
                f'<li><a href="{html.escape(url, quote=True)}">'
                f'{html.escape(label)}<span>{html.escape(name)}</span></a></li>'
            )
        downloads_html = '<ul class="downloads">\n' + "\n".join(cards) + "\n</ul>"
    else:
        status = "暂无公开的稳定 Release；请前往 Releases 页面查看预发布版本或 CI 构建产物。"
        downloads_html = ""

    installation = '<p>签名软件源暂未提供，可在下载区获取 Linux 安装包。</p>'
    if fingerprint:
        installation = (source / "website" / "repository-installation.html").read_text(encoding="utf-8")
        installation = (installation.replace("@BASE_URL@", html.escape(base_url.rstrip("/"), quote=True))
                        .replace("@FINGERPRINT@", html.escape(fingerprint)))
    rendered = (
        template
        .replace("@REPOSITORY@", html.escape(repository, quote=True))
        .replace("@STATUS@", html.escape(status))
        .replace("@DOWNLOADS@", downloads_html)
        .replace("@PLUGINS@", plugins)
        .replace("@REPOSITORY_INSTALLATION@", installation.rstrip())
    )
    (output / "index.html").write_text(rendered, encoding="utf-8")


def decode_release_pages(raw):
    # gh api --paginate emits one JSON array per page.
    decoder = json.JSONDecoder()
    releases = []
    raw = raw.lstrip()
    while raw:
        page, end = decoder.raw_decode(raw)
        if not isinstance(page, list):
            raise ValueError("Expected a GitHub Releases page")
        releases.extend(page)
        raw = raw[end:].lstrip()
    return releases


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--repository", required=True)
    parser.add_argument("--base-url", required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--downloads", type=Path, required=True)
    args = parser.parse_args()

    output = args.output.resolve()
    downloads = args.downloads.resolve()
    if output == downloads or output.is_relative_to(downloads) or downloads.is_relative_to(output):
        parser.error("--output and --downloads must be separate directories")

    if output.exists():
        shutil.rmtree(output)
    output.mkdir(parents=True)
    if downloads.exists():
        shutil.rmtree(downloads)
    downloads.mkdir(parents=True)

    raw_releases = subprocess.check_output(
        ["gh", "api", f"repos/{args.repository}/releases", "--paginate"],
        text=True,
    )
    releases_json = decode_release_pages(raw_releases)
    selected = collect_releases(args.repository, releases_json, downloads)

    fingerprint = os.environ.get("REPOSITORY_GPG_FINGERPRINT", "").strip().upper()
    has_native_packages = any(downloads.glob("*/*.deb"))
    if fingerprint and has_native_packages:
        repo_script = Path(__file__).resolve().parent / "build_repositories.py"
        subprocess.run(
            [
                "python3",
                str(repo_script),
                "--input", str(downloads),
                "--output", str(output),
                "--base-url", args.base_url,
            ],
            check=True,
        )
    else:
        print("::notice::Signed repositories require a signing key and stable Linux packages.")
    plugins = plugin_downloads(args.repository, selected[0]["tag_name"], releases_json) if selected else ""
    render_site(args.repository, args.base_url, selected, output, fingerprint if has_native_packages else "", plugins)


if __name__ == "__main__":
    main()
