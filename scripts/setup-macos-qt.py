"""Install the official Qt 6.12.1 universal SDK used by macOS release runners."""
import hashlib
from pathlib import Path
import shutil
import subprocess
import sys
import urllib.request

prefix = Path(sys.argv[1]).resolve()
if shutil.disk_usage(prefix.parent).free < 8 * 1024**3:
    raise RuntimeError('The Qt SDK and native build need at least 8 GiB free')
repository = 'https://download.qt.io/online/qtsdkrepository/mac_x64/desktop/qt6_6121/qt6_6121/'
archives = prefix.parent / 'qt-sdk-archives'
archives.mkdir(exist_ok=True)
prefix.mkdir(exist_ok=False)
for module in ['qtbase', 'qtdeclarative', 'qtsvg', 'qtimageformats']:
    package = 'qt.qt6.6121.' + ('addons.qtimageformats.' if module == 'qtimageformats' else '') + 'clang_64'
    name = '6.12.1-0-202611180803' + module + '-MacOS-MacOS_26-Clang-MacOS-MacOS_26-X86_64-ARM64.7z'
    url = repository + package + '/' + name
    expected = urllib.request.urlopen(url + '.sha1', timeout=60).read().decode().split()[0]
    if len(expected) != 40 or any(c not in '0123456789abcdefABCDEF' for c in expected):
        raise ValueError('Invalid Qt checksum')
    archive = archives / name
    if not archive.exists():
        with urllib.request.urlopen(url, timeout=60) as source, archive.open('wb') as output:
            count = 0
            while data := source.read(1024 * 1024):
                count += len(data)
                if count > 512 * 1024**2:
                    raise ValueError('Qt SDK archive exceeds its expected bound')
                output.write(data)
    with archive.open('rb') as stream:
        if hashlib.file_digest(stream, 'sha1').hexdigest() != expected.lower():
            raise ValueError('Qt SDK hash mismatch: ' + name)
    # The launcher persists JSON and does not use Qt SQL drivers or their external databases.
    subprocess.run(['7zz', 'x', '-y', '-bd', '-xr!*.dSYM', '-xr!sqldrivers', '-o' + str(prefix), str(archive)], check=True, stdout=subprocess.DEVNULL)
    print('Verified and installed ' + module, flush=True)

configs = list(prefix.rglob('Qt6Config.cmake'))
if len(configs) != 1:
    raise RuntimeError('Unexpected Qt SDK layout')
installed = configs[0].parents[3]
import os
if os.environ.get('GITHUB_ENV'):
    with open(os.environ['GITHUB_ENV'], 'a', encoding='utf-8') as stream:
        stream.write('QT_PREFIX=' + str(installed) + '\n')
print('Qt SDK prefix: ' + str(installed))
