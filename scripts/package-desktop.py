#!/usr/bin/env python3
"""Stage the native desktop alpha from a Release build; never publish it."""
import argparse
import hashlib
import json
import os
import platform
import gzip
import stat
from pathlib import Path
import re
import shlex
import shutil
import subprocess
import tarfile
import tempfile
import sys
import zipfile

from locked_download import cached_download, sha

ROOT = Path(__file__).resolve().parents[1]
HEADERS = {'.h', '.hpp', '.hh', '.hxx', '.inc', '.inl'}


def copy(source, destination):
    destination.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(source, destination)


def run(args, **kwargs):
    return subprocess.check_output([str(x) for x in args], text=True, encoding='utf-8', errors='replace', **kwargs)


def cache_values(build):
    values = {}
    for line in (build / 'CMakeCache.txt').read_text(encoding='utf-8').splitlines():
        match = re.match(r'([^/#][^:]*):[^=]+=(.*)', line)
        if match:
            values[match[1]] = match[2]
    return values


def target_model(build, name):
    reply = build / '.cmake/api/v1/reply'
    index = json.loads(max(reply.glob('index-*.json'), key=lambda p: p.stat().st_mtime_ns).read_text(encoding='utf-8'))
    model = json.loads((reply / index['reply']['codemodel-v2']['jsonFile']).read_text(encoding='utf-8'))
    config = next(c for c in model['configurations'] if c['name'] == 'Release')
    target = next(t for t in config['targets'] if t['name'] == name)
    return json.loads((reply / target['jsonFile']).read_text(encoding='utf-8'))


def cmake_quote(value):
    if ';' in value or '\n' in value or ']==]' in value:
        raise ValueError('Unsupported CMake argument in SDK contract')
    return '[==[' + value + ']==]'


def abi_identity(files, minimum_msvc):
    contract = str(minimum_msvc) + '\n' + '\n'.join(name + ':' + digest for name, digest in sorted(files.items())
                                                  if not name.startswith('lib/'))
    return hashlib.sha256(contract.encode('utf-8')).hexdigest()


def is_windows_clang(contract, architecture):
    # The pinned LLVM clang++ (GNU driver) on the MSVC ABI, for the target architecture.
    clang = re.search(r'set\(CMAKE_CXX_COMPILER_ID\s+"?Clang"?\)', contract) and \
        re.search(r'set\(CMAKE_CXX_COMPILER_FRONTEND_VARIANT\s+"?GNU"?\)', contract) and \
        re.search(r'set\(CMAKE_CXX_SIMULATE_ID\s+"?MSVC"?\)', contract)
    return bool(clang) and bool(re.search(r'set\(CMAKE_CXX_COMPILER_ARCHITECTURE_ID\s+"?' + architecture + r'"?\)', contract))


def msvc_toolset(architecture):
    """cl.exe's place in the MSVC toolset of the developer environment packaging runs in: clang compiles against its
    STL and CRT, and the CRT redistributables, dumpbin and Microsoft notices come from it."""
    tools = os.environ.get('VCToolsInstallDir')
    if not tools:
        raise ValueError('Package from the MSVC developer environment (VCToolsInstallDir is unset)')
    return Path(tools) / 'bin' / ('Host' + architecture) / architecture / 'cl.exe'


def link_items(words):
    tokens = iter(words)
    def take():
        word = next(tokens).strip().strip('"')
        if word == '-Xlinker':
            try:
                return next(tokens).strip().strip('"')
            except StopIteration:
                raise ValueError('Incomplete native link escape: -Xlinker') from None
        return word
    while True:
        try:
            word = take()
        except StopIteration:
            return
        if word in {'-framework', '-weak_framework', '-force_load'}:
            try:
                argument = take()
            except StopIteration:
                raise ValueError('Incomplete native link option: ' + word) from None
            yield (argument, True) if word == '-force_load' else (word + ' ' + argument, False)
        elif word.startswith('/WHOLEARCHIVE:'):
            yield word[len('/WHOLEARCHIVE:'):].strip('"'), True
        else:
            yield word, False


def stage_achievements(cache, sdk, target_platform='windows-x64'):
    library = 'lib/NativeAchievements.lib' if target_platform.startswith('windows-') else 'lib/libNativeAchievements.a'
    # Copy only the runtime development files. The Qt adapter is linked into the launcher.
    prefix = cache.get('NativeAchievements_DIR')
    if not prefix or not Path(prefix).is_absolute():
        raise ValueError('Desktop packages require a configured NativeAchievements SDK')
    for name in ('NativeAchievementsConfig.cmake', 'cmake/NativeAchievementsTargets.cmake',
                 'cmake/NativeAchievementsTargets-release.cmake', library,
                 'native_achievements.hpp', 'LICENSE-rcheevos.txt', 'LICENSE-native-achievements.txt'):
        copy(Path(prefix) / name, sdk / 'achievements' / name)


