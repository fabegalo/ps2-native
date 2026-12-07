"""Require one immutable verified CI artifact for each supported native platform."""
import argparse
import hashlib
import importlib.util
import json
import re
from pathlib import Path
import subprocess

spec = importlib.util.spec_from_file_location('package_verifier', Path(__file__).with_name('verify-package.py'))
verifier = importlib.util.module_from_spec(spec)
spec.loader.exec_module(verifier)


def verify_artifacts(artifacts, version):
    expected = {'ps2-native-' + version + '-' + platform for platform in verifier.PLATFORMS}
    candidates = [item for item in artifacts if item['name'].startswith('ps2-native-' + version + '-')]
    if {item['name'] for item in candidates} != expected or len(candidates) != len(expected):
        raise ValueError('The run must contain all six native package artifacts, without duplicates')
    for item in candidates:
        if item.get('expired') or item['size_in_bytes'] <= 0 or not re.fullmatch(r'sha256:[0-9a-f]{64}', item.get('digest', '') or ''):
            raise ValueError('Artifact missing, expired or incomplete: ' + item['name'])
    return sorted(expected)


def verify_assets(directory, version, remote=None):
    archives = {'ps2-native-' + version + '-' + platform + ('.tar.gz' if platform.startswith('linux-') else '.zip')
                for platform in verifier.PLATFORMS}
    expected = archives | {name + '.sha256' for name in archives}
    actual = {path.name for path in directory.iterdir()}
    if actual != expected or any(not (directory / name).is_file() or (directory / name).is_symlink() for name in expected):
        raise ValueError('Release requires exactly six archives and their checksums')
    files = {}
    for name in sorted(expected):
        path = directory / name
        with path.open('rb') as stream:
            files[name] = {'size': path.stat().st_size, 'digest': 'sha256:' + hashlib.file_digest(stream, 'sha256').hexdigest()}
    for name in archives:
        if files[name]['size'] <= 0 or (directory / (name + '.sha256')).read_text(encoding='ascii') != files[name]['digest'][7:] + '  ' + name + '\n':
            raise ValueError('Release archive checksum mismatch: ' + name)
    if remote is not None:
        if len(remote) != len(expected) or {item['name'] for item in remote} != expected:
            raise ValueError('Uploaded release asset set differs from the verified packages')
        for item in remote:
            if item['size'] != files[item['name']]['size'] or item.get('digest') != files[item['name']]['digest']:
                raise ValueError('Uploaded release asset differs: ' + item['name'])
    return sorted(expected)


def draft_assets(repository, tag):
    # Draft tags are found by gh's GraphQL lookup, not REST's published-tag endpoint.
    lookup = json.loads(subprocess.check_output(['gh', 'release', 'view', tag, '--repo', repository,
                                                '--json', 'apiUrl,isDraft'], text=True))
    if not lookup['isDraft']:
        raise ValueError('Only an unpublished draft may pass the publication gate')
    release = json.loads(subprocess.check_output(['gh', 'api', lookup['apiUrl']], text=True))
    if not release['draft']:
        raise ValueError('Release was published before the draft verification completed')
    return release['assets']


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--repository', required=True)
    parser.add_argument('--run-id', type=int, required=True)
    parser.add_argument('--version', required=True)
    parser.add_argument('--assets', type=Path)
    parser.add_argument('--release-tag', help='Verify uploaded draft assets without publishing')
    args = parser.parse_args()
    path = 'repos/' + args.repository + '/actions/runs/' + str(args.run_id) + '/artifacts?per_page=100'
    result = subprocess.check_output(['gh', 'api', path], text=True)
    for name in verify_artifacts(json.loads(result)['artifacts'], args.version):
        print('Verified artifact: ' + name)
    if args.release_tag and not args.assets:
        parser.error('--release-tag requires --assets')
    if args.assets:
        remote = None
        if args.release_tag:
            if args.release_tag != 'v' + args.version:
                parser.error('Release tag must match the package version')
            remote = draft_assets(args.repository, args.release_tag)
        for name in verify_assets(args.assets, args.version, remote):
            print('Verified release asset: ' + name)
