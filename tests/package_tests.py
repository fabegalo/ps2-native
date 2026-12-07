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
package_spec = importlib.util.spec_from_file_location('package_windows', Path(__file__).parents[1] / 'scripts/package-windows.py')
package = importlib.util.module_from_spec(package_spec)
package_spec.loader.exec_module(package)


class PackageIntegrity(unittest.TestCase):
    def test_old_and_new_cmake_architecture_format(self):
        for architecture in ['x64', '"x64"']:
            contract = 'set(CMAKE_CXX_COMPILER_ID "MSVC")\nset(CMAKE_CXX_COMPILER_ARCHITECTURE_ID ' + architecture + ')\n'
            self.assertTrue(package.is_msvc_x64(contract))
            self.assertFalse(package.is_msvc_x64(contract.replace('x64', 'ARM64')))
            self.assertFalse(package.is_msvc_x64(contract.replace('MSVC', 'Clang')))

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