def emit_sdk(build, destination, cache, target_platform="windows-x64"):
    sdk = destination / 'sdk'
    stage_achievements(cache, sdk, target_platform)
    probe = target_model(build, 'ps2n-sdk-probe')
    includes = probe['compileGroups'][0]['includes']
    # Keep relative header relationships inside each verified source tree.
    def mapped(path):
        path = Path(path).resolve()
        if path.is_relative_to(build):
            relative = path.relative_to(build)
            if any(p in {'games', 'ee-aot', 'iop-aot'} for p in relative.parts):
                raise ValueError('Content-derived SDK dependency: ' + str(path))
            return sdk / 'build-headers' / relative
        if path.is_relative_to(ROOT):
            return sdk / path.relative_to(ROOT)
        raise ValueError('SDK header is outside the verified source/build trees: ' + str(path))

    package_includes = []
    for entry in includes:
        path = Path(entry['path'])
        if not path.resolve().is_relative_to(ROOT):
            # Native system headers come from the installed FFmpeg/toolchain, not the builder's paths.
            continue
        target = mapped(path)
        package_includes.append('${CMAKE_CURRENT_LIST_DIR}/' + target.relative_to(sdk).as_posix())
        for file in path.rglob('*'):
            if file.is_file() and file.suffix.lower() in HEADERS and '.git' not in file.parts:
                copy(file, target / file.relative_to(path))
    for relative in ['include', 'src/host', 'tools', 'external/ps2recomp/ps2xRuntime/src/lib',
                     'external/ps2recomp/ps2xIOP/src']:
        for file in (ROOT / relative).rglob('*'):
            if file.is_file() and file.suffix.lower() in HEADERS:
                copy(file, sdk / file.relative_to(ROOT))
    for relative in ['tools/ps2n_game_main.cpp', 'tools/ps2n_hw_watch.cpp', 'tools/ps2n_vu_bench.cpp',
                     'scripts/verify-package.py', 'scripts/setup-windows.ps1', 'scripts/setup-llvm.ps1', 'cmake/InstallLLVM.cmake',
                     'tests/sdk_package_probe.cpp', 'external/ps2recomp/ps2xTest/src/test_function_table.cpp',
                     'cmake/PS2NativeGame.cmake', 'cmake/PreparedContent.cmake',
                     'external/ps2recomp/ps2xRuntime/cmake/PS2EEAot.cmake',
                     'external/ps2recomp/ps2xRuntime/cmake/ReleaseMode.cmake',
                     'external/ps2recomp/ps2xIOP/cmake/PS2IOPAot.cmake',
                     'external/ps2recomp/ps2xIOP/tools/iop_aot.py']:
        copy(ROOT / relative, sdk / relative)
    copy(ROOT / 'scripts/package-msvc.cmd', sdk / 'msvc.cmd')
    copy(ROOT / 'cmake/templates/PortableSDK.cmake', sdk / 'CMakeLists.txt')
    libraries = []
    content = None
    fragments = [word for fragment in probe['link']['commandFragments'] if fragment['role'] == 'libraries'
                 for word in shlex.split(fragment['fragment'], posix=not target_platform.startswith('windows-'))]
    for name, whole in link_items(fragments):
        if target_platform.startswith('windows-') and re.fullmatch(r'-l[A-Za-z0-9_.-]+', name):
            # The clang driver names Windows system libraries -lkernel32 or -lkernel32.lib; keep one spelling.
            name = name[2:].removesuffix('.lib') + '.lib'
        if name.startswith(('-framework ', '-weak_framework ')):
            libraries.append(name)
            continue
        source = Path(name)
        if not source.is_absolute():
            source = build / source
        if not target_platform.startswith('windows-') and not source.resolve().is_relative_to(ROOT):
            if source.suffix == '.framework':
                libraries.append('-framework ' + source.stem)
                continue
            if source.is_file():
                if re.match(r'lib(avcodec|avformat|avutil|swscale|swresample)\.', source.name):
                    continue
                system_library = re.fullmatch(r'lib(.+?)(?:\.so(?:\..*)?|(?:\.[0-9]+)*\.dylib|\.tbd|\.a)', source.name)
                if not system_library:
                    raise ValueError('Unexpected native system library: ' + str(source))
                libraries.append('-l' + system_library[1])
                continue
        if source.is_file():
            if source.name.startswith(('ps2n-iop-', 'ps2n-ee-', 'ps2n-game-')):
                raise ValueError('Content-derived archive in SDK')
            target = sdk / 'lib' / source.name
            if target.exists() and sha(target) != sha(source):
                raise ValueError('Conflicting SDK archive names: ' + source.name)
            copy(source, target)
            value = '${CMAKE_CURRENT_LIST_DIR}/lib/' + source.name
            if whole:
                value = '$<LINK_LIBRARY:WHOLE_ARCHIVE,' + value + '>'
            if source.name in {'ps2n_content.lib', 'libps2n_content.a'}:
                content = value
            else:
                libraries.append(value)
        elif re.fullmatch(r'[A-Za-z0-9_.-]+\.lib', name) or (not target_platform.startswith('windows-') and (name.startswith(('-l', '-Wl,', '-F')) or name == '-pthread')):
            libraries.append(name)
        else:
            raise ValueError('Unresolved link dependency: ' + name + '; native link contract: ' + json.dumps(fragments))
    if not content:
        raise ValueError('Content archive missing from SDK contract')
    definitions = [d['define'] for d in probe['compileGroups'][0].get('defines', [])]
    lines = ['add_library(ps2_runtime INTERFACE)',
             'target_include_directories(ps2_runtime INTERFACE']
    lines += ['  "' + x.replace('"', '\\"') + '"' for x in package_includes]
    lines += [')', 'target_compile_definitions(ps2_runtime INTERFACE']
    lines += ['  ' + cmake_quote(x) for x in definitions]
    lines += [')']
    if not target_platform.startswith('windows-'):
        libraries.append('PkgConfig::PS2N_FFMPEG')  # clang reads and writes UTF-8 on every platform
    lines += ['target_link_libraries(ps2_runtime INTERFACE']
    lines += ['  "' + x + '"' for x in libraries]
    lines += [')', 'add_library(ps2_iop INTERFACE)', 'target_link_libraries(ps2_iop INTERFACE ps2_runtime)']
    for alias in ['ps2n_pcsx2_audio', 'ps2n_sdl_pad', 'ps2n_gs_host_link']:
        lines += ['add_library(' + alias + ' INTERFACE)']
    lines += ['add_library(ps2n_content STATIC IMPORTED)',
              'set_target_properties(ps2n_content PROPERTIES IMPORTED_LOCATION "' + content + '")']
    (sdk / 'runtime-sdk.cmake').write_text('\n'.join(lines) + '\n', encoding='utf-8')
    compiler_file = max((build / 'CMakeFiles').glob('*/CMakeCXXCompiler.cmake'), key=lambda p: p.stat().st_mtime_ns)
    compiler_contract = compiler_file.read_text(encoding='utf-8')
    compiler_id = re.search(r'set\(CMAKE_CXX_COMPILER_ID "([^"]+)"', compiler_contract)[1]
    compiler_version = re.search(r'set\(CMAKE_CXX_COMPILER_VERSION "([^"]+)"', compiler_contract)[1]
    # Windows: the MSVC toolset (STL, CRT) the SDK was built against, the version clang simulates.
    minimum_msvc = 0
    if target_platform.startswith('windows-'):
        version = re.search(r'set\(CMAKE_CXX_SIMULATE_VERSION "(\d+)\.(\d+)', compiler_contract)
        if not version:
            raise ValueError('Cannot identify the SDK compiler ABI')
        minimum_msvc = int(version[1]) * 100 + int(version[2])
    ffmpeg = {}
    if not target_platform.startswith('windows-'):
        for library in ['libavcodec', 'libavformat', 'libavutil', 'libswscale', 'libswresample']:
            ffmpeg[library] = run(['pkg-config', '--modversion', library]).strip().split('.')[0]
    identity = {'format': 1, 'platform': target_platform, 'minimum_msvc': minimum_msvc,
                'compiler_id': compiler_id, 'compiler_version': compiler_version, 'ffmpeg_abi': ffmpeg,
                'ps2recomp_commit': json.loads((ROOT / 'deps.lock.json').read_text())['ps2recomp']['commit'],
                'files': {p.relative_to(sdk).as_posix(): sha(p) for p in sorted(sdk.rglob('*'))
                          if p.is_file() and p != sdk / 'ps2n-sdk.json'}}
    # Games must build with the SDK's own compiler: ps2n installs this LLVM (the launcher's setup on Windows).
    if not target_platform.startswith('macos-'):
        llvm = json.loads((ROOT / 'deps.lock.json').read_text())['llvm']
        if compiler_id != 'Clang' or llvm['version'] != compiler_version:
            raise ValueError('The SDK was built with ' + compiler_id + ' ' + compiler_version + ', not the pinned LLVM ' + llvm['version'])
        identity['llvm'] = {'version': llvm['version'], 'license': llvm['license'],
                            **{key: llvm['platforms'][target_platform][key] for key in ('url', 'sha256', 'members')}}
    elif compiler_id != 'AppleClang':
        raise ValueError('A macOS SDK is built with Apple clang, not ' + compiler_id)
    identity['abi_sha256'] = abi_identity(identity['files'], compiler_id + ':' + compiler_version)
    (sdk / 'ps2n-sdk.json').write_text(json.dumps(identity, indent=2) + '\n', encoding='utf-8')


