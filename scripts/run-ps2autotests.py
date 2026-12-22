#!/usr/bin/env python3
"""Run the pinned ps2autotests EE programs through ps2n (PS2Recomp AOT) and compare with hardware output.

Fetches the hash-locked archive once (out/dependencies), never runs archive scripts, prepares each ELF as
its own native program with `ps2n prepare <elf>`, runs it under a timeout and diffs stdout's
"-- TEST BEGIN" ... "-- TEST END" block against the reference .expected file (ISC, unknownbrackets).
"""
import argparse
from concurrent.futures import ThreadPoolExecutor
import difflib
import hashlib
import io
import json
import subprocess
import sys
import tarfile
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
DEFAULT_TESTS = ("alu", "ee/branch", "branchdelay", "lsu", "lsudelay", "ee/muldiv", "funnel",
                 "arithmetic", "compare", "convert", "fcr", "ee_fpu/muldiv", "sqrt",
                 "vu0_macro/integer", "transfer", "triace", "lower/branch", "lower/integer", "random", "clip", "efu", "fdivdelay")


def fetch(lock):
    archive = ROOT / "out/dependencies/ps2autotests.tar.gz"
    if archive.exists():
        data = archive.read_bytes()
    else:
        with urllib.request.urlopen(lock["url"], timeout=30) as response:
            data = response.read(8 << 20)
    if hashlib.sha256(data).hexdigest() != lock["sha256"]:
        raise RuntimeError("ps2autotests archive hash mismatch")
    archive.parent.mkdir(parents=True, exist_ok=True)
    if not archive.exists():
        archive.write_bytes(data)
    target = ROOT / "out/ps2autotests"
    prefix = "ps2autotests-" + lock["commit"] + "/"
    with tarfile.open(fileobj=io.BytesIO(data)) as tar:
        for name, expected in lock["files"].items():
            if Path(name).is_absolute() or ".." in Path(name).parts:
                raise RuntimeError("unsafe locked path " + name)
            content = tar.extractfile(prefix + name).read()
            if hashlib.sha256(content).hexdigest() != expected:
                raise RuntimeError("test input hash mismatch: " + name)
            path = target / name
            if not path.exists() or path.read_bytes() != content:
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(content)
    return target


def block(text):
    lines = text.replace("\r", "").split("\n")
    try:
        begin = lines.index("-- TEST BEGIN")
    except ValueError:
        return None
    end = lines.index("-- TEST END", begin) if "-- TEST END" in lines[begin:] else len(lines)
    return lines[begin:end + 1]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("tests", nargs="*", default=DEFAULT_TESTS, help="names of hash-locked EE tests")
    parser.add_argument("--build", type=Path, default=ROOT / "out/build",
                        help="build tree whose ps2n, prepared games and console state are used")
    parser.add_argument("--ps2n", type=Path, help="default: ps2n.exe in <build>/candidate or <build>")
    parser.add_argument("--timeout", type=int, default=60)
    parser.add_argument("--jobs", type=int, default=4, help="tests running at once, after all are prepared in turn")
    options = parser.parse_args()
    lock = json.loads((ROOT / "deps.lock.json").read_text(encoding="utf-8"))["ps2autotests"]
    tests = fetch(lock)
    build = options.build.resolve()
    ps2n = options.ps2n or next((d / "ps2n.exe" for d in (build / "candidate", build) if (d / "ps2n.exe").exists()),
                                build / "ps2n.exe")
    games = build / "games"
    (build / "ps2autotests").mkdir(parents=True, exist_ok=True)
    failed = 0
    prepared = []
    for test in options.tests:
        # "muldiv" or, where names repeat across folders, "ee_fpu/muldiv".
        matches = [path for path in lock["files"] if path.endswith("/" + test + ".elf")]
        if len(matches) != 1:
            parser.error("unknown or ambiguous locked test: " + test)
        elf = tests / matches[0]
        name = "".join(c for c in test if c.isalnum())  # prepared game ids keep letters and digits only
        if "/" in test:
            # A folder-qualified test gets its own ELF name, so its prepared game does not reuse another's.
            copy = ROOT / "out/ps2autotests/elf" / (test.replace("/", "_") + ".elf")
            copy.parent.mkdir(parents=True, exist_ok=True)
            if not copy.exists() or copy.read_bytes() != elf.read_bytes():
                copy.write_bytes(elf.read_bytes())
            expected_path = elf.with_suffix(".expected")
            elf = copy
        else:
            expected_path = elf.with_suffix(".expected")
        game = games / ("elf-" + name + "elf")
        log = build / "ps2autotests" / (name + ".prepare.log")
        if not (game / "game.txt").exists():
            with open(log, "wb") as out:
                if subprocess.run([ps2n, "prepare", elf], stdout=out, stderr=subprocess.STDOUT).returncode:
                    print(f"{name}: PREPARE FAILED (see {log})"); failed += 1; continue
        elif subprocess.run([ps2n, "build", game], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL).returncode:
            print(f"{name}: BUILD FAILED"); failed += 1; continue
        prepared.append((name, elf, game, expected_path))

    def run(name, elf, game, expected_path):
        exe = next(p for p in (build / "candidate", build)
                   if (p / f"ps2n-game-elf-{name}elf.exe").exists()) / f"ps2n-game-elf-{name}elf.exe"
        try:
            # Same arguments as `ps2n run`: the original IOP firmware serves fileio/tty for the program.
            meta = dict(line.split("=", 1) for line in (game / "game.txt").read_text(encoding="utf-8").splitlines() if "=" in line)
            args = [exe, elf.name, game / "disc.iso"]
            if meta.get("rom0"):
                args += ["--firmware"] + [meta[k] for k in ("rom0", "rom0_sha256", "console_profile", "nvm", "nvm_sha256")]
            # The console state (NVM, cards) is locked by the program using it: each test gets its own.
            state = build / "ps2autotests" / "console" / name
            state.mkdir(parents=True, exist_ok=True)
            args += ["--state-root", state]
            # Guest stdout (IOP tty) only; runtime and renderer diagnostics go to stderr.
            result = subprocess.run(args, cwd=game / "cd", stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                                    timeout=options.timeout)
        except subprocess.TimeoutExpired as error:
            result = error
        stdout = (result.stdout or b"").decode(errors="replace")
        (build / "ps2autotests" / (name + ".stdout")).write_text(stdout, encoding="utf-8")
        expected = block(expected_path.read_text(encoding="utf-8"))
        actual = block(stdout)
        if actual == expected:
            print(f"{name}: PASS ({len(expected)} lines)")
            return True
        if actual is None:
            print(f"{name}: FAIL, no test output")
        else:
            diff = list(difflib.unified_diff(expected, actual, "expected", "actual", lineterm="", n=0))
            print(f"{name}: FAIL, {sum(l.startswith('-') and not l.startswith('---') for l in diff)} line(s) differ")
            print("\n".join(diff[:20]))
        return False

    with ThreadPoolExecutor(max(1, options.jobs)) as pool:
        failed += sum(not passed for passed in pool.map(lambda entry: run(*entry), prepared))
    print(f"{len(options.tests) - failed}/{len(options.tests)} passed")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
