"""Unit tests for OmniFile release, Pages, and Linux repository helper scripts."""

from html.parser import HTMLParser
import io
from pathlib import Path
import shutil
import stat
import subprocess
import sys
import tarfile
import tempfile
import unittest
from xml.sax.saxutils import escape
from unittest.mock import patch

SCRIPTS_DIR = Path(__file__).resolve().parents[1] / ".github" / "scripts"
sys.path.insert(0, str(SCRIPTS_DIR))

import build_pages  # noqa: E402
import build_repositories  # noqa: E402
import package_desktop  # noqa: E402


class ReleaseScriptsTest(unittest.TestCase):
    def test_read_app_version_matches_preview_cmake(self):
        version = package_desktop.read_app_version()
        self.assertRegex(version, r"^[0-9]+\.[0-9]+\.[0-9]+$")

    def test_package_versions_formatting(self):
        deb_v, rpm_v, rpm_rel = build_repositories.package_versions("0.1.0")
        self.assertEqual((deb_v, rpm_v, rpm_rel), ("0.1.0-1", "0.1.0", "1"))

        deb_pre, rpm_pre, rpm_rel_pre = build_repositories.package_versions("1.2.3-rc.1")
        self.assertEqual((deb_pre, rpm_pre, rpm_rel_pre), ("1.2.3~rc.1-1", "1.2.3~rc.1", "1"))

    def payload(self):
        member = build_repositories.PayloadMember
        return [member("/usr/lib/freeide/bin/OmniFile", stat.S_IFREG | 0o755, 7),
                member("/usr/lib/freeide/bin/OmniFile.resources/huxerui/resources.bin", stat.S_IFREG | 0o644, 9)]

    def test_check_payload_paths_requires_exact_regular_payload(self):
        member = build_repositories.PayloadMember
        binary, resources = self.payload()
        build_repositories.check_payload_paths(self.payload(), "test.deb")
        invalid = [
            [member("/usr/bin/../OmniFile", binary.mode, 7), resources],
            [member("/usr/bin/OmniFile", binary.mode, 7), resources],
            [binary, member("/unrelated/resources.bin", resources.mode, 9)],
            [member(binary.name, stat.S_IFREG | 0o644, 7), resources],
            [member(binary.name, binary.mode, 0), resources],
            [binary, member(resources.name, resources.mode, 0)],
            [member(binary.name, stat.S_IFLNK | 0o777, 0, "/bin/sh"), resources],
            [binary, member(resources.name, stat.S_IFLNK | 0o777, 0, binary.name)],
            [binary, resources, member("/dev/fixture", stat.S_IFCHR | 0o600, 0)],
            [binary, resources, binary],
            [binary, resources, member("/usr/lib/freeide", stat.S_IFREG | 0o644, 1)],
        ]
        for members in invalid:
            with self.subTest(members=members), self.assertRaises(RuntimeError):
                build_repositories.check_payload_paths(members, "test.deb")

    def test_check_payload_links_stay_in_package(self):
        member = build_repositories.PayloadMember
        for target in ("../lib/freeide/bin/OmniFile", "/usr/lib/freeide/bin/OmniFile"):
            build_repositories.check_payload_paths(
                self.payload() + [member("/usr/bin/freeide", stat.S_IFLNK | 0o777, 0, target)], "test.deb")
        build_repositories.check_payload_paths(
            self.payload() + [member("/usr/bin/freeide", stat.S_IFREG | 0o755, 0,
                                     "./usr/lib/freeide/bin/OmniFile", True)], "test.deb")
        for target in ("../../../etc/passwd", "/etc/passwd", "freeide", "bad\nname"):
            with self.subTest(target=target), self.assertRaises(RuntimeError):
                build_repositories.check_payload_paths(
                    self.payload() + [member("/usr/bin/freeide", stat.S_IFLNK | 0o777, 0, target)], "test.deb")
        with self.assertRaisesRegex(RuntimeError, "traverses a non-directory"):
            build_repositories.check_payload_paths(self.payload() + [
                member("/alias", stat.S_IFLNK | 0o777, 0, "/usr"),
                member("/link", stat.S_IFLNK | 0o777, 0, "/alias/../usr/lib/freeide/bin/OmniFile")], "test.deb")
        with self.assertRaisesRegex(RuntimeError, "non-directory parent"):
            build_repositories.check_payload_paths(self.payload() + [
                member("/alias", stat.S_IFLNK | 0o777, 0, "/usr"),
                member("/alias/file", stat.S_IFREG | 0o644, 1)], "test.deb")

    def test_archive_path_normalization_rejects_traversal(self):
        for name in ("../etc/passwd", "./../etc/passwd", "/etc/passwd", "././../etc/passwd", "", "./bad\nname"):
            with self.subTest(name=name), self.assertRaises(RuntimeError):
                build_repositories.payload_path(name, "test.deb", archive=True)
        self.assertEqual(build_repositories.payload_path("./usr/lib/freeide", "test.deb", archive=True),
                         "/usr/lib/freeide")

    @unittest.skipUnless(shutil.which("dpkg-deb"), "dpkg-deb required")
    def test_validate_actual_tiny_deb_archives_without_extraction(self):
        # Assemble ar/tar directly so even unsafe names survive into the test.
        def ar_member(name, data):
            header = f"{name + '/':<16}{0:<12}{0:<6}{0:<6}{'100644':<8}{len(data):<10}`\n".encode()
            return header + data + (b"\n" if len(data) % 2 else b"")

        def make_tar(members):
            output = io.BytesIO()
            with tarfile.open(fileobj=output, mode="w:gz") as archive:
                for member in members:
                    item = tarfile.TarInfo(member.name)
                    item.mode = member.mode & 0o7777
                    item.type = tarfile.SYMTYPE if stat.S_ISLNK(member.mode) else tarfile.REGTYPE
                    item.linkname = member.link
                    item.size = 0 if member.link else member.size
                    archive.addfile(item, io.BytesIO(b"x" * item.size) if item.size else None)
            return output.getvalue()

        control = b"Package: freeide\nVersion: 0.1.0-1\nArchitecture: amd64\nMaintainer: Test <test@example.invalid>\nDescription: Inert test fixture\n"
        member = build_repositories.PayloadMember
        control_tar = io.BytesIO()
        with tarfile.open(fileobj=control_tar, mode="w:gz") as archive:
            item = tarfile.TarInfo("./control")
            item.size = len(control)
            archive.addfile(item, io.BytesIO(control))
        binary, resources = self.payload()
        cases = [
            (self.payload(), True),
            ([binary, resources, member("../etc/passwd", stat.S_IFREG | 0o644, 1)], False),
            ([member(binary.name, stat.S_IFLNK | 0o777, 0, "/etc/passwd"), resources], False),
            ([binary, member("/other/resources.bin", resources.mode, 9)], False),
        ]
        with tempfile.TemporaryDirectory() as tmp:
            for index, (members, valid) in enumerate(cases):
                converted = [member("." + m.name if m.name.startswith("/") else m.name,
                                    m.mode, m.size, m.link) for m in members]
                path = Path(tmp) / f"fixture-{index}.deb"
                path.write_bytes(b"!<arch>\n" + ar_member("debian-binary", b"2.0\n")
                                 + ar_member("control.tar.gz", control_tar.getvalue())
                                 + ar_member("data.tar.gz", make_tar(converted)))
                with self.subTest(index=index):
                    if valid:
                        build_repositories.validate_deb(path, "0.1.0")
                    else:
                        with self.assertRaises(RuntimeError):
                            build_repositories.validate_deb(path, "0.1.0")
            path.write_bytes(path.read_bytes()[:-80])
            with self.assertRaises((RuntimeError, subprocess.CalledProcessError)):
                build_repositories.validate_deb(path, "0.1.0")

    def test_rpm_metadata_types_and_malformed_listing(self):
        identity = "freeide\tx86_64\t0.1.0\t1"
        path = Path("fixture.rpm")

        def listing(members):
            return "<files>" + "".join(
                f"<file><string>{escape(m.name)}</string><integer>{m.mode}</integer>"
                f"<integer>{m.size}</integer><string>{escape(m.link)}</string></file>" for m in members) + "</files>"

        with patch.object(build_repositories, "text", side_effect=[identity, listing(self.payload())]):
            build_repositories.validate_rpm(path, "0.1.0")
        for malformed in ("/usr/lib/freeide/bin/OmniFile\n", "<files><file><string>/x</string></file></files>",
                          "<files><file>", listing([self.payload()[0]])):
            with self.subTest(malformed=malformed), patch.object(build_repositories, "text", side_effect=[identity, malformed]):
                with self.assertRaises(RuntimeError):
                    build_repositories.validate_rpm(path, "0.1.0")
        binary, resources = self.payload()
        symlink = build_repositories.PayloadMember(binary.name, stat.S_IFLNK | 0o777, 0, resources.name)
        with patch.object(build_repositories, "text", side_effect=[identity, listing([symlink, resources])]):
            with self.assertRaises(RuntimeError):
                build_repositories.validate_rpm(path, "0.1.0")

    def test_stable_releases_filters_and_sorts(self):
        releases = [
            {"tag_name": "v0.1.0-rc.1", "draft": False, "prerelease": True},
            {"tag_name": "v0.2.0", "draft": True, "prerelease": False},
            {"tag_name": "v0.1.0", "draft": False, "prerelease": False},
            {"tag_name": "v0.3.0", "draft": False, "prerelease": False},
        ]
        selected = build_pages.stable_releases(releases)
        self.assertEqual([r["tag_name"] for r in selected], ["v0.3.0", "v0.1.0"])

    def test_decode_multiple_release_pages(self):
        self.assertEqual(build_pages.decode_release_pages('[{"tag_name":"v0.2.0"}]\n[{"tag_name":"v0.1.0"}]'),
                         [{"tag_name": "v0.2.0"}, {"tag_name": "v0.1.0"}])

    def test_repositories_reject_package_identity_mismatch(self):
        deb = Path("OmniFile-0.1.0-linux-amd64.deb")
        with patch.object(build_repositories, "text", return_value="Package: other\nArchitecture: amd64\nVersion: 0.1.0-1\n"):
            with self.assertRaisesRegex(RuntimeError, "Unexpected deb name"):
                build_repositories.validate_deb(deb, "0.1.0")
        rpm = Path("OmniFile-0.1.0-linux-x86_64.rpm")
        with patch.object(build_repositories, "text", return_value="freeide\tx86_64\t0.2.0\t1"):
            with self.assertRaisesRegex(RuntimeError, "Unexpected rpm name"):
                build_repositories.validate_rpm(rpm, "0.1.0")

    def test_render_site_with_signed_repositories(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            fingerprint = "A" * 40
            build_pages.render_site("Free-IDE/OmniFile", "https://free-ide.github.io/OmniFile", [], out, fingerprint)
            html_text = (out / "index.html").read_text(encoding="utf-8")
            self.assertIn(fingerprint, html_text)
            self.assertIn("https://free-ide.github.io/OmniFile/apt/freeide.asc", html_text)
            self.assertIn('href="rpm/freeide.repo"', html_text)
            self.assertIn("Types: deb", html_text)
            self.assertIn("Signed-By:", html_text)
            self.assertIn("--show-keys --with-colons", html_text)

            class CodeBlocks(HTMLParser):
                def __init__(self):
                    super().__init__()
                    self.in_code = False
                    self.blocks = []

                def handle_starttag(self, tag, attrs):
                    if tag == "code":
                        self.in_code = True
                        self.blocks.append("")

                def handle_endtag(self, tag):
                    if tag == "code":
                        self.in_code = False

                def handle_data(self, data):
                    if self.in_code:
                        self.blocks[-1] += data

            parser = CodeBlocks()
            parser.feed(html_text)
            apt_snippet = next(block for block in parser.blocks if "Types: deb" in block)
            subprocess.run(["bash", "-n"], input=apt_snippet, text=True, check=True, capture_output=True)

    def test_preserve_historical_downloads_and_payload_identity(self):
        for brand in ("FreeIDE", "OmniFile"):
            with self.subTest(brand=brand), tempfile.TemporaryDirectory() as tmp:
                out = Path(tmp)
                asset = f"{brand}-0.2.0-linux-arm64.AppImage"
                release = {"tag_name": "v0.2.0", "assets": [{"name": asset}, {"name": "SHA256SUMS"}]}

                def download(repo, item, folder, names):
                    self.assertEqual(names, ["SHA256SUMS"])
                    (folder / "SHA256SUMS").write_text("0" * 64 + "  " + asset + "\n")

                with patch.object(build_pages, "download_assets", side_effect=download):
                    releases = build_pages.collect_releases("Free-IDE/OmniFile", [release], out)
                build_pages.render_site("Free-IDE/OmniFile", "", releases, out, "")
                page = (out / "index.html").read_text()
                self.assertIn("/releases/download/v0.2.0/" + asset, page)
                self.assertIn("Universal File Viewer", page)
                self.assertEqual("发布于更名前" in page, brand == "FreeIDE")
                package = f"{brand}-0.2.0-linux-amd64.deb"
                members = [build_repositories.PayloadMember(m.name.replace("OmniFile", brand), m.mode, m.size)
                           for m in self.payload()]
                build_repositories.check_payload_paths(members, package)
                if brand == "FreeIDE":
                    with self.assertRaises(RuntimeError):
                        build_repositories.check_payload_paths([members[0], self.payload()[1]], package)

    def test_plugins_require_matching_public_complete_desktop_release(self):
        tag = "v0.2.0"
        repo = "Free-IDE/OmniFile"
        assets = [{"name": name, "size": 100, "state": "uploaded"}
                  for name in [*build_pages.PLUGIN_LABELS, "SHA256SUMS"]]
        release = {"tag_name": "plugins-v0.2.0", "assets": assets}
        links = build_pages.plugin_downloads(repo, tag, [release])
        self.assertEqual(links.count('.hpk"'), 7)
        self.assertIn('omnifile-leetcode.hpk">LeetCode · 刷题、运行与提交<span>Linux、macOS</span>', links)
        for change in ({"draft": True}, {"prerelease": True}, {"tag_name": "plugins-v0.1.0"}):
            self.assertEqual(build_pages.plugin_downloads(repo, tag, [release | change]), "")
        revision = release | {"tag_name": "plugins-v0.2.0-r2"}
        for candidates in ([release, revision], [revision, release]):
            updated = build_pages.plugin_downloads(repo, tag, candidates)
            self.assertEqual(updated.count("<span>Windows、Linux、macOS</span>"), 7)
            self.assertEqual(updated.count("/download/plugins-v0.2.0-r2/"), 8)
        for flag in ("draft", "prerelease"):
            self.assertEqual(build_pages.plugin_downloads(repo, tag, [revision | {flag: True}, release]), links)
        with self.assertRaisesRegex(ValueError, "Incomplete plugin release"):
            build_pages.plugin_downloads(repo, tag, [release, revision | {"assets": assets[1:]}])
        assets[-1]["size"] = 0
        with self.assertRaisesRegex(ValueError, "Incomplete plugin release"):
            build_pages.plugin_downloads(repo, tag, [release])

    def test_render_site_empty_releases(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            build_pages.render_site(
                "Free-IDE/OmniFile",
                "https://free-ide.github.io/OmniFile",
                [],
                out,
                "",
            )
            html_text = (out / "index.html").read_text(encoding="utf-8")
            self.assertIn("OmniFile", html_text)
            self.assertNotIn("apt/freeide.asc", html_text)
            self.assertNotIn("rpm/freeide.repo", html_text)
            self.assertTrue((out / "style.css").is_file())
            self.assertTrue((out / "icon.svg").is_file())
            self.assertTrue((out / "LICENSE").is_file())
            self.assertTrue((out / "THIRD_PARTY_NOTICES").is_file())


if __name__ == "__main__":
    unittest.main()
