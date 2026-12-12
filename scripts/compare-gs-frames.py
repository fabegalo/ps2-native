"""Compare the P6 frames exported by ps2n-gs-replay or PS2N_GS_SHOT."""
import argparse
from contextlib import nullcontext
import os
from pathlib import Path
import sys


def dimensions(stream):
    if stream.readline(4) != b'P6\n':
        raise ValueError('expected a binary P6 frame')
    w, h = map(int, stream.readline(32).split())
    if not (0 < w <= 16384 and 0 < h <= 16384 and w * h <= 32 * 1024 * 1024):
        raise ValueError('invalid or oversized frame')
    if stream.readline(5) != b'255\n':
        raise ValueError('expected 8-bit channels')
    return w, h


def compare(a, b, output):
    with a.open('rb') as left, b.open('rb') as right:
        w, h = dimensions(left)
        if (w, h) != dimensions(right):
            raise ValueError('different frame dimensions')
        size = 3 * w * h
        if any(os.fstat(f.fileno()).st_size - f.tell() != size for f in (left, right)):
            raise ValueError('incomplete frame or trailing bytes')
        changed = maximum = error = 0
        with output.open('xb') if output else nullcontext() as heat:
            if heat:
                heat.write(f'P6\n{w} {h}\n255\n'.encode())
            for _ in range(h):
                x, y = left.read(3*w), right.read(3*w)
                if len(x) != 3*w or len(y) != 3*w:
                    raise ValueError('short frame read')
                row = bytearray(3*w) if heat else None
                if x != y or heat:
                    for i in range(0, 3*w, 3):
                        r, g, b = (abs(x[j] - y[j]) for j in range(i, i+3))
                        peak = max(r, g, b)
                        changed += peak != 0
                        maximum = max(maximum, peak)
                        error += r + g + b
                        if heat:
                            grey = sum(x[i:i+3]) // 6
                            row[i:i+3] = bytes((min(255, 96+peak*4), 0, 0) if peak else (grey,)*3)
                if heat:
                    heat.write(row)
        print(f'{a.name}: {w}x{h} changed={changed}/{w*h} ({changed*100/(w*h):.5f}%) '
              f'max={maximum} mean={error/size:.6f}')
        return changed != 0


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('reference', type=Path)
    parser.add_argument('candidate', type=Path)
    parser.add_argument('--map', type=Path, help='write a new PPM highlighting mismatched pixels in red')
    args = parser.parse_args()
    if args.reference.is_dir() or args.candidate.is_dir():
        if args.map:
            parser.error('choose one frame to export its difference map')
        frames = sorted(p.name for p in args.reference.glob('*.ppm'))
        if not frames or frames != sorted(p.name for p in args.candidate.glob('*.ppm')):
            parser.error('expected matching, nonempty sets of PPM frames')
        failures = sum(compare(args.reference / name, args.candidate / name, None) for name in frames)
        print(f'frames={len(frames)} different={failures}')
        return int(failures != 0)
    return int(compare(args.reference, args.candidate, args.map))


if __name__ == '__main__':
    try:
        sys.exit(main())
    except (OSError, ValueError) as exc:
        print(exc, file=sys.stderr)
        sys.exit(2)
