#!/usr/bin/env python3
"""Verify a staged alpha against its manifest without running its binaries."""
import argparse
import hashlib
import json
import struct
from pathlib import Path


def verify(root):
    root = root.resolve()
    manifest = json.loads((root / 'package-manifest.json').read_text(encoding='utf-8'))
    if manifest['format'] != 1 or manifest['platform'] != 'windows-x64':
        raise ValueError('Unsupported package format/platform')
    expected = set(manifest['files']) | {'package-manifest.json'}
    actual = {p.relative_to(root).as_posix() for p in root.rglob('*') if p.is_file()}
    if actual != expected:
        raise ValueError('Package file set differs from its manifest')
    for name, want in manifest['files'].items():
        path = root / name
        if path.is_symlink() or not path.resolve().is_relative_to(root):
            raise ValueError('Unsafe package path: ' + name)
        with path.open('rb') as stream:
            have = hashlib.file_digest(stream, 'sha256').hexdigest()
        if have != want:
            raise ValueError('Package file missing or modified: ' + name)
        if path.suffix.lower() in {'.exe', '.dll', '.pyd'}:
            with path.open('rb') as stream:
                dos = stream.read(64)
                if len(dos) != 64 or dos[:2] != b'MZ':
                    raise ValueError('Invalid Windows binary: ' + name)
                stream.seek(struct.unpack_from('<I', dos, 60)[0])
                pe = stream.read(6)
            if len(pe) != 6 or pe[:4] != b'PE\0\0' or struct.unpack_from('<H', pe, 4)[0] != 0x8664:
                raise ValueError('Non-x64 Windows binary: ' + name)
    return manifest


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('package', type=Path)
    args = parser.parse_args()
    result = verify(args.package)
    print(f"Verified {len(result['files'])} files: {result['version']} ({result['platform']})")
