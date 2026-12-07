"""Preserve Unicode paths in Ninja's UTF-8 response files for the MSVC linker."""
from pathlib import Path
import subprocess
import sys

for argument in sys.argv[1:]:
    if argument.startswith('@'):
        path = Path(argument[1:])
        data = path.read_bytes()
        if not data.startswith((b'\xff\xfe', b'\xfe\xff')):
            path.write_bytes(data.decode('utf-8-sig').encode('utf-16'))
raise SystemExit(subprocess.call(sys.argv[1:]))
