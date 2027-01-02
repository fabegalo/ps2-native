"""Hash-locked downloads shared by release packaging and the CMake bootstrap."""
import hashlib
from pathlib import Path
import urllib.request


def sha(path):
    with path.open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def cached_download(entry, directory):
    directory.mkdir(parents=True, exist_ok=True)
    archive = directory / entry.get('filename', Path(entry['url']).name)
    if not archive.exists():
        temporary = archive.with_suffix(archive.suffix + '.pending')
        try:
            with urllib.request.urlopen(entry['url'], timeout=60) as source, temporary.open('wb') as output:
                count = 0
                while data := source.read(1024 * 1024):
                    count += len(data)
                    if count > 256 * 1024 * 1024:
                        raise ValueError('Dependency download exceeds its size limit')
                    output.write(data)
            if sha(temporary) != entry['sha256']:
                raise ValueError('Dependency download hash mismatch: ' + archive.name)
            temporary.replace(archive)
        finally:
            temporary.unlink(missing_ok=True)
    if sha(archive) != entry['sha256']:
        raise ValueError('Dependency cache hash mismatch: ' + archive.name)
    return archive
