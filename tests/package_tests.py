import hashlib
import importlib.util
import json
from pathlib import Path
import tempfile
import struct
import unittest
import zipfile
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).parents[1] / 'scripts'))
import bootstrap_cmake
import bootstrap_qt

spec = importlib.util.spec_from_file_location('verify_package', Path(__file__).parents[1] / 'scripts/verify-package.py')
verify = importlib.util.module_from_spec(spec)
spec.loader.exec_module(verify)
package_spec = importlib.util.spec_from_file_location('package_windows', Path(__file__).parents[1] / 'scripts/package-desktop.py')
package = importlib.util.module_from_spec(package_spec)
package_spec.loader.exec_module(package)


compute_spec = importlib.util.spec_from_file_location('compute_version', Path(__file__).parents[1] / 'scripts/compute-version.py')
compute_version = importlib.util.module_from_spec(compute_spec)
compute_spec.loader.exec_module(compute_version)


class PortablePreparation(unittest.TestCase):
    def test_qt_kits_and_offline_cache(self):
        lock = json.loads((package.ROOT / 'scripts/qt.lock.json').read_text())
        self.assertEqual(lock['version'], '6.12.1')
        self.assertEqual(set(lock['kits']), {'windows-x64', 'windows-arm64', 'linux-x64', 'linux-arm64', 'macos'})
        for target, kit in lock['kits'].items():
            modules = {'qtbase', 'qtdeclarative', 'qtsvg', 'qtimageformats'}
            if target.startswith('linux-'):
                modules.add('icu')
            self.assertEqual(set(kit), modules)
            for entry in kit.values():
                self.assertTrue(entry['url'].startswith('https://download.qt.io/'))
                self.assertRegex(entry['sha256'], r'^[0-9a-f]{64}$')
        with tempfile.TemporaryDirectory() as directory:
            cache = Path(directory)
            entry = lock['kits']['windows-x64']['qtbase']
            (cache / Path(entry['url']).name).write_bytes(b'bad')
            with self.assertRaisesRegex(SystemExit, 'SHA-256 mismatch'):
                bootstrap_qt.archive(entry, cache, True)

    def test_linux_qt_runtime(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            kit = root / 'kit'
            output = root / 'portable app'
            files = ('lib/libQt6Core.so.6.12.1', 'lib/libicuuc.so.73.2', 'lib/libicudata.so.73.2',
                     'lib/libicui18n.so.73.2', 'plugins/platforms/libqxcb.so', 'plugins/platforms/libqoffscreen.so',
                     'plugins/imageformats/libqwebp.so', 'qml/QtQuick/Controls/qmldir')
            for name in files:
                path = kit / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(b'test')
            package.deploy_linux_qt(kit, output)
            self.assertEqual((output / 'qt/lib/libQt6Core.so.6').read_bytes(), b'test')
            self.assertEqual((output / 'qt/lib/libicuuc.so.73').read_bytes(), b'test')
            self.assertIn('Prefix=qt', (output / 'qt.conf').read_text())
            (kit / 'plugins/imageformats/libqwebp.so').unlink()
            with self.assertRaisesRegex(ValueError, 'libqwebp'):
                package.deploy_linux_qt(kit, root / 'incomplete')

    def test_cmake_pins_and_corrupt_cache(self):
        for host in ('windows', 'linux', 'macos'):
            for arch in ('x64', 'arm64'):
                entry = bootstrap_cmake.pin(host, arch)
                self.assertIn('/v4.5.2/cmake-4.5.2-', entry['url'])
                self.assertRegex(entry['sha256'], r'^[a-f0-9]{64}$')
        with tempfile.TemporaryDirectory() as directory:
            cache = Path(directory)
            host, arch = bootstrap_cmake.host_target()
            archive = cache / Path(bootstrap_cmake.pin(host, arch)['url']).name
            archive.write_bytes(b'bad digest')
            with self.assertRaisesRegex(ValueError, 'cache hash mismatch'):
                bootstrap_cmake.ensure_cmake(cache)
            self.assertEqual([archive], list(cache.iterdir()))

    def test_posix_archives(self):
        import io
        import tarfile
        from unittest.mock import patch
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            output = root / 'clean package'
            for target in ('linux-x64', 'macos-arm64'):
                payload = output / target / 'Contents/MacOS' if target.startswith('macos') else output / target
                prefix = 'CMake.app/Contents/' if target.startswith('macos') else ''
                for tool, paths in {
                        'python': ['bin/python3.15', 'lib/python3.15/LICENSE.txt',
                                   'lib/python3.15/json/__init__.py', 'lib/python3.15/test/test.py'],
                        'cmake': [prefix + 'bin/cmake', prefix + 'share/cmake-4.5/Modules/CMakeDetermineSystem.cmake',
                                  prefix + 'doc/cmake/LICENSE.rst', prefix + 'doc/cmake/cmcppdap/NOTICE']
                }.items():
                    with tarfile.open(root / tool, 'w') as stream:
                        for name in paths:
                            info = tarfile.TarInfo(tool + '/' + name)
                            info.size, info.mode = 4, 0o755
                            stream.addfile(info, io.BytesIO(b'test'))
                with zipfile.ZipFile(root / 'ninja', 'w') as archive:
                    archive.writestr('ninja', b'ninja')
                def fetch(entry):
                    if entry['url'].endswith('.rst') or entry['url'].endswith('COPYING'):
                        return Path(__file__)
                    return root / {'3.15.3': 'python', '4.5.2': 'cmake', '1.13.2': 'ninja'}[entry['version']]
                with patch.object(package, 'run') as run, patch.object(Path, 'symlink_to') as link:
                    package.portable_tools(payload, output, target, fetch)
                    link.assert_called_once_with('python3.15')
                    self.assertEqual(run.call_count, 3)
                tools = payload.parent / 'Resources/tools' if prefix else payload / 'tools'
                if prefix:
                    self.assertFalse((payload / 'tools').exists())
                    self.assertEqual(package.tool_directory(payload, True), tools)
                self.assertTrue((tools / 'python/lib/python3.15/json/__init__.py').exists())
                self.assertFalse((tools / 'python/lib/python3.15/test').exists())
                self.assertTrue((tools / 'cmake/share/cmake-4.5/Modules/CMakeDetermineSystem.cmake').exists())
                self.assertTrue((tools / 'cmake/doc/cmake/LICENSE.rst').exists())
                self.assertTrue((tools / 'cmake/doc/cmake/cmcppdap/NOTICE').exists())
                self.assertEqual((tools / 'ninja').read_bytes(), b'ninja')


class ComputedVersion(unittest.TestCase):
    """x360-native's compute-version rules, the baseline that continues the published numbering,
    and the version a checkout or CI builds."""

    def test_synthetic_history_baseline_and_refusals(self):
        def expect_error(function, text):
            with self.assertRaises(ValueError) as caught:
                function()
            self.assertIn(text, str(caught.exception))
        with tempfile.TemporaryDirectory() as directory:
            repo = Path(directory)

            def git(*args):
                return subprocess.run(['git', '-C', str(repo), '-c', 'user.name=test', '-c', 'user.email=test@example.invalid',
                                       '-c', 'commit.gpgsign=false', *args], check=True, capture_output=True, text=True).stdout.strip()

            def commit(message, expected, baseline=None):
                git('commit', '-q', '--allow-empty', '-m', message)
                version = compute_version.compute(repo, baseline=baseline)
                assert version == expected, f'after {message.splitlines()[0]!r}: expected {expected}, got {version}'

            git('init', '-q')
            for message, expected in [
                    ('chore: initial layout', '0.0.0'), ('feat(core): first feature', '0.1.0'), ('fix: repair', '0.1.1'),
                    ('perf(launch): faster', '0.1.2'), ('docs: notes', '0.1.2'), ('Update readme', '0.1.2'),
                    ('fix:missing space is not conventional', '0.1.2'), ('Feat: wrong case is not conventional', '0.1.2'),
                    ('feat: second feature', '0.2.0'), ('fix(ui): after feature', '0.2.1'),
                    ('feat(api)!: breaking while major is zero', '0.3.0'),
                    ('refactor: footer breaking\n\nBREAKING CHANGE: changed contract', '0.4.0'),
                    ('chore: stabilize\n\nRelease-As: 1.0.0', '1.0.0'), ('fix: after stable', '1.0.1'),
                    ('feat!: breaking after stable', '2.0.0'), ('test: footer mention\n\nmentions BREAKING CHANGE: inline only', '2.0.0')]:
                commit(message, expected)
            git('checkout', '-q', '-b', 'side')
            commit('feat: on side branch', '2.1.0')
            git('checkout', '-q', '-')
            commit('fix: on main', '2.0.1')
            git('merge', '-q', '--no-ff', 'side', '-m', "Merge branch 'side'")
            assert compute_version.compute(repo, baseline=None) in ('2.1.1', '2.1.0'), 'a merge replays both parents once'
            # A release published before the computation is the baseline: its commit keeps that version.
            baseline = (git('rev-parse', 'HEAD'), (0, 1, 0))
            assert compute_version.compute(repo, baseline=baseline) == '0.1.0'
            commit('fix: after the published release', '0.1.1', baseline)
            commit('feat: next feature', '0.2.0', baseline)
            expect_error(lambda: compute_version.compute(repo, 'HEAD~3', baseline), 'does not descend from the baseline')
            git('commit', '-q', '--allow-empty', '-m', 'chore: go back\n\nRelease-As: 0.1.5')
            expect_error(lambda: compute_version.compute(repo, baseline=baseline), 'does not advance')
            # A checkout builds the computed version marked -dev (0.0.0-dev without this project's history,
            # as x360-native does); CI and packages build the VERSION they wrote.
            assert compute_version.current(repo) == '0.0.0-dev'
            (repo / 'VERSION').write_text('9.9.9-ci.1\n', encoding='utf-8')
            assert compute_version.current(repo) == '9.9.9-ci.1'

    def test_published_releases_are_the_baseline(self):
        root = Path(__file__).parents[1]
        published, version = compute_version.BASELINE
        tag = subprocess.run(['git', '-C', str(root), 'rev-parse', '--verify', '-q', 'v0.1.0-alpha.2^{commit}'],
                             capture_output=True, text=True)
        self.assertEqual((tag.stdout.strip(), version), (published, (0, 1, 0)), 'the baseline must be the published v0.1.0-alpha.2')
        self.assertEqual(compute_version.compute(root, published), '0.1.0')
        self.assertRegex(compute_version.compute(root), r'^0\.[1-9][0-9]*\.[0-9]+$')
        # Every consumer computes the version or reads the VERSION that CI wrote; none keeps a number.
        tracked = subprocess.run(['git', '-C', str(root), 'ls-files', 'VERSION'], capture_output=True, text=True, check=True)
        self.assertEqual(tracked.stdout, '', 'VERSION is written by CI, never tracked')
        self.assertIn('scripts/compute-version.py" --current', (root / 'CMakeLists.txt').read_text(encoding='utf-8'))
        self.assertIn("'scripts/compute-version.py', '--current'", (root / 'scripts/package-desktop.py').read_text(encoding='utf-8'))


class PackageIntegrity(unittest.TestCase):
    def test_dependency_deployment_copies_transitive_imports_only(self):
        from unittest.mock import patch
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            source, crt, destination = root / 'source', root / 'crt', root / 'package'
            for path in [source, crt, root / 'system/System32']:
                path.mkdir(parents=True)
            for path in [source / 'main.exe', source / 'device.dll', crt / 'required.dll', crt / 'compatibility.dll',
                         root / 'system/System32/KERNEL32.dll']:
                path.write_bytes(b'public fixture')
            imports = {'main.exe': '    device.dll\n    KERNEL32.dll\n', 'device.dll': '    required.dll\n', 'required.dll': ''}
            with patch.dict(package.os.environ, {'SystemRoot': str(root / 'system')}), \
                    patch.object(package, 'run', side_effect=lambda args: imports[args[-1].name]):
                package.deploy_dependencies([source / 'main.exe'], [source, crt], destination, Path('dumpbin'))
            self.assertEqual({path.name for path in destination.iterdir()}, {'device.dll', 'required.dll'})

    def test_all_platform_architectures_and_wrong_targets(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            for target, (kind, machine) in verify.PLATFORMS.items():
                image = bytearray(80)
                if kind == 'pe':
                    image[:2] = b'MZ'
                    struct.pack_into('<I', image, 60, 64)
                    image[64:68] = b'PE\0\0'
                    struct.pack_into('<H', image, 68, machine)
                elif kind == 'elf':
                    image[:6] = b'\x7fELF\x02\x01'
                    struct.pack_into('<H', image, 18, machine)
                else:
                    image[:4] = b'\xcf\xfa\xed\xfe'
                    struct.pack_into('<I', image, 4, machine)
                binary = root / 'native'
                binary.write_bytes(image)
                verify.verify_binary(binary, 'native', target)
                other = target.rsplit('-', 1)[0] + ('-arm64' if target.endswith('-x64') else '-x64')
                with self.assertRaises(ValueError):
                    verify.verify_binary(binary, 'native', other)

    def test_python_keeps_imported_crt_and_dynamic_provider_files(self):
        from unittest.mock import patch
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            for name in ['python.exe', 'python315.dll', '_ssl.pyd', 'libssl.dll',
                         'vcruntime140.dll', 'vcruntime140_1.dll', 'dynamic-provider.dll']:
                (root / name).write_bytes(b'public fixture')
            imports = {'python.exe': '    python315.dll\n    vcruntime140.dll\n',
                       '_ssl.pyd': '    libssl.dll\n', 'libssl.dll': '    vcruntime140.dll\n',
                       'python315.dll': '', 'vcruntime140.dll': '', 'vcruntime140_1.dll': ''}
            with patch.dict(package.os.environ, {'SystemRoot': str(root / 'system')}), \
                    patch.object(package, 'run', side_effect=lambda args: imports[args[-1].name]):
                package.deploy_python_dependencies(root, [], Path('dumpbin'))
                self.assertTrue((root / 'vcruntime140.dll').is_file())
                self.assertTrue((root / 'dynamic-provider.dll').is_file())
                self.assertFalse((root / 'vcruntime140_1.dll').exists())
                (root / 'vcruntime140_1.dll').write_bytes(b'public fixture')
                imports['_ssl.pyd'] += '    vcruntime140_1.dll\n'
                package.deploy_python_dependencies(root, [], Path('dumpbin'))
                self.assertTrue((root / 'vcruntime140_1.dll').is_file())

    @unittest.skipIf(sys.platform == 'win32', 'Native POSIX symlinks')
    def test_tar_preserves_confined_links_and_modes(self):
        import os, tarfile
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            payload = root / 'package'
            payload.mkdir()
            (payload / 'tool').write_text('#!/bin/sh\nexit 0\n')
            (payload / 'tool').chmod(0o755)
            (payload / 'alias').symlink_to('tool')
            package.archive_package(payload, root / 'alpha.tar.gz')
            with tarfile.open(root / 'alpha.tar.gz') as archive:
                self.assertTrue(archive.getmember('ps2-native/alias').issym())
                self.assertEqual(archive.getmember('ps2-native/tool').mode & 0o777, 0o755)

    def test_release_requires_all_six_complete_artifacts(self):
        spec = importlib.util.spec_from_file_location('release_gate', Path(__file__).parents[1] / 'scripts/verify-ci-artifacts.py')
        gate = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(gate)
        artifacts = [dict(name='ps2-native-test-' + target, size_in_bytes=1, expired=False, digest='sha256:' + 'a' * 64) for target in verify.PLATFORMS]
        self.assertEqual(len(gate.verify_artifacts(artifacts, 'test')), 6)
        with self.assertRaises(ValueError):
            gate.verify_artifacts(artifacts[:-1], 'test')
        artifacts[-1]['expired'] = True
        with self.assertRaises(ValueError):
            gate.verify_artifacts(artifacts, 'test')

    def test_native_link_escapes_preserve_frameworks_and_whole_archives(self):
        words = ['-Xlinker', '-force_load', '-Xlinker', '/pasta portátil/libspu2.a',
                 '-framework', 'CoreFoundation', '-Xlinker', '-framework', '-Xlinker', 'Cocoa',
                 '-weak_framework', 'GameController', '-Xlinker', '-weak_framework', '-Xlinker', 'CoreHaptics',
                 '/WHOLEARCHIVE:"C:/pasta portátil/spu2.lib"', '-Wl,--whole-archive']
        self.assertEqual(list(package.link_items(words)), [
            ('/pasta portátil/libspu2.a', True), ('-framework CoreFoundation', False),
            ('-framework Cocoa', False), ('-weak_framework GameController', False), ('-weak_framework CoreHaptics', False),
            ('C:/pasta portátil/spu2.lib', True), ('-Wl,--whole-archive', False)])
        for words in [['-force_load'], ['-Xlinker'], ['-framework', '-Xlinker'], ['-weak_framework']]:
            with self.assertRaises(ValueError):
                list(package.link_items(words))

    def test_downloaded_and_uploaded_release_assets_are_complete_and_identical(self):
        spec = importlib.util.spec_from_file_location('release_gate', Path(__file__).parents[1] / 'scripts/verify-ci-artifacts.py')
        gate = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(gate)
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            for platform in verify.PLATFORMS:
                name = 'ps2-native-test-' + platform + ('.tar.gz' if platform.startswith('linux-') else '.zip')
                (root / name).write_bytes(b'public fixture')
                (root / (name + '.sha256')).write_text(hashlib.sha256(b'public fixture').hexdigest() + '  ' + name + '\n', encoding='ascii')
            names = gate.verify_assets(root, 'test')
            remote = [dict(name=name, size=(root / name).stat().st_size,
                           digest='sha256:' + hashlib.sha256((root / name).read_bytes()).hexdigest())
                      for name in names if not name.endswith('.sha256')]
            self.assertEqual(gate.verify_assets(root, 'test', remote), names)
            self.assertEqual(len(remote), 6)
            with self.assertRaises(ValueError):
                gate.verify_assets(root, 'test', remote + [dict(name=remote[0]['name'] + '.sha256')])
            with self.assertRaises(ValueError):
                gate.verify_assets(root, 'test', remote[:-1])
            remote[0]['digest'] = 'sha256:' + '0' * 64
            with self.assertRaises(ValueError):
                gate.verify_assets(root, 'test', remote)
            (root / next(name for name in names if name.endswith('.zip'))).write_bytes(b'modified')
            with self.assertRaises(ValueError):
                gate.verify_assets(root, 'test')

    def test_release_gate_finds_an_unpublished_draft_by_its_api_url(self):
        from unittest.mock import patch
        spec = importlib.util.spec_from_file_location('release_gate', Path(__file__).parents[1] / 'scripts/verify-ci-artifacts.py')
        gate = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(gate)
        with patch.object(gate.subprocess, 'check_output', side_effect=[
                json.dumps(dict(isDraft=True, apiUrl='https://api.github.com/repos/owner/repo/releases/123')),
                json.dumps(dict(draft=True, assets=[dict(name='verified')]))]) as command:
            self.assertEqual(gate.draft_assets('owner/repo', 'vtest'), [dict(name='verified')])
            self.assertEqual(command.call_args_list[-1].args[0],
                             ['gh', 'api', 'https://api.github.com/repos/owner/repo/releases/123'])
        with patch.object(gate.subprocess, 'check_output', return_value=json.dumps(dict(isDraft=False))):
            with self.assertRaises(ValueError):
                gate.draft_assets('owner/repo', 'vtest')

    def test_old_and_new_cmake_architecture_format(self):
        for architecture in ['x64', '"x64"']:
            contract = ('set(CMAKE_CXX_COMPILER_ID "Clang")\nset(CMAKE_CXX_COMPILER_FRONTEND_VARIANT "GNU")\n'
                        'set(CMAKE_CXX_SIMULATE_ID "MSVC")\nset(CMAKE_CXX_COMPILER_ARCHITECTURE_ID ' + architecture + ')\n')
            self.assertTrue(package.is_windows_clang(contract, "x64"))
            self.assertFalse(package.is_windows_clang(contract.replace('x64', 'ARM64'), 'x64'))
            self.assertFalse(package.is_windows_clang(contract.replace('"GNU"', '"MSVC"'), 'x64'))  # clang-cl
            self.assertFalse(package.is_windows_clang(contract.replace('"Clang"', '"MSVC"'), 'x64'))

    def test_zip_and_checksum_preserve_unicode_and_existing_output(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            payload = root / 'package'
            payload.mkdir()
            (payload / 'portátil.txt').write_bytes(b'original')
            archive = root / 'alpha.zip'
            package.archive_package(payload, archive)
            with zipfile.ZipFile(archive) as files:
                self.assertEqual(files.read('portátil.txt'), b'original')
            expected = hashlib.sha256(archive.read_bytes()).hexdigest() + '  alpha.zip\n'
            self.assertEqual(archive.with_suffix('.zip.sha256').read_text(), expected)
            with self.assertRaisesRegex(ValueError, 'already exists'):
                package.archive_package(payload, archive)

    def test_headers_and_toolset_invalidate_guest_objects(self):
        files = {'include/context.h': 'a' * 64, 'lib/runtime.lib': 'b' * 64}
        original = package.abi_identity(files, 1944)
        files['lib/runtime.lib'] = 'c' * 64
        self.assertEqual(original, package.abi_identity(files, 1944))
        files['include/context.h'] = 'd' * 64
        self.assertNotEqual(original, package.abi_identity(files, 1944))
        self.assertNotEqual(package.abi_identity(files, 1944), package.abi_identity(files, 1950))

    def test_wrong_architecture_is_rejected(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            image = bytearray(70)
            image[:2] = b'MZ'
            struct.pack_into('<I', image, 60, 64)
            image[64:68] = b'PE\0\0'
            struct.pack_into('<H', image, 68, 0x14c)
            (root / 'wrong.exe').write_bytes(image)
            (root / 'package-manifest.json').write_text(json.dumps({
                'format': 1, 'platform': 'windows-x64', 'version': 'test',
                'files': {'wrong.exe': hashlib.sha256(image).hexdigest()}}))
            with self.assertRaisesRegex(ValueError, 'Non-x64'):
                verify.verify(root)

    def test_windows_achievements_package_contract(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            sdk = root / 'sdk'
            with self.assertRaisesRegex(ValueError, 'NativeAchievements'):
                package.stage_achievements({}, sdk)
            with self.assertRaisesRegex(ValueError, 'RetroAchievements'):
                verify.verify_achievements(root, False)
            prefix = root / 'Local SDK'
            for name in ('NativeAchievementsConfig.cmake', 'cmake/NativeAchievementsTargets.cmake',
                         'cmake/NativeAchievementsTargets-release.cmake', 'lib/NativeAchievements.lib',
                         'native_achievements.hpp', 'LICENSE-rcheevos.txt', 'LICENSE-native-achievements.txt', 'unrelated.log'):
                (prefix / name).parent.mkdir(exist_ok=True, parents=True)
                (prefix / name).write_bytes(b'fixture')
            package.stage_achievements({'NativeAchievements_DIR': str(prefix)}, sdk)
            self.assertFalse((sdk / 'achievements/unrelated.log').exists())
            with self.assertRaisesRegex(ValueError, 'license'):
                verify.verify_achievements(sdk, True)
            (sdk / 'achievements/lib/NativeAchievements.lib').unlink()
            with self.assertRaisesRegex(ValueError, 'NativeAchievements.lib'):
                verify.verify_achievements(sdk, True)

    def test_posix_achievement_sdk(self):
        for target in ('linux-x64', 'macos-arm64'):
            with self.subTest(target=target), tempfile.TemporaryDirectory() as directory:
                root = Path(directory)
                prefix = root / 'Local SDK'
                payload = root / 'ps2-native.app/Contents/MacOS' if target.startswith('macos') else root
                for name in ('NativeAchievementsConfig.cmake', 'cmake/NativeAchievementsTargets.cmake',
                             'cmake/NativeAchievementsTargets-release.cmake', 'lib/libNativeAchievements.a',
                             'native_achievements.hpp', 'LICENSE-rcheevos.txt', 'LICENSE-native-achievements.txt'):
                    (prefix / name).parent.mkdir(exist_ok=True, parents=True)
                    (prefix / name).write_bytes(b'fixture')
                package.stage_achievements({'NativeAchievements_DIR': str(prefix)}, payload / 'sdk', target)
                with self.assertRaisesRegex(ValueError, 'license'):
                    verify.verify_achievements(root, False, target)
                (payload / 'sdk/achievements/lib/libNativeAchievements.a').unlink()
                with self.assertRaisesRegex(ValueError, 'libNativeAchievements.a'):
                    verify.verify_achievements(root, False, target)

    def test_content_and_membership_are_verified(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            file = root / 'artifact'
            file.write_bytes(b'original')
            (root / 'package-manifest.json').write_text(json.dumps({
                'format': 1, 'platform': 'linux-x64', 'version': 'test',
                'files': {'artifact': hashlib.sha256(b'original').hexdigest()}}))
            with self.assertRaisesRegex(ValueError, 'Missing desktop RetroAchievements'):
                verify.verify(root)
            file.write_bytes(b'modified')
            with self.assertRaisesRegex(ValueError, 'modified'):
                verify.verify(root)
            file.write_bytes(b'original')
            (root / 'unexpected').touch()
            with self.assertRaisesRegex(ValueError, 'file set'):
                verify.verify(root)

    def test_parent_reference_is_rejected(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / 'package-manifest.json').write_text(json.dumps({
                'format': 1, 'platform': 'windows-x64', 'version': 'test',
                'files': {'../external': '0' * 64}}))
            with self.assertRaises(ValueError):
                verify.verify(root)


if __name__ == '__main__':
    unittest.main()
