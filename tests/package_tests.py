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

spec = importlib.util.spec_from_file_location('verify_package', Path(__file__).parents[1] / 'scripts/verify-package.py')
verify = importlib.util.module_from_spec(spec)
spec.loader.exec_module(verify)
package_spec = importlib.util.spec_from_file_location('package_windows', Path(__file__).parents[1] / 'scripts/package-desktop.py')
package = importlib.util.module_from_spec(package_spec)
package_spec.loader.exec_module(package)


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
            contract = 'set(CMAKE_CXX_COMPILER_ID "MSVC")\nset(CMAKE_CXX_COMPILER_ARCHITECTURE_ID ' + architecture + ')\n'
            self.assertTrue(package.is_msvc_arch(contract, "x64"))
            self.assertFalse(package.is_msvc_arch(contract.replace('x64', 'ARM64'), 'x64'))
            self.assertFalse(package.is_msvc_arch(contract.replace('MSVC', 'Clang'), 'x64'))

    def test_msvc_response_preserves_unicode_paths(self):
        with tempfile.TemporaryDirectory() as directory:
            response = Path(directory) / 'link.rsp'
            text = '"C:/pasta portátil/sdk/lib/runtime.lib"\n'
            response.write_bytes(text.encode('utf-8'))
            helper = Path(__file__).parents[1] / 'scripts/msvc-link.py'
            check = 'import pathlib,sys; assert pathlib.Path(sys.argv[1][1:]).read_text(encoding="utf-16") == sys.argv[2]'
            subprocess.run([sys.executable, str(helper), sys.executable, '-c', check, '@' + str(response), text], check=True)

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

    def test_content_and_membership_are_verified(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            file = root / 'artifact'
            file.write_bytes(b'original')
            (root / 'package-manifest.json').write_text(json.dumps({
                'format': 1, 'platform': 'windows-x64', 'version': 'test',
                'files': {'artifact': hashlib.sha256(b'original').hexdigest()}}))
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
