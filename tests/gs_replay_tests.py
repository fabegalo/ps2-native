"""Exercise the offline Vulkan replayer with two synthetic GS VBlanks."""
from pathlib import Path
import math
import os
import re
import struct
import subprocess
import sys
import tempfile


executable = Path(sys.argv[1]).resolve()
environment = dict(os.environ, PGS_SKIP_COMPILATION_TASKS='1')
with tempfile.TemporaryDirectory(prefix='ps2n-gs-replay-') as temporary:
    capture = Path(temporary) / 'scene-\u6e2c\u8a66-\u00e1.gs'
    vram_size = 4 * 1024 * 1024
    header = struct.pack('<9I', 9, vram_size + 448, *([0] * 7))
    state = struct.pack('<I', 8) + bytes(360 + vram_size + 80) + struct.pack('<f', 1)
    # An empty GIF tag still represents an actual transfer before each VBlank.
    frame = b'\x00\x00' + struct.pack('<I', 16) + bytes(16) + b'\x01\x00'
    capture.write_bytes(struct.pack('<II', 0xffffffff, len(header)) + header + state + bytes(8192))

    def run(arguments, expected):
        result = subprocess.run([str(executable), *map(str, arguments)],
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                env=environment, timeout=45)
        output = result.stdout.decode('utf-8', errors='replace')
        assert len(result.stdout) < 1024 * 1024, 'replayer exceeded the diagnostic output limit'
        assert result.returncode == expected, output[-4000:]
        return output

    run(['--help'], 0)
    run([capture, '--iterations', '1'], 1)
    run([capture, '--iterations', '0'], 1)
    run([capture.with_suffix('.missing'), '--iterations', '2'], 1)
    run([capture, '--iterations', '2'], 1)  # No frames must not produce infinity or success.
    with capture.open('ab') as output:
        output.write(frame * 2)
    output = run(['--iterations', '8', capture], 0)
    assert 'Measured VBlanks: 14 (8 passes, first pass excluded)' in output, output[-4000:]
    metric = re.search(r'Total time per VBlank: ([0-9.]+) ms', output)
    assert metric and math.isfinite(float(metric[1])) and float(metric[1]) > 0, output[-4000:]
    assert 'Unimplemented ReadFIFO' not in output
    privileged = bytearray(8192)
    for offset, value in [(0x00, 1 | (1 << 5) | (255 << 8)),
                          (0x10, (32 << 3) | (2 << 13)), (0x70, 1 << 9),
                          (0x80, 636 | (25 << 12) | (3 << 23) | (255 << 32) | (63 << 44))]:
        struct.pack_into('<Q', privileged, offset, value)

    def sprite(colour):
        # Same PACKED A+D sprite as parallel_gs_tests.cpp, with two distinct colours.
        commands = [(1 << 16, 0x4c), (1 << 32, 0x4e),
                    ((63 << 16) | (63 << 48), 0x40), (0, 0x18),
                    ((1 << 16) | (1 << 17), 0x47), (1, 0x1a), (6, 0),
                    ((0x3f800000 << 32) | colour, 1),
                    ((4 * 16) | ((6 * 16) << 16), 5),
                    ((20 * 16) | ((18 * 16) << 16), 5)]
        packet = struct.pack('<QQ', 10 | (1 << 15) | (1 << 60), 0xe)
        packet += b''.join(struct.pack('<QQ', *command) for command in commands)
        return b'\x00\x00' + struct.pack('<I', len(packet)) + packet + b'\x01\x00'

    capture.write_bytes(struct.pack('<II', 0xffffffff, len(header)) + header + state + privileged
                        + sprite(0x80563412) + sprite(0x80123456))
    frame_output = Path(temporary) / 'frame-\u6e2c\u8a66.ppm'
    output = run([capture, '--iterations', '3', '--frame-output', frame_output, '--timestamps'], 0)
    checks = re.findall(r'Verify pass=(\d+) frame=(\d+) size=(\d+)x(\d+) rgb=([0-9a-f]+) vram=([0-9a-f]+)', output)
    assert len(checks) == 6, output[-4000:]
    for index, check in enumerate(checks):
        assert tuple(map(int, check[:2])) == (index // 2, index % 2 + 1), checks
        assert int(check[2]) > 0 and int(check[3]) > 0, checks
        assert check[2:] == checks[index % 2][2:], checks
    assert checks[0][4] != checks[1][4] and checks[0][5] != checks[1][5], checks
    categories = re.findall(r'GPU category (\d+): ([0-9.]+) ms per VBlank', output)
    assert len(categories) == 9 and all(math.isfinite(float(value)) for _, value in categories), output[-4000:]
    assert 'Replay CPU/submit:' in output and 'this run is not a benchmark' in output
    image = frame_output.read_bytes()
    magic, dimensions, maximum, rgb = image.split(b'\n', 3)
    width, height = map(int, dimensions.split())
    assert magic == b'P6' and maximum == b'255' and len(rgb) == width * height * 3
    assert b'\x56\x34\x12' in rgb, 'exported frame lost the second sprite colour'
    rgb_hash = 14695981039346656037
    for value in rgb:
        rgb_hash = ((rgb_hash ^ value) * 1099511628211) & ((1 << 64) - 1)
    assert rgb_hash == int(checks[1][4], 16), 'frame export differs from verified GPU pixels'
    run([capture, '--iterations', '2', '--frame-output', frame_output], 1)
    assert frame_output.read_bytes() == image, 'existing image was overwritten'
print('GS replay CLI: inputs, frame counts, pixels/VRAM restoration and GPU timestamps passed')
