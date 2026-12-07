#!/usr/bin/env python3
"""Verify native package/SDK files, confined links and executable architectures."""
import argparse
import hashlib
import json
import struct
from pathlib import Path, PurePosixPath

PLATFORMS = {
    'windows-x64': ('pe', 0x8664), 'windows-arm64': ('pe', 0xaa64),
    'linux-x64': ('elf', 62), 'linux-arm64': ('elf', 183),
    'macos-x64': ('macho', 0x01000007), 'macos-arm64': ('macho', 0x0100000c),
}


def verify_binary(path, name, target):
    kind, machine = PLATFORMS[target]
    with path.open('rb') as stream:
        header = stream.read(64)
        if header[:2] == b'MZ':
            if len(header) < 64:
                raise ValueError('Invalid Windows binary: ' + name)
            stream.seek(struct.unpack_from('<I', header, 60)[0])
            pe = stream.read(6)
            if kind != 'pe' or len(pe) != 6 or pe[:4] != b'PE\0\0' or struct.unpack_from('<H', pe, 4)[0] != machine:
                raise ValueError('Non-' + target.split('-')[1] + ' Windows binary: ' + name)
        elif header[:4] == b'\x7fELF':
            if kind != 'elf' or len(header) < 20 or header[4:6] != b'\x02\x01' or struct.unpack_from('<H', header, 18)[0] != machine:
                raise ValueError('ELF platform mismatch: ' + name)
        elif header[:4] == b'\xcf\xfa\xed\xfe':
            if kind != 'macho' or struct.unpack_from('<I', header, 4)[0] != machine:
                raise ValueError('Mach-O platform mismatch: ' + name)
        elif header[:4] in {b'\xca\xfe\xba\xbe', b'\xca\xfe\xba\xbf'}:
            count = struct.unpack_from('>I', header, 4)[0]
            if count > 16:
                raise ValueError('Invalid universal Mach-O: ' + name)
            stride = 32 if header[:4] == b'\xca\xfe\xba\xbf' else 20
            stream.seek(8)
            entries = stream.read(count * stride)
            cpus = {struct.unpack_from('>I', entries, i * stride)[0] for i in range(count)}
            if kind != 'macho' or machine not in cpus:
                raise ValueError('Universal Mach-O platform mismatch: ' + name)
        elif kind == 'pe' and path.suffix.lower() in {'.exe', '.dll', '.pyd'}:
            raise ValueError('Invalid Windows binary: ' + name)


def verify(root, sdk=False):
    root = root.resolve()
    manifest_name = 'ps2n-sdk.json' if sdk else 'package-manifest.json'
    manifest = json.loads((root / manifest_name).read_text(encoding='utf-8'))
    if manifest['format'] != 1 or manifest['platform'] not in PLATFORMS:
        raise ValueError('Unsupported package format/platform')
    links = manifest.get('links', {})
    expected = set(manifest['files']) | set(links) | {manifest_name}
    actual = {p.relative_to(root).as_posix() for p in root.rglob('*') if p.is_file() or p.is_symlink()}
    if actual != expected:
        raise ValueError('Package file set differs from its manifest')
    for name in expected:
        relative = PurePosixPath(name)
        path = root / name
        if relative.is_absolute() or '..' in relative.parts or not path.resolve().is_relative_to(root):
            raise ValueError('Unsafe package path: ' + name)
        if name in links:
            target = Path(links[name])
            if target.is_absolute() or not path.is_symlink() or path.readlink() != target:
                raise ValueError('Package link missing or modified: ' + name)
            continue
        if path.is_symlink():
            raise ValueError('Unexpected package link: ' + name)
        if name == manifest_name:
            continue
        with path.open('rb') as stream:
            have = hashlib.file_digest(stream, 'sha256').hexdigest()
        if have != manifest['files'][name]:
            raise ValueError('Package file missing or modified: ' + name)
        verify_binary(path, name, manifest['platform'])
    return manifest


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('package', type=Path)
    parser.add_argument('--sdk', action='store_true')
    args = parser.parse_args()
    result = verify(args.package, args.sdk)
    print(f"Verified {len(result['files'])} files: {result.get('version', 'SDK')} ({result['platform']})")