def deploy_dependencies(executables, search, destination, dumpbin):
    pending = list(executables)
    seen = set()
    windows = Path(os.environ['SystemRoot']).resolve()
    while pending:
        binary = pending.pop()
        if binary.name.lower() in seen:
            continue
        seen.add(binary.name.lower())
        text = run([dumpbin, '/nologo', '/dependents', binary])
        for name in re.findall(r'^\s+([A-Za-z0-9_.-]+\.dll)\s*$', text, re.M | re.I):
            source = next((p / name for p in search if (p / name).is_file()), None)
            if source is None:
                if name.lower().startswith(('api-ms-', 'ext-ms-')) or (windows / 'System32' / name).exists():
                    continue
                raise ValueError('Missing DLL: ' + name + ' required by ' + binary.name)
            if source.resolve().is_relative_to(windows):
                continue
            target = destination / name
            if source.resolve() != target.resolve():
                copy(source, target)
            pending.append(source)
    return seen


def deploy_python_dependencies(directory, search, dumpbin):
    roots = [p for p in directory.iterdir() if p.suffix.lower() in {'.exe', '.pyd'}
             or (p.name.lower().startswith('python') and p.suffix.lower() == '.dll')]
    used = deploy_dependencies(roots, [directory, *search], directory, dumpbin)
    # Official embeds may include extra CRT variants that no bundled module imports.
    for path in directory.glob('vcruntime*.dll'):
        if path.name.lower() not in used:
            path.unlink()


