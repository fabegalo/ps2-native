"""Require one immutable verified CI artifact for each supported native platform."""
import argparse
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


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--repository', required=True)
    parser.add_argument('--run-id', type=int, required=True)
    parser.add_argument('--version', required=True)
    args = parser.parse_args()
    path = 'repos/' + args.repository + '/actions/runs/' + str(args.run_id) + '/artifacts?per_page=100'
    result = subprocess.check_output(['gh', 'api', path], text=True)
    for name in verify_artifacts(json.loads(result)['artifacts'], args.version):
        print('Verified artifact: ' + name)
