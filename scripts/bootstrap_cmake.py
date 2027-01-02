#!/usr/bin/env python3
"""Use the same verified Kitware tools for developer builds, CI and packaging."""
import argparse
import json
import os
from pathlib import Path
import platform
import subprocess
import sys
import tarfile
import tempfile
import zipfile

from locked_download import cached_download, sha

ROOT = Path(__file__).resolve().parents[1]
VERSION = '4.5.2'


def host_target():
    hosts = {'Windows': 'windows', 'Linux': 'linux', 'Darwin': 'macos'}
    archs = {'amd64': 'x64', 'x86_64': 'x64', 'aarch64': 'arm64', 'arm64': 'arm64'}
    return hosts[platform.system()], archs[platform.machine().lower()]


def pin(host, arch):
    if host == 'windows':
        tools = json.loads((ROOT / 'deps.lock.json').read_text(encoding='utf-8'))['windows_alpha_tools']
        entry = (tools['arm64'] if arch == 'arm64' else tools)['cmake']
    else:
        tools = json.loads((ROOT / 'scripts/posix-tools.json').read_text(encoding='utf-8'))
        entry = tools[host + '-' + arch]['cmake']
    if not entry['url'].startswith(f'https://github.com/Kitware/CMake/releases/download/v{VERSION}/cmake-{VERSION}-'):
        raise ValueError('Unexpected CMake pin')
    return entry


def ensure_cmake(cache=None):
    host, arch = host_target()
    entry = pin(host, arch)
    cache = cache or ROOT / ('out/dependencies' if host == 'windows' else 'out/dependencies/posix-tools')
    prefix = Path(entry['url']).name.removesuffix('.zip').removesuffix('.tar.gz')
    dest = cache / 'toolchains' / prefix
    binary = Path('CMake.app/Contents/bin' if host == 'macos' else 'bin')
    suffix = '.exe' if host == 'windows' else ''

    def receipt(base):
        return ' '.join([entry['sha256']] + [sha(base / binary / (name + suffix)) for name in ('cmake', 'ctest')])

    if not dest.exists():
        archive = cached_download(entry, cache)
        dest.parent.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(dir=dest.parent) as tmp:
            if host == 'windows':
                with zipfile.ZipFile(archive) as bundle:
                    # The temporary staging path can exceed MAX_PATH even when
                    # the final installation fits. Keep long-path handling local.
                    target = str(Path(tmp).resolve())
                    if target.startswith('\\\\'):
                        target = 'UNC' + target[1:]
                    bundle.extractall('\\\\?\\' + target)
            else:
                with tarfile.open(archive, 'r:gz') as bundle:
                    bundle.extractall(tmp, filter='data')
            staged = Path(tmp) / prefix
            (staged / '.kitware-sha256').write_text(receipt(staged), encoding='ascii')
            try:
                staged.rename(dest)
            except OSError:
                if not dest.is_dir():
                    raise
    if (dest / '.kitware-sha256').read_text(encoding='ascii') != receipt(dest):
        raise ValueError(f'Invalid CMake installation at {dest}')
    directory = dest / binary
    for name in ('cmake', 'ctest'):
        output = subprocess.check_output([directory / (name + suffix), '--version'], text=True, timeout=15)
        if output.splitlines()[0] != f'{name} version {VERSION}':
            raise ValueError(f'Unexpected {name} version at {directory}')
    return directory


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--github-path', action='store_true')
    parser.add_argument('tool', nargs='?', choices=('cmake', 'ctest'))
    parser.add_argument('args', nargs=argparse.REMAINDER)
    args = parser.parse_args()
    directory = ensure_cmake()
    if args.github_path:
        with open(os.environ['GITHUB_PATH'], 'a', encoding='utf-8') as paths:
            print(directory, file=paths)
        # Enter-VsDevShell prepends its own CMake to PATH.
        with open(os.environ['GITHUB_ENV'], 'a', encoding='utf-8') as env:
            print(f'PS2N_CMAKE_BIN={directory}', file=env)
    if args.tool:
        tool = args.tool + ('.exe' if os.name == 'nt' else '')
        sys.exit(subprocess.call([directory / tool, *args.args]))
    print(directory)