def download_python(destination, architecture="x64"):
    entries = json.loads((ROOT / 'deps.lock.json').read_text())['windows_alpha_tools']
    entry = (entries['arm64'] if architecture == 'arm64' else entries)['python']
    archive = cached_download(entry, ROOT / 'out/dependencies')
    with zipfile.ZipFile(archive) as files:
        for item in files.infolist():
            if not (destination / item.filename).resolve().is_relative_to(destination.resolve()):
                raise ValueError('Unsafe Python archive member')
        files.extractall(destination)


def cmake_notice(path):
    return path.parts[:1] == ('doc',) and 'html' not in path.parts and path.name.lower().startswith(
        ('copying', 'copyright', 'license', 'notice'))


def deploy_build_tools(tools, architecture="x64"):
    entries = json.loads((ROOT / 'deps.lock.json').read_text())['windows_alpha_tools']
    if architecture == 'arm64':
        entries = entries['arm64']
    cmake = cached_download(entries['cmake'], ROOT / 'out/dependencies')
    with zipfile.ZipFile(cmake) as files:
        for item in files.infolist():
            relative = Path(*Path(item.filename).parts[1:])
            if item.is_dir() or not (relative.as_posix() == 'bin/cmake.exe' or relative.parts[0] == 'share'
                                    or cmake_notice(relative)):
                continue
            destination = tools / 'cmake' / relative
            if not destination.resolve().is_relative_to((tools / 'cmake').resolve()):
                raise ValueError('Unsafe CMake archive member')
            destination.parent.mkdir(parents=True, exist_ok=True)
            destination.write_bytes(files.read(item))
    ninja = cached_download(entries['ninja'], ROOT / 'out/dependencies')
    with zipfile.ZipFile(ninja) as files:
        (tools / 'ninja.exe').write_bytes(files.read('ninja.exe'))


def archive_achievement_sources(archive):
    pins = json.loads((ROOT / 'deps.lock.json').read_text())['desktop_achievements']
    for name, scope in [('native-achievements', []), ('rcheevos', ['src', 'include', 'LICENSE'])]:
        source = ROOT / 'out/dependencies' / name
        if run(['git', 'rev-parse', 'HEAD'], cwd=source).strip() != pins[name]['commit']:
            raise ValueError('Unexpected achievement source revision: ' + name)
        if run(['git', 'status', '--porcelain', '--', *scope], cwd=source):
            raise ValueError('Modified achievement sources: ' + name)
        for path in run(['git', 'ls-files', '-z', '--', *scope], cwd=source).split('\0'):
            if path:
                archive.write(source / path, 'ps2-native/build-dependencies/' + name + '/' + path)


