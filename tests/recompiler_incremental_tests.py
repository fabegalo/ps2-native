"""A stub-to-guest change must preserve shared headers and unchanged output timestamps."""
from pathlib import Path
import struct
import subprocess
import sys
import tempfile


def elf(words=(0x03e00008, 0), table_flags=None,
        table_words=(0x100020, 0x100040, 0x100061, 0x200000, 0x100064), symbol=b'_start'):
    strings = b'\0' + symbol + b'\0'
    names = b'\0.text\0.symtab\0.strtab\0.shstrtab\0.data\0'
    data = bytearray(0x100)
    code_size = len(words) * 4
    data += struct.pack(f'<{len(words)}I', *words)
    symbols = len(data)
    data += bytes(16) + struct.pack('<IIIBBH', 1, 0x100000, code_size, 0x12, 0, 1)
    strtab = len(data)
    data += strings
    shstrtab = len(data)
    data += names
    data += bytes(-len(data) % 4)
    table = len(data)
    if table_flags is not None:
        data += struct.pack(f'<{len(table_words)}I', *table_words)
    sections = len(data)
    data += bytes(40)
    for section in (
        (1, 1, 6, 0x100000, 0x100, code_size, 0, 0, 16, 0),
        (7, 2 if table_flags is None else 1, 0, 0, symbols, 32, 3, 1, 4, 16),
        (15, 3, 0, 0, strtab, len(strings), 0, 0, 1, 0),
        (23, 3, 0, 0, shstrtab, len(names), 0, 0, 1, 0),
    ):
        data += struct.pack('<10I', *section)
    if table_flags is not None:
        data += struct.pack('<10I', 33, 1, table_flags, 0x200000, table,
                            len(table_words) * 4, 0, 0, 4, 0)
    ident = b'\x7fELF\x01\x01\x01' + bytes(9)
    struct.pack_into('<16sHHIIIIIHHHHHH', data, 0, ident, 2, 8, 1, 0x100000,
                     52, sections, 0x20924001, 52, 32, 1, 40, 5 + (table_flags is not None), 4)
    struct.pack_into('<8I', data, 52, 1, 0x100, 0x100000, 0x100000, code_size, code_size, 5, 16)
    return data


