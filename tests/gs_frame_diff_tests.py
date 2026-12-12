"""Exact scanout comparison, missing frames, malformed inputs and protected output."""
from pathlib import Path
import subprocess
import sys
import tempfile

tool = Path(__file__).resolve().parents[1] / 'scripts/compare-gs-frames.py'


def run(expected, *args):
    p = subprocess.run([sys.executable, tool, *args], capture_output=True, timeout=5)
    assert p.returncode == expected, (p.stdout, p.stderr)
    return p.stdout


with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    a, b = root / 'a', root / 'b'
    a.mkdir()
    b.mkdir()
    run(2, a, b)
    left, right, heat = a / '1.ppm', b / '1.ppm', root / 'dif-\u6e2c.ppm'
    image = b'P6\n2 1\n255\n' + bytes([20, 10, 30, 0, 0, 0])
    left.write_bytes(image)
    run(2, a, b)
    right.write_bytes(image)
    assert b'different=0' in run(0, a, b)
    right.write_bytes(image[:-1] + b'\x06')
    assert b'changed=1/2' in run(1, left, right, '--map', heat)
    assert heat.read_bytes() == image[:-6] + bytes([10, 10, 10, 120, 0, 0])
    assert b'max=6 mean=1.000000' in run(1, a, b)
    run(2, left, right, '--map', left)
    assert left.read_bytes() == image
    for invalid in (image[:-1], image+b'x', image.replace(b'2 1', b'1 2'), b'P6\n65535 65535\n255\n'):
        right.write_bytes(invalid)
        run(2, left, right)