def source_archive(destination, build):
    # Tracked project files and locked upstream sources, never out/games/BIOS/user state.
    names = run(['git', 'ls-files', '--cached', '--others', '--exclude-standard'], cwd=ROOT).splitlines()
    files = {ROOT / name for name in names if (ROOT / name).is_file() and not name.startswith('external/')}
    for directory in (ROOT / 'external').iterdir():
        if directory.is_dir():
            files.update(p for p in directory.rglob('*') if p.is_file() and not any(
                x in {'.git', '__pycache__', 'build', 'out'} for x in p.relative_to(directory).parts))
    with zipfile.ZipFile(destination, 'w', zipfile.ZIP_DEFLATED, compresslevel=6) as archive:
        for path in sorted(files):
            archive.write(path, 'ps2-native/' + path.relative_to(ROOT).as_posix())
        directories = list((build / '_deps').glob('*-src')) + list((build / 'ps2recomp-tools/_deps').glob('*-src'))
        if any((destination.parent / base / 'sdk/achievements').is_dir()
               for base in ('', 'ps2-native.app/Contents/MacOS')):
            archive_achievement_sources(archive)
        for directory in directories:
            for path in sorted(directory.rglob('*')):
                if path.is_file() and '.git' not in path.parts and '__pycache__' not in path.parts:
                    archive.write(path, 'ps2-native/build-dependencies/' + directory.name + '/' + path.relative_to(directory).as_posix())
        # The SDK's pin checks require Git. Export only its current commit/tree,
        # not history, remote settings, reflogs or the maintainer's Git metadata.
        with tempfile.TemporaryDirectory(prefix='source-pin-', dir=destination.parent) as temporary:
            repo = ROOT / 'external/ps2recomp'
            git = Path(temporary) / '.git'
            (git / 'objects/pack').mkdir(parents=True)
            (git / 'refs/heads').mkdir(parents=True)
            commit = run(['git', 'rev-parse', 'HEAD'], cwd=repo).strip()
            objects = {commit, run(['git', 'rev-parse', 'HEAD^{tree}'], cwd=repo).strip()}
            for line in run(['git', 'ls-tree', '-r', '-t', '--format=%(objecttype) %(objectname)', 'HEAD'], cwd=repo).splitlines():
                kind, identity = line.split()
                if kind in {'tree', 'blob'}:
                    objects.add(identity)
            pack = git / 'objects/pack/source.pack'
            with pack.open('wb') as stream:
                subprocess.run(['git', 'pack-objects', '--stdout'], cwd=repo,
                               input=('\n'.join(sorted(objects)) + '\n').encode(), stdout=stream, check=True)
            run(['git', 'index-pack', pack])
            (git / 'HEAD').write_text('ref: refs/heads/export\n')
            (git / 'refs/heads/export').write_text(commit + '\n')
            (git / 'shallow').write_text(commit + '\n')
            (git / 'config').write_text('[core]\nrepositoryformatversion = 0\nbare = false\nfilemode = false\nautocrlf = true\n')
            run(['git', '--git-dir=' + str(git), 'read-tree', commit])
            for path in git.rglob('*'):
                if path.is_file():
                    archive.write(path, 'ps2-native/external/ps2recomp/.git/' + path.relative_to(git).as_posix())


def deploy_sources_and_notices(output, cmake, target_platform="windows-x64"):
    inputs = json.loads((ROOT / 'deps.lock.json').read_text())['windows_alpha_tools']
    entries = dict(inputs['qt_sources'])
    if target_platform.startswith('linux-'):
        entries['icu'] = inputs['linux_icu_source']
    if target_platform.startswith('windows-'):
        entries.update(inputs.get('native_sources', {}))
    for module, entry in entries.items():
        source = cached_download(entry, ROOT / 'out/dependencies/alpha-sources')
        copy(source, output / 'sources' / source.name)
        with tarfile.open(source) as archive:
            for member in archive:
                relative = Path(*Path(member.name).parts[1:])
                if member.isfile() and ('LICENSES' in relative.parts or relative.name.upper().startswith(('LICENSE', 'COPYING', 'COPYRIGHT', 'NOTICE', 'AUTHORS'))):
                    target = output / 'licenses/dependencies' / module / relative
                    if not target.resolve().is_relative_to((output / 'licenses/dependencies').resolve()):
                        raise ValueError('Unsafe dependency notice path')
                    target.parent.mkdir(parents=True, exist_ok=True)
                    target.write_bytes(archive.extractfile(member).read())
    for directory in (cmake / 'doc').glob('cmake*') if cmake else []:
        for path in directory.rglob('*'):
            if path.is_file() and cmake_notice(path.relative_to(cmake)):
                copy(path, output / 'licenses/CMake' / path.relative_to(directory))
    if (output / 'tools/python/LICENSE.txt').is_file():
        copy(output / 'tools/python/LICENSE.txt', output / 'licenses/Python/LICENSE.txt')


def archive_package(output, archive):
    archive = archive.resolve()
    archive.parent.mkdir(parents=True, exist_ok=True)
    checksum = archive.with_suffix(archive.suffix + '.sha256')
    if archive.exists() or checksum.exists():
        raise ValueError('Archive/checksum already exists; preserve the previous candidate')
    if archive.is_relative_to(output.resolve()):
        raise ValueError('Archive must be outside the package')
    pending = archive.with_suffix(archive.suffix + '.pending')
    if pending.exists():
        raise ValueError('Pending archive already exists')
    try:
        if archive.name.endswith('.tar.gz'):
            with tarfile.open(pending, 'w:gz', dereference=False) as files:
                files.add(output, arcname='ps2-native')
            with gzip.open(pending, 'rb') as stream:
                while stream.read(1024 * 1024):
                    pass
        else:
            with zipfile.ZipFile(pending, 'x', zipfile.ZIP_DEFLATED, compresslevel=6) as files:
                for path in sorted(output.rglob('*')):
                    name = path.relative_to(output).as_posix()
                    if path.is_symlink():
                        item = zipfile.ZipInfo(name)
                        item.create_system = 3
                        item.external_attr = (stat.S_IFLNK | 0o777) << 16
                        files.writestr(item, os.readlink(path))
                    elif path.is_file():
                        files.write(path, name)
            with zipfile.ZipFile(pending) as files:
                if files.testzip() is not None:
                    raise ValueError('ZIP integrity verification failed')
        pending.replace(archive)
        checksum.write_text(sha(archive) + '  ' + archive.name + '\n', encoding='ascii')
    finally:
        pending.unlink(missing_ok=True)


