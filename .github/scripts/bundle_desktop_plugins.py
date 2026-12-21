"""Validate single-platform build outputs and combine them using upstream hpk."""

import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import sys
from zipfile import ZipFile

from verify_native import verify_plugin

TARGETS = {
    'linux-x86_64': 'linux-x86_64-gnu',
    'linux-arm64': 'linux-aarch64-gnu',
    'windows-x86_64': 'windows-x86_64-msvc',
    'macos-x86_64': 'macos-x86_64',
    'macos-arm64': 'macos-arm64',
}
PLUGINS = {
    'omnifile-leetcode': 'omnifile.leetcode',
    'everforest': 'omnifile.theme.everforest',
    'omnifile-svg': 'omnifile.svg',
    'freeide-git': 'freeide.git',
    'freeide-markdown-preview': 'freeide.markdown-preview',
    'freeide-material-icon': 'freeide.material_icon',
    'freeide-html-preview': 'freeide.html-preview',
}


def inspect(path, plugin_id, expected):
    with ZipFile(path) as archive:
        manifest = json.loads(archive.read('bundle.json'))
        if (manifest['schema_version'] != 1 or manifest['id'] != plugin_id
                or set(manifest['targets']) != set(expected)):
            raise ValueError(f'Unexpected bundle identity or target set in {path}')
        for target in expected:
            payload = json.loads(archive.read(f'targets/{target}/plugin.json'))
            if (payload['id'] != plugin_id or payload['target'] != target
                    or payload['version'] != manifest['version'] or not payload['cpp_abi']):
                raise ValueError(f'Invalid payload in {path} for {target}')
        return manifest


def bundle(tool, inputs, output):
    output.mkdir()
    for name, plugin_id in PLUGINS.items():
        parts = []
        digests = {}
        for platform, target in TARGETS.items():
            if name == 'omnifile-leetcode' and platform == 'windows-x86_64':
                continue
            part = inputs / f'official-plugins-{platform}' / f'{name}-{platform}.hpk'
            verify_plugin(platform, part)
            digests.update(inspect(part, plugin_id, [target])['targets'])
            parts.append(part)
        result = output / f'{name}.hpk'
        subprocess.run([tool, 'bundle', *parts, '--output', result], check=True)
        combined = inspect(result, plugin_id, digests)
        if combined['targets'] != digests:
            raise ValueError(f'Payload digest changed in {result}')
        print(f"{name} {combined['version']} ({len(parts)} targets)")

    shutil.copy('LICENSE', output)
    for filename in ('LICENSE-Lib-PluginKit.txt', 'LICENSE-Lib-Git.txt', 'COPYING-libgit2.txt',
                     'LICENSE-md4c.md', 'LICENSE-icons.txt'):
        shutil.copy(inputs / 'official-plugins-linux-x86_64' / filename, output)
    lines = []
    for path in sorted(output.iterdir()):
        if not path.stat().st_size:
            raise ValueError(f'Empty release asset: {path}')
        lines.append(f'{hashlib.sha256(path.read_bytes()).hexdigest()}  {path.name}\n')
    (output / 'SHA256SUMS').write_text(''.join(lines), encoding='ascii')


if __name__ == '__main__':
    bundle(Path(sys.argv[1]), Path(sys.argv[2]), Path(sys.argv[3]))
