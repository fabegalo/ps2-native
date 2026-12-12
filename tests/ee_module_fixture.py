"""Build public synthetic EE modules through the production SDK generator."""
from pathlib import Path
import hashlib
import struct
import subprocess
import sys

tool, output = Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve()
# moved: a relocatable module (jal to its own function, lui/addiu of its address) that runs wherever
# the test places it; live.txt lists the words a loader rewrites.
for name, words, live in (
    # PMULTH, VMAX / VMINI (vector, x broadcast, I), and Q reads before/after VWAITQ and at issue 6/7.
    ('vector', (0x70221f09, 0x4be208eb, 0x4be2092f, 0x4be20950, 0x4be20994, 0x4be009dd,
                0x4be00a1f, 0x4a0a4bbc, 0x4b0002e0, 0x4a0003bf, 0x4b000320,
                0x4a0f4bbc, 0, 0, 0, 0, 0, 0x4b000360, 0x4b0003a0, 0x03e00008, 0), None),
    ('branch', (0x10000003, 0, 0xffffffff, 0x0fffffff, 0x2402002a, 0x03e00008, 0), None),
    ('likely', (0x50850003, 0x24020063, 0x03e00008, 0, 0x2402002a, 0x03e00008, 0), None),
    ('nested', (0x10800007, 0x14a0000a, 0x24420001, 0x24630001, 0x03e00008, 0, 0, 0,
                0x24420002, 0x24630002, 0x03e00008, 0,
                0x24420004, 0x24630004, 0x03e00008, 0), None),
    ('quad', (0x3c080001, 0x3508000b, 0x79090000, 0x3c0a0001,
              0x354a002b, 0x7d490000, 0x03e00008, 0), None),
    ('moved', (0x0c080004, 0, 0x02000008, 0, 0x3c020020, 0x24420010, 0x03e00008, 0),
     '2097152 1\n2097168 5\n2097172 6\n'),
):
    directory = output / name
    directory.mkdir(parents=True, exist_ok=True)
    image = struct.pack(f'<{len(words)}I', *words)
    identity = hashlib.sha256(image).hexdigest()
    (directory / 'image.bin').write_bytes(image)
    general = f'[general]\ninput="image.bin"\noutput="g"\nmodule_id="{identity}"\n'
    image_table = '[raw_image]\nload_address=2097152\nentry=2097152\n'
    if live:
        (directory / 'live.txt').write_text(live)
        general += 'live_immediates="live.txt"\nentry_points=["entry@0x200000", "entry@0x200010"]\n'
        image_table += 'relocatable=true\n'
    (directory / 'config.toml').write_text(general + image_table)
    result = subprocess.run([str(tool), 'config.toml'], cwd=directory,
                            capture_output=True, text=True, timeout=30)
    if result.returncode:
        raise RuntimeError(result.stdout + result.stderr)
    (directory / 'fixture.h').write_text(
        '#include "runtime/ee_aot.h"\n'
        f'extern const EeAotModule g_ps2EeAot_{identity};\n'
        f'inline const EeAotModule& {name}_module() {{ return g_ps2EeAot_{identity}; }}\n')