recompiler = str(Path(sys.argv[1]).resolve())
with tempfile.TemporaryDirectory(dir=sys.argv[2] if len(sys.argv) > 2 else None) as tmp:
    root = Path(tmp)
    (root / 'fixture.elf').write_bytes(elf())

    def run(handler, entry_points=''):
        (root / 'config.toml').write_text(
            '[general]\ninput = "fixture.elf"\noutput = "generated/"\n'
            f'stubs = ["{handler}@0x00100000"]\nentry_points = [{entry_points}]\n')
        result = subprocess.run([recompiler, 'config.toml'], cwd=root, capture_output=True,
                                text=True, timeout=30)
        assert result.returncode == 0, result.stdout + result.stderr
        return {p.name: (p.read_bytes(), p.stat().st_mtime_ns)
                for p in (root / 'generated').iterdir() if p.suffix in ('.h', '.cpp')}

    # An executable that kept its symbols: a known name replaces the routine only when the list says so.
    (root / 'named.elf').write_bytes(elf(symbol=b'sceGsResetGraph'))
    for option, replaced in (('', True), ('symbol_stubs = false\n', False)):
        (root / 'named.toml').write_text(
            f'[general]\n{option}input = "named.elf"\noutput = "named/"\nstubs = []\n')
        result = subprocess.run([recompiler, 'named.toml'], cwd=root, capture_output=True, text=True, timeout=30)
        assert result.returncode == 0, result.stdout + result.stderr
        text = ''.join(p.read_text() for p in (root / 'named').glob('*.cpp'))
        assert ('ps2_stubs::sceGsResetGraph(' in text) == replaced, (option, replaced)

    before = run('sceIpuSync')
    def describe():
        result = subprocess.run([recompiler, 'config.toml', '--describe-inputs', 'inputs.txt'],
                                cwd=root, capture_output=True, text=True, timeout=30)
        assert result.returncode == 0, result.stdout + result.stderr
        lines = (root / 'inputs.txt').read_text().splitlines()
        assert lines.pop(0) == 'ps2x-inputs-v1'
        return [(role, bytes.fromhex(path).decode()) for role, path in
                (line.split(' ', 1) for line in lines)]
    assert describe() == [('elf', 'fixture.elf'), ('output', 'generated/')]
    with (root / 'config.toml').open('a') as config:
        config.write('ghidra_output = "symbols map.csv"\n')
    assert describe() == [('elf', 'fixture.elf'), ('output', 'generated/'),
                          ('extra', 'symbols map.csv')]
    after = run('sceIpuInit')
    for name in ('ps2_recompiled_functions.h', 'ps2_recompiled_stubs.h'):
        assert before[name] == after[name], f'{name} invalidated unrelated objects'
    assert before['register_functions.cpp'] == after['register_functions.cpp']
    assert any(before.get(name) != value for name, value in after.items() if name.endswith('.cpp'))
    assert not any(b'ps2_stubs::sceIpuInit(' in value[0] for value in after.values())
    assert run('sceIpuInit') == after, 'Identical preparation rewrote generated output'
    learned = run('sceIpuInit', '"entry@0x00100004"')
    for name in ('ps2_recompiled_functions.h', 'ps2_recompiled_stubs.h'):
        assert learned[name] == after[name], f'Entry learning invalidated {name}'
    assert run('sceIpuInit', '"entry@0x00100004"') == learned
    # Standalone entry learning may change the catalogue without invalidating other owners.
    image = elf((0x03e00008, 0, 0, 0, 0x2402002a, 0x03e00008, 0, 0))
    struct.pack_into('<I', image, 0x100 + 8 * 4 + 16 + 8, 8)  # _start covers only JR/NOP.
    (root / 'fixture.elf').write_bytes(image)
    initial = run('sceIpuInit')
    expanded = run('sceIpuInit', '"entry@0x00100010"')
    assert initial['ps2_recompiled_functions.h'][0] != expanded['ps2_recompiled_functions.h'][0], \
        'Control did not add a standalone owner'
    owners = [name for name in initial if name.endswith('.cpp') and name != 'register_functions.cpp']
    assert owners, 'No unchanged owner control'
    for name in owners:
        assert initial[name] == expanded[name], f'Standalone learning rewrote {name}'
        assert b'ps2_recompiled_functions.h' not in expanded[name][0], f'{name} depends on the full catalogue'
        assert b'ps2_recompiled_stubs.h' not in expanded[name][0], f'{name} depends on unrelated stubs'
    # Always-taken branch chains have no sequential nested-branch continuation.
    chain = [0x10000007, 0x1000000a, 0x1000000d, 0x10000010, 0, 0, 0, 0]
    for value in range(1, 5):
        chain += [0x24020000 | value, 0x03e00008, 0, 0]
    for first in (0x10000007, 0x50000007):  # BEQ and BEQL, both always taken.
        chain[0] = first
        (root / 'fixture.elf').write_bytes(elf(chain))
        run('sceIpuInit')
    # Executable ELF sections can contain data after a tail jump. Unsupported words
    # keep an explicit execution trap, like other unsupported EE instructions.
    (root / 'fixture.elf').write_bytes(elf((0x08040004, 0, 0x10000001, 0x08040004,
                                           0x03e00008, 0)))
    tail_data = run('sceIpuInit')
    code = b'\n'.join(value[0] for name, value in tail_data.items() if name.endswith('.cpp'))
    assert b'throw std::runtime_error("Unsupported nested EE branch at 0x10000C raw=0x08040004")' in code, \
        'Unsupported embedded control flow lost its explicit execution error'
    # MFC0/ MTC0 Count use the one EE clock, including guest writes.
    (root / 'fixture.elf').write_bytes(elf((0x40024800, 0x40844800, 0x03e00008, 0)))
    count = run('sceIpuInit')
    code = b'\n'.join(value[0] for name, value in count.items() if name.endswith('.cpp'))
    assert b'runtime->readCop0Count()' in code
    assert b'runtime->writeCop0Count(GPR_U32(ctx, 4))' in code
    read_count = code.split(b'// 0x100000:', 1)[1].split(b'// 0x100004:', 1)[0]
    write_count = code.split(b'// 0x100004:', 1)[1].split(b'// 0x100008:', 1)[0]
    assert b'L_SET_GPR_S32(2, (int32_t)runtime->readCop0Count())' in read_count, \
        'Pure Count read needlessly spills the cached guest registers'
    assert b'PS2_CG_PUT(' not in read_count and b'PS2_RELOAD();' not in read_count
    assert b'PS2_CG_PUT(2);' in write_count and b'PS2_RELOAD();' in write_count, \
        'Count write lost its context synchronization'
    # Executable .data still contains callback tables on retail linker scripts.
    # Keep the same callable-shape and alignment checks used for ordinary data.
    words = [0x03e00008, 0] + [0] * 30
    for offset in (8, 16, 24):
        words[offset:offset + 4] = [0x27bdfff0, 0xffbf0000, 0x03e00008, 0x27bd0010]
    words[24:28] = [0x0c040000, 0x27bdfff0, 0x03e00008, 0x27bd0010]
    for flags in (3, 7, 6):  # W|A, W|A|X, and read-only A|X
        (root / 'fixture.elf').write_bytes(elf(words, flags))
        callbacks = run('sceIpuInit')
        registration = callbacks['register_functions.cpp'][0]
        for address in (b'0x100020', b'0x100040'):
            assert (address in registration) == (flags != 6), (flags, registration.decode())
        assert b'0x100060' not in registration, 'Unaligned data became a callback'
        assert b'0x100064' not in registration, 'A callback split a call from its delay slot'
        assert b'0x200000' not in registration, 'Table data became callable code'
    # Words of an executable .data that look like a routine, with a pointer to them, are still data.
    (root / 'fixture.elf').write_bytes(elf(words, 7,
        (0x100020, 0x200010, 0, 0, 0x27bdfff0, 0xffbf0000, 0x03e00008, 0x27bd0010)))
    registration = run('sceIpuInit')['register_functions.cpp'][0]
    end = int(registration.split(b'g_ps2RecompiledFunctionTableEnd = 0x', 1)[1].split(b'u', 1)[0], 16)
    assert b'{8u, ' in registration, 'A callback in an executable .data was lost'  # 0x100020
    assert end < 0x200000, 'Initialized data was translated as code'
    # GCC 2.x nonvirtual member pointers contain a signed this adjustment, index -1,
    # and a code pointer. An isolated descriptor needs no neighbouring callback.
    words = [0x03e00008, 0] + [0] * 126
    words[8:12] = [0x27bdfff0, 0xffbf0000, 0x03e00008, 0x27bd0010]
    words[32:34] = [0x03e00008, 0x0080102d]
    words[64:68] = [0x0c040000, 0x27bdfff0, 0x03e00008, 0x27bd0010]
    words[96:108] = [0x24420001] * 10 + [0x03e00008, 0]
    for flags, descriptor, target, expected in (
        (2, 0xffff0000, 0x100020, True),
        (3, 0xffff0010, 0x100020, True),
        (7, 0xfffffff0, 0x100080, True),
        (2, 0xffff0000, 0x100180, True),  # A longer leaf still has a reachable return.
        (6, 0xffff0000, 0x100020, False),
        (2, 0, 0x100020, False),  # Null member pointer.
        (2, 0x00010000, 0x100020, False),  # Virtual index, not a code pointer.
        (2, 0xffff0000, 0x100021, False),
        (2, 0xffff0000, 0x200000, False),
        (2, 0xffff0000, 0x1000c0, False),  # Padding is not a callable entry.
        (2, 0xffff0000, 0x100104, False),  # A call's delay slot is not an entry.
    ):
        (root / 'fixture.elf').write_bytes(elf(words, flags, (descriptor, target)))
        registration = run('sceIpuInit')['register_functions.cpp'][0]
        assert (f'0x{target:x}'.encode() in registration) == expected, \
            f'Member-pointer discovery flags={flags} descriptor={descriptor:x} target={target:x}'
    # A long virtual leaf can follow unreachable epilogue/padding instructions.
    # Two ordinary methods anchor its contiguous function-pointer table.
    words = [0x03e00008, 0] + [0] * 78
    for offset in (8, 16):
        words[offset:offset + 4] = [0x27bdfff0, 0xffbf0000, 0x03e00008, 0x27bd0010]
    words[24:28] = [0x0c040000, 0x27bdfff0, 0x03e00008, 0x27bd0010]
    words[28:32] = [0x27bd0010, 0, 0x27bd0010, 0]
    words[32:43] = [0x24420001] * 9 + [0x03e00008, 0]
    words[58:60] = [0x03e00008, 0]
    for target, expected in ((0x100080, True), (0x100081, False),
                             (0x1000c0, False), (0x100064, False), (0x200000, False)):
        (root / 'fixture.elf').write_bytes(elf(words, 2, (0x100020, 0x100040, target)))
        registration = run('sceIpuInit')['register_functions.cpp'][0]
        assert (f'0x{target:x}'.encode() in registration) == expected, \
            f'Anchored virtual leaf discovery target={target:x}'
    # A single ordinary neighbour does not establish a function-pointer table.
    (root / 'fixture.elf').write_bytes(elf(words, 2, (0x100040, 0x100080)))
    assert b'0x100080' not in run('sceIpuInit')['register_functions.cpp'][0]
    # Register locals: a counted loop keeps $v0 in a local; the back edge checkpoint and the return write it back.
    (root / 'fixture.elf').write_bytes(elf((0x24020003, 0x2442ffff, 0x1440fffe, 0, 0x0c040000, 0,
                                            0x03e00008, 0)))
    code = next(value[0] for name, value in run('sceIpuInit').items() if name.endswith('_0x100000.cpp'))
    assert b'#include "ps2_cg.h"' in code and b'uint64_t gpr2 = PS2_CG_LO(ctx, 2);' in code
    assert b'L_SET_GPR_S32(2, ' in code and b'SET_GPR_S32(ctx, 2' not in code
    assert b'if (runtime->eeCheckpointDue()) { PS2_CG_PUT(2); PS2_CG_PUT(31); return; }' in code
    assert b'PS2_CG_PUT(2);' in code.rsplit(b'goto label_100000;', 1)[1].split(b'jumpTarget')[0], \
        'The function returns without its registers in ctx'
    # Guest time is that of the instructions run: each straight-line run adds its own before it leaves.
    words = [0x24420001, 0x8c830000, 0x1460fffd, 0xac820000, 0x0043001a, 0x03e00008, 0]  # addiu, lw, bnez, sw; div, jr
    (root / 'fixture.elf').write_bytes(elf(words + [0] * 9))
    code = b''.join(value[0] for name, value in run('sceIpuInit').items() if name.endswith('.cpp'))
    assert code.count(b'runtime->eeCycles += 6u;') == 1 and code.count(b'runtime->eeCycles += 39u;') == 1
    # A loop that waits, as games write it: its call saves registers and reads memory, unless a callback is set.
    routine = [0x27bdfff0, 0xffbf0000, 0x90820014, 0x10400003, 0xdfbf0000, 0x0040f809, 0, 0xdfbf0000, 0x03e00008, 0x27bd0010]
    turn = [0x0c040010, 0x264479d0, 0x8e223d80]  # jal 0x100040; addiu $a0, $s2, 0x79d0; lw $v0, 0x3d80($s1)

    def waits(body, callee):
        back = 0x14400000 | (-1 - len(body)) & 0xffff  # bnez $v0, 0x100004
        words = [0x26120000, *body, back, 0, 0x03e00008, 0]
        (root / 'fixture.elf').write_bytes(elf(words + [0] * (16 - len(words)) + callee))
        code = b''.join(value[0] for name, value in run('sceIpuInit').items() if name.endswith('.cpp'))
        assert (b'runtime/ee_wait_loops.h' in code) == (b'ps2EeWaitTurnDue' in code)
        assert (b'ps2EeWaitTurnDue(runtime, 0x100004u)' in code) != (b'runtime->eeCheckpointDue()' in code)
        return b'ps2EeWaitTurnDue' in code, code.count(b'ps2NoteEeWork(runtime);')

    assert waits(turn, routine) == (True, 1), 'A wait whose call may run a callback'
    saved = [0x27bdfff0, 0xffb10000, 0x3c110001, 0x8e220000, 0xdfb10000, 0x03e00008, 0x27bd0010]
    assert waits(turn, saved) == (True, 0), 'A wait whose call saves and restores a register'
    for name, body, callee in (
            ('stores to memory', turn + [0xae200000], routine),
            ('counts its turns', turn + [0x26730001], routine),
            ('counts its turns in memory', [0x8fa20000, 0x24420001, 0xafa20000, *turn], routine),
            ('calls a routine that moves its pointer', turn, [0x26310004, 0x03e00008, 0]),
            ('calls a routine that stores', turn, [0xac800000, 0x03e00008, 0]),
            ('makes a system call', [0x0000000c, *turn], routine)):
        assert waits(body, callee) == (False, 0), f'A loop that {name} does more than wait'
    # A stub's range runs to the next known start: a routine placed after its return and padding is a start of
    # its own, while a block the stub's own branch reaches stays part of the stub.
    for words, expected in (((0x03e00008, 0, 0, 0, 0x24420001, 0x03e00008, 0), True),
                            ((0x14800003, 0, 0x03e00008, 0, 0x24420001, 0x03e00008, 0), False)):
        (root / 'fixture.elf').write_bytes(elf(words))
        registration = run('sceIpuSync')['register_functions.cpp'][0]
        assert (b'{4u, 1u, entry_100010' in registration) == expected, f'Routine after a stub expected={expected}'
print('Recompiler incremental regression passed')