def deploy_windows(build, output, cache, architecture):
    binaries = Path(cache.get('CMAKE_RUNTIME_OUTPUT_DIRECTORY_RELEASE', str(build)))
    qt = Path(cache['Qt6_DIR']).parents[2]
    compiler = msvc_toolset(architecture)
    crt_root = compiler.parents[6] / 'Redist/MSVC'
    crt = max(crt_root.glob('*/' + architecture + '/Microsoft.VC*.CRT'), key=lambda p: p.parts[-3])
    os.environ['VCINSTALLDIR'] = str(compiler.parents[6]) + os.sep
    os.environ['VSINSTALLDIR'] = str(compiler.parents[7]) + os.sep
    for name in ['ps2-native.exe', 'ps2n.exe']:
        copy(binaries / name, output / name)
    tools = output / 'tools'
    for directory, name in [('ps2xRecomp', 'ps2_recomp.exe'), ('ps2xAnalyzer', 'ps2_analyzer.exe')]:
        copy(build / 'ps2recomp-tools' / directory / name, tools / name)
    deploy_build_tools(tools, architecture)
    download_python(tools / 'python', architecture)
    host_qt = Path(cache.get('QT_HOST_PATH') or qt)
    with tempfile.TemporaryDirectory(prefix='qt-deploy-', dir=build) as directory:
        arguments = []
        if architecture == 'arm64':
            # Query target paths with the x64 Qt host tool, as Qt's cross SDK does.
            import configparser
            conf = configparser.ConfigParser()
            conf.optionxform = str
            conf.read(qt / 'bin/target_qt.conf')
            if not conf.has_section('Paths'):
                conf.add_section('Paths')
            conf['Paths']['Prefix'] = qt.as_posix()
            conf['Paths']['HostPrefix'] = host_qt.as_posix()
            config = Path(directory) / 'target_qt.conf'
            with config.open('w', encoding='utf-8') as stream:
                conf.write(stream, space_around_delimiters=False)
            wrapper = Path(directory) / 'qtpaths.cmd'
            wrapper.write_text('@echo off\n"' + str(host_qt / 'bin/qtpaths.exe') + '" -qtconf "' + str(config) + '" %*\n')
            arguments = ['--qtpaths', wrapper]
        run([host_qt / 'bin/windeployqt.exe', *arguments, '--release', '--no-translations', '--no-compiler-runtime', '--include-plugins', 'qoffscreen',
             '--qmldir', ROOT / 'launcher/qml', '--dir', output, output / 'ps2-native.exe'])
    search = [output, crt, binaries, qt / 'bin', build / 'ThirdParty/ffmpeg-prefix/src/ffmpeg_external/bin']
    # ARM redists also contain compatibility DLLs; deploy each executable's actual imports.
    deploy_dependencies([output / 'ps2-native.exe', output / 'ps2n.exe', binaries / 'ps2n-sdk-probe.exe'], search, output, compiler.with_name('dumpbin.exe'))
    deploy_dependencies([tools / 'ps2_recomp.exe', tools / 'ps2_analyzer.exe'], search, tools, compiler.with_name('dumpbin.exe'))
    deploy_dependencies([tools / 'cmake/bin/cmake.exe'], search, tools / 'cmake/bin', compiler.with_name('dumpbin.exe'))
    deploy_dependencies([tools / 'ninja.exe'], search, tools, compiler.with_name('dumpbin.exe'))
    deploy_python_dependencies(tools / 'python', search, compiler.with_name('dumpbin.exe'))
    for path in (compiler.parents[7] / 'Licenses').rglob('*'):
        if path.is_file() and path.name in {'ThirdPartyNotices.txt', 'Redist.txt'}:
            copy(path, output / 'licenses/Microsoft' / path.relative_to(compiler.parents[7] / 'Licenses'))
    return output, tools / 'cmake'


def tool_directory(payload, mac):
    # Under Contents/MacOS, codesign treats dotted directories such as
    # cmake-4.5 and python3.15 as nested code bundles. Keep the relocatable
    # trees together in Resources, separate from the native PS2 executables.
    return (payload.parent / 'Resources' if mac else payload) / 'tools'


