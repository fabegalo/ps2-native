"""Fetch or verify the immutable device sources recorded in deps.lock.json."""
import argparse
import hashlib
import json
from pathlib import Path, PurePosixPath
import subprocess
import tarfile
import urllib.request


def tree_hash(directory, excluded=()):
    digest = hashlib.sha256()
    # Case-sensitive POSIX order: WindowsPath sorting ignores case and differs from Linux/macOS.
    for path in sorted(directory.rglob('*'), key=lambda item: item.relative_to(directory).as_posix()):
        relative = path.relative_to(directory)
        if any(relative.is_relative_to(item) for item in excluded):
            continue
        if path.is_file():
            digest.update(relative.as_posix().encode() + b'\0')
            digest.update(hashlib.sha256(path.read_bytes()).digest())
    return digest.hexdigest()


def component_patches(entry):
    """Ordered patch steps; each records the tree hash it applies to. A single 'patch' is one step."""
    return entry.get('patches') or ([entry['patch']] if 'patch' in entry else [])


def apply_component_patch(root, directory, entry, excluded):
    steps = component_patches(entry)
    bases = [step['base_tree_sha256'] for step in steps]
    current = tree_hash(directory, excluded)
    if current not in bases:
        raise RuntimeError(f"Component patch base mismatch: {directory}; preserving existing files")
    # A tree prepared with an earlier lock resumes from the first step it has not received yet.
    applied = []
    try:
        for index in range(bases.index(current), len(steps)):
            if index > bases.index(current) and tree_hash(directory, excluded) != bases[index]:
                raise RuntimeError(f"Component patch step mismatch: {steps[index]['file']}")
            # core.eol=lf: text=auto would give patched files the host line ending and a per-OS tree hash.
            args = ['git', '-c', 'core.autocrlf=false', '-c', 'core.eol=lf', 'apply', '--directory',
                    entry['directory'], str(root / steps[index]['file'])]
            subprocess.run(args + ['--check'], cwd=root, check=True)
            subprocess.run(args, cwd=root, check=True)
            applied.append(args)
        if tree_hash(directory, excluded) != entry['tree_sha256']:
            raise RuntimeError(f"Component patch result mismatch: {directory}; restored base")
    except (RuntimeError, subprocess.CalledProcessError):
        for args in reversed(applied):
            subprocess.run(args + ['--reverse'], cwd=root, check=True)
        raise


def main(root=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--check', action='store_true', help='Verify without downloading or writing')
    parser.add_argument('--group', choices=('pcsx2_devices', 'graphics_devices', 'host_libraries'), default='pcsx2_devices')
    args = parser.parse_args()
    root = Path(root) if root is not None else Path(__file__).resolve().parents[1]
    entries = json.loads((root / 'deps.lock.json').read_text())[args.group]
    directories = {(root / entry['directory']).resolve() for entry in entries}
    for entry in entries:
        directory = root / entry['directory']
        for patch in component_patches(entry):
            if hashlib.sha256((root / patch['file']).read_bytes()).hexdigest() != patch['sha256']:
                raise RuntimeError(f"Component patch hash mismatch: {patch['file']}")
        excluded = tuple(Path(item) for item in entry.get('excluded_directories', []))
        for item in excluded:
            if item.is_absolute() or '..' in item.parts or (directory / item).resolve() not in directories:
                raise RuntimeError('Excluded device directory must have its own locked entry')
        if directory.exists():
            if tree_hash(directory, excluded) != entry['tree_sha256']:
                if component_patches(entry) and not args.check:
                    apply_component_patch(root, directory, entry, excluded)
                else:
                    raise RuntimeError(f"Modified or incomplete component: {directory}; preserving existing files")
            print(f"Verified {entry['name']}")
            continue
        if args.check:
            raise RuntimeError(f"Missing {directory}; run scripts/fetch-pcsx2-components.py")
        archive = root / entry['archive']
        archive.parent.mkdir(parents=True, exist_ok=True)
        if not archive.exists():
            partial = archive.with_suffix(archive.suffix + '.part')
            try:
                with urllib.request.urlopen(entry['url'], timeout=90) as source, partial.open('wb') as output:
                    total = 0
                    while block := source.read(1024 * 1024):
                        total += len(block)
                        if total > entry['archive_bytes']:
                            raise RuntimeError('Archive exceeds locked size')
                        output.write(block)
                if hashlib.sha256(partial.read_bytes()).hexdigest() != entry['sha256']:
                    raise RuntimeError('Downloaded archive hash mismatch')
                partial.replace(archive)
            finally:
                partial.unlink(missing_ok=True)
        if hashlib.sha256(archive.read_bytes()).hexdigest() != entry['sha256']:
            raise RuntimeError(f"Archive hash mismatch: {archive}")
        if archive.suffix == '.7z':
            names = subprocess.check_output(['tar', '-tf', str(archive)], text=True).splitlines()
            for name in names:
                path = PurePosixPath(name.replace('\\', '/'))
                if path.is_absolute() or '..' in path.parts or ':' in name:
                    raise RuntimeError('Unsafe archive path')
            directory.mkdir(parents=True)
            subprocess.run(['tar', '-xf', str(archive), '-C', str(directory)], check=True)
        else:
            directory.mkdir(parents=True)
            with tarfile.open(archive, 'r:gz') as source:
                for member in source:
                    parts = PurePosixPath(member.name).parts[1:]
                    if not parts or '..' in parts or not member.isfile():
                        continue
                    if entry['name'] == 'components':
                        if parts[0] == 'ext' and len(parts) > 1 and parts[1] in ('kzgs', 'kzspu2'):
                            parts = parts[1:]
                        elif len(parts) != 1 or not parts[0].startswith('LICENSE'):
                            continue
                    target = directory.joinpath(*parts)
                    if not target.resolve().is_relative_to(directory.resolve()):
                        raise RuntimeError('Unsafe archive path')
                    target.parent.mkdir(parents=True, exist_ok=True)
                    target.write_bytes(source.extractfile(member).read())
        if component_patches(entry):
            apply_component_patch(root, directory, entry, excluded)
        if tree_hash(directory, excluded) != entry['tree_sha256']:
            raise RuntimeError(f"Extracted component differs from locked source: {directory}")
        print(f"Prepared {entry['name']}")


if __name__ == '__main__':
    main()