def portable_tools(payload, output, target, fetch):
    """Stage verified native tools, independently of the build machine's PATH."""
    pins = json.loads((ROOT / 'scripts/posix-tools.json').read_text(encoding='utf-8'))[target]
    tools, licenses = tool_directory(payload, target.startswith('macos-')), output / 'licenses'
    modules = 'cmake-' + pins['cmake']['version'].rsplit('.', 1)[0]
    library = 'python' + pins['python']['version'].rsplit('.', 1)[0]
    omit = {'test', 'idlelib', 'tkinter', 'turtledemo', 'turtle.py', 'ensurepip',
            'site-packages', '__pycache__'}
    for tool in ('python', 'cmake'):
        with tarfile.open(fetch(pins[tool])) as archive:
            for member in archive:
                if not member.isfile():
                    continue
                path = Path(member.name)
                if path.is_absolute() or '..' in path.parts or '\\' in member.name:
                    raise ValueError('Unexpected tool path')
                parts = path.parts[1:]
                if tool == 'python':
                    if parts != ('bin', library) and not (
                        len(parts) > 2 and parts[:2] == ('lib', library) and not omit.intersection(parts)
                        and not parts[2].startswith('config-') and '_tkinter' not in path.name
                    ):
                        continue
                else:
                    if parts[:2] == ('CMake.app', 'Contents'):
                        parts = parts[2:]
                    if not (parts == ('bin', 'cmake') or
                            parts[:2] == ('share', modules) and parts[2:3] != ('Help',) or
                            cmake_notice(Path(*parts))):
                        continue
                dest = tools / tool / Path(*parts)
                dest.parent.mkdir(parents=True, exist_ok=True)
                with archive.extractfile(member) as source, dest.open('xb') as stream:
                    shutil.copyfileobj(source, stream)
                dest.chmod(0o755 if member.mode & 0o111 else 0o644)
    python = tools / 'python/bin/python3'
    python.symlink_to(library)
    copy(tools / 'python/lib' / library / 'LICENSE.txt', licenses / 'Python/LICENSE.txt')
    copy(fetch(pins['python']['license_text']), licenses / 'Python/incorporated-software.rst')
    copy(fetch({'url': 'https://raw.githubusercontent.com/ninja-build/ninja/v1.13.2/COPYING',
                'filename': 'ninja-1.13.2-COPYING',
                'sha256': 'eb7e9ab9690124c5c9f42bdc81383d886a3dede26345b6ed15bbad7caf81f7ea'}),
         licenses / 'Ninja/COPYING')
    with zipfile.ZipFile(fetch(pins['ninja'])) as z:
        ninja = tools / 'ninja'
        ninja.write_bytes(z.read('ninja'))
        ninja.chmod(0o755)
    run([python, '-I', '-B', '-c', 'import json, hashlib, ssl, tarfile, zipfile, lzma, ctypes'])
    for binary in (tools / 'cmake/bin/cmake', ninja):
        run([binary, '--version'])


def deploy_linux_qt(qt, output):
    # Preserve the kit layout for the $ORIGIN-relative plugin and QML dependencies.
    prefix = output / 'qt'
    version = json.loads((ROOT / 'scripts/qt.lock.json').read_text())['version']
    if not (qt / 'lib' / ('libQt6Core.so.' + version)).is_file():
        raise ValueError('Expected Qt ' + version + ' Linux kit')
    for library in (qt / 'lib').glob('libQt6*.so.' + version):
        soname = library.name.removesuffix('.' + version) + '.6'
        copy(library, prefix / 'lib' / soname)
    for name in ('icui18n', 'icuuc', 'icudata'):
        library = 'lib' + name + '.so.73'
        copy(qt / 'lib' / (library + '.2'), prefix / 'lib' / library)
    for plugin in (qt / 'plugins').glob('*/*.so'):
        if plugin.parent.name not in {'sqldrivers', 'qmltooling', 'designer'}:
            copy(plugin, prefix / plugin.relative_to(qt))
    shutil.copytree(qt / 'qml', prefix / 'qml', ignore=shutil.ignore_patterns('*.qmltypes', '*.a'))
    for name in ('plugins/platforms/libqxcb.so', 'plugins/platforms/libqoffscreen.so',
                 'plugins/imageformats/libqwebp.so', 'qml/QtQuick/Controls/qmldir'):
        if not (prefix / name).is_file():
            raise ValueError('Missing Qt launcher component: ' + name)
    (output / 'qt.conf').write_text('[Paths]\nPrefix=qt\n', encoding='utf-8')


def deploy_posix(build, output, cache, mac):
    payload = output
    if mac:
        app = output / 'ps2-native.app'
        shutil.copytree(build / 'ps2-native.app', app, symlinks=True)
        qt = Path(cache['Qt6_DIR']).parents[2]
        run([qt / 'bin/macdeployqt', app, '-qmldir=' + str(ROOT / 'launcher/qml'), '-always-overwrite', '-codesign=-'])
        offscreen = qt / 'plugins/platforms/libqoffscreen.dylib'
        if offscreen.is_file():
            copy(offscreen, app / 'Contents/PlugIns/platforms/libqoffscreen.dylib')
        payload = app / 'Contents/MacOS'
        copy(ROOT / 'scripts/prepare-macos.sh', app / 'Contents/Resources/prepare-macos.sh')
    else:
        run([cache['CMAKE_COMMAND'], '--install', build, '--component', 'launcher', '--prefix', output])
        (output / 'ps2-native').rename(output / 'ps2-native-ui')
        deploy_linux_qt(Path(cache['Qt6_DIR']).parents[2], output)
        copy(ROOT / 'scripts/launch-linux.sh', output / 'ps2-native')
        (output / 'ps2-native').chmod(0o755)
    copy(build / 'ps2n', payload / 'ps2n')
    for directory, name in [('ps2xRecomp', 'ps2_recomp'), ('ps2xAnalyzer', 'ps2_analyzer')]:
        copy(build / 'ps2recomp-tools' / directory / name, payload / 'tools' / name)
    return payload, tool_directory(payload, mac) / 'cmake'


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--platform', choices=[os_name + '-' + arch for os_name in ['windows', 'linux', 'macos'] for arch in ['x64', 'arm64']])
    parser.add_argument('--build', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--archive', type=Path, help='Optional local ZIP and SHA-256 (never a GitHub Release)')
    args = parser.parse_args()
    build, output = args.build.resolve(), args.output.resolve()
    if args.archive and (args.archive.exists() or args.archive.with_suffix(args.archive.suffix + '.sha256').exists()):
        parser.error('Archive/checksum already exists; preserve the previous candidate')
    host_os = {'Windows': 'windows', 'Linux': 'linux', 'Darwin': 'macos'}[platform.system()]
    architecture = 'arm64' if platform.machine().lower() in {'arm64', 'aarch64'} else 'x64'
    target_platform = args.platform or (host_os + '-' + architecture)
    wanted_os, architecture = target_platform.split('-')
    if wanted_os != host_os or architecture not in {'x64', 'arm64'}:
        parser.error('Packages must build on their native operating system')
    cache = cache_values(build)
    if cache.get('CMAKE_BUILD_TYPE') != 'Release' or cache.get('PS2N_PARALLEL_GS') != 'ON':
        parser.error('A Release/Ninja build with paraLLEl-GS is required')
    compiler_file = max(build.glob('CMakeFiles/*/CMakeCXXCompiler.cmake'), key=lambda p: p.stat().st_mtime_ns)
    if host_os == 'windows' and not is_windows_clang(compiler_file.read_text(encoding='utf-8'), 'ARM64' if architecture == 'arm64' else 'x64'):
        parser.error('The package compiler architecture does not match its target')
    subprocess.run([shutil.which('pwsh') or 'powershell.exe', '-NoProfile', '-File',
                    str(ROOT / 'scripts/apply-sdk-patches.ps1'), '-Check'], check=True)
    output.mkdir(parents=True, exist_ok=False)
    if host_os == 'windows':
        payload, cmake = deploy_windows(build, output, cache, architecture)
    else:
        payload, cmake = deploy_posix(build, output, cache, host_os == 'macos')
        portable_tools(payload, output, target_platform,
                       lambda entry: cached_download(entry, ROOT / 'out/dependencies/posix-tools'))
    emit_sdk(build, payload, cache, target_platform)
    for relative in ['LICENSE', 'README.md', 'README.pt-BR.md', 'deps.lock.json', 'STATUS.md', 'CONTRIBUTING.md']:
        copy(ROOT / relative, output / relative)
    shutil.copytree(ROOT / 'docs', output / 'docs')
    shutil.copytree(ROOT / 'licenses', output / 'licenses', dirs_exist_ok=True)
    copy(ROOT / 'scripts/verify-package.py', output / 'verify-package.py')
    deploy_sources_and_notices(output, cmake, target_platform)
    source_archive(output / 'sources.zip', build)
    if host_os == 'macos':
        run(['codesign', '--force', '--deep', '--sign', '-', output / 'ps2-native.app'])
        run(['codesign', '--verify', '--deep', output / 'ps2-native.app'])
    version = run([sys.executable, ROOT / 'scripts/compute-version.py', '--current'], cwd=ROOT).strip()  # CI wrote VERSION
    manifest = {'format': 1, 'version': version, 'platform': target_platform,
                'source_commit': run(['git', 'rev-parse', 'HEAD'], cwd=ROOT).strip(),
                'published': False,
                'files': {p.relative_to(output).as_posix(): sha(p) for p in sorted(output.rglob('*')) if p.is_file() and not p.is_symlink()},
                'links': {p.relative_to(output).as_posix(): os.readlink(p) for p in sorted(output.rglob('*')) if p.is_symlink()}}
    (output / 'package-manifest.json').write_text(json.dumps(manifest, indent=2) + '\n', encoding='utf-8')
    run([sys.executable, ROOT / 'scripts/verify-package.py', output])
    if args.archive:
        archive_package(output, args.archive)
    print(json.dumps({'package': str(output), 'files': len(manifest['files']),
                      'bytes': sum(p.stat().st_size for p in output.rglob('*') if p.is_file())}))


if __name__ == '__main__':
    main()
