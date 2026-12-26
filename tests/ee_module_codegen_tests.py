"""Flat EE input uses the existing analyzer and emits isolated, guarded native code."""
from pathlib import Path
import hashlib
import struct
import subprocess
import sys
import tempfile

tool = str(Path(sys.argv[1]).resolve())
with tempfile.TemporaryDirectory(dir=sys.argv[2] if len(sys.argv) > 2 else None) as tmp:
    root = Path(tmp)
    image = struct.pack('<4I', 0x2402002a, 0x03e00008, 0, 0)
    identity = hashlib.sha256(image).hexdigest()
    (root / 'image.bin').write_bytes(image)

    def run(base=0x200000, entry=0x200000, name=identity, extra='', ok=True):
        (root / 'config.toml').write_text(
            '[general]\ninput="image.bin"\noutput="generated"\n'
            f'module_id="{name}"\n{extra}\n[raw_image]\n'
            f'load_address={base}\nentry={entry}\n')
        result = subprocess.run([tool, 'config.toml'], cwd=root, capture_output=True,
                                text=True, timeout=30)
        assert (result.returncode == 0) == ok, result.stdout + result.stderr
        if ok:
            return {p.name: (p.read_bytes(), p.stat().st_mtime_ns)
                    for p in (root / 'generated').iterdir() if p.suffix in ('.h', '.cpp')}

    first = run()
    registration = first['register_functions.cpp'][0]
    assert f'g_ps2EeAot_{identity}'.encode() in registration
    assert b'g_ps2RecompiledFunctionTable' not in registration
    assert b'2097152u,0u,image,sizeof(image)' in registration
    sources = b'\n'.join(data for name, (data, _) in first.items()
                         if name.endswith('.cpp') and name != 'register_functions.cpp')
    assert f'void ee_{identity}_'.encode() in sources
    assert b'ps2CheckEeAotInstruction(rdram, 0x200000u, 0x2402002au)' in sources
    # Only the function entry is checked; the rest of the body runs without per-instruction RAM compares.
    assert sources.count(b'ps2CheckEeAotInstruction(') == 1
    assert b'#include <ps2_recompiled_functions.h>' not in sources
    # Modules hold most code of the titles that use them: they get register locals like the main program.
    assert b'uint64_t gpr2 = PS2_CG_LO(ctx, 2);' in sources and b'PS2_CG_PUT(2);' in sources
    assert run() == first, 'Repeated raw preparation rewrote unchanged outputs'
    run(base=-1, ok=False)
    run(base=0x1fffffc, entry=0x1fffffc, ok=False)
    run(entry=0x200002, ok=False)
    run(entry=0x200010, ok=False)
    run(name='../invalid', ok=False)
    run(name='', ok=False)
    run(extra='single_file_output=true', ok=False)
    run(extra='skip=["entry@0x00200000"]', ok=False)
    (root / 'image.bin').write_bytes(image[:-1])
    run(ok=False)
    (root / 'image.bin').write_bytes(struct.pack('<3I', 0x74000000, 0x03e00008, 0))
    run(ok=False)
    # An indirect entry is prepared through the existing entry_points contract.
    indirect = struct.pack('<7I', 0x00800008, 0, 0x74000000, 0x74000000,
                           0x2402002a, 0x03e00008, 0)
    learned_identity = hashlib.sha256(indirect).hexdigest()
    (root / 'image.bin').write_bytes(indirect)
    initial = run(name=learned_identity)
    learned = run(name=learned_identity, extra='entry_points=["entry@0x00200010"]')
    original_function = next(name for name in initial if name.endswith('_0x200000.cpp'))
    assert initial[original_function] == learned[original_function], 'Entry learning rewrote unrelated code'
    assert any(name.endswith('_0x200010.cpp') for name in learned), 'Indirect entry was not prepared'
    # Calls, a branch to another function, and a function that runs into the next one.
    flow = struct.pack('<11I', 0x10800007, 0x24020001, 0x0c080008, 0x24060001, 0x24050002, 0x0c080008, 0,
                       0x24050003, 0x24420001, 0x03e00008, 0)
    (root / 'image.bin').write_bytes(flow)
    code = next(value[0] for name, value in run(name=hashlib.sha256(flow).hexdigest()).items()
                if name.endswith('_0x200000.cpp'))
    calls = code.split(b'dispatchGuestBranch(rdram, ctx, 0x200020u, ')
    assert len(calls) == 5, code.decode()
    # A register changed since it was last stored is written before each call, and no other one.
    assert b'PS2_CG_PUT(' not in calls[1] and b'PS2_CG_PUT(5);' in calls[2] and b'PS2_CG_PUT(2);' not in calls[2]
    # The function the running call entered hands over to another: returning to the scheduler would unwind every caller.
    for part, source in ((calls[1], b'0x200000u'), (calls[4], b'0x200020u - 4u')):
        assert part.lower().startswith(source + b', 0u, ps2runtime::guestbranchkind::directjump'), part[:120]
    if len(sys.argv) > 4:
        # Exercise the SDK build interface: learning must not shift unity groups.
        cmake, sdk = sys.argv[3:5]
        build = root / 'build'
        (root / 'CMakeLists.txt').write_text(
            'cmake_minimum_required(VERSION 3.20)\nproject(ee_groups LANGUAGES CXX)\n'
            'add_library(ps2_runtime INTERFACE)\n'
            f'include("{Path(sdk).as_posix()}/ps2xRuntime/cmake/PS2EEAot.cmake")\n'
            'ps2x_add_ee_aot_module(module "${CMAKE_CURRENT_SOURCE_DIR}/generated")\n')

        def configure(target='module'):
            result = subprocess.run([cmake, '-S', str(root), '-B', str(build), '-G', 'Ninja'],
                                    capture_output=True, text=True, timeout=30)
            assert result.returncode == 0, result.stdout + result.stderr
            return {p.name: p.read_bytes() for p in build.glob(f'CMakeFiles/{target}.dir/Unity/*.cxx')}

        def compiled_alone(target):
            # Generated functions compile only through their unity group; the registration file stands alone.
            ninja = (build / 'build.ninja').read_text().replace('\\', '/')
            assert f'build CMakeFiles/{target}.dir/Unity/unity_ee_' in ninja, 'Unity groups are not built'
            alone = [line for line in ninja.splitlines() if line.startswith(f'build CMakeFiles/{target}.dir/generated/')]
            return [line for line in alone if '/register_functions.cpp.' not in line.split(':')[0]]

        groups = configure()
        assert groups, 'SDK did not generate unity groups'
        assert not compiled_alone('module'), 'Grouped sources also compile on their own'
        assert all(b'register_functions.cpp' not in data for data in groups.values())
        (root / 'generated/new_entry.cpp').write_text('void newly_learned_entry() {}\n')
        expanded = configure()
        changed = {name for name in groups.keys() | expanded.keys()
                   if groups.get(name) != expanded.get(name)}
        assert len(changed) == 1, f'Learning invalidated unrelated unity groups: {changed}'
        # The main executable uses the same grouping helper, sized for full retail images.
        for index in range(64):
            (root / f'generated/z_control_{index}.cpp').write_text(f'void control_{index}() {{}}\n')
        project = (root / 'CMakeLists.txt').read_text().replace(
            'ps2x_add_ee_aot_module(module "${CMAKE_CURRENT_SOURCE_DIR}/generated")',
            'file(GLOB sources CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/generated/*.cpp")\n'
            'add_library(native STATIC EXCLUDE_FROM_ALL ${sources})\n'
            'set_target_properties(native PROPERTIES UNITY_BUILD ON UNITY_BUILD_BATCH_SIZE 32)')
        (root / 'CMakeLists.txt').write_text(project)
        groups = configure('native')
        (root / 'generated/entry_first.cpp').write_text('void first_entry() {}\n')
        expanded = configure('native')
        assert sum(groups.get(name) != expanded.get(name) for name in groups.keys() | expanded.keys()) > 1, \
            'Positional-batch control did not invalidate unrelated objects'
        (root / 'CMakeLists.txt').write_text(project.replace(
            'set_target_properties(native PROPERTIES UNITY_BUILD ON UNITY_BUILD_BATCH_SIZE 32)',
            'ps2x_group_ee_aot_sources(native 1024 ${sources})'))
        groups = configure('native')
        assert not compiled_alone('native'), 'Sources listed on the target also compile on their own'
        (root / 'generated/entry_second.cpp').write_text('void second_entry() {}\n')
        expanded = configure('native')
        changed = {name for name in groups.keys() | expanded.keys()
                   if groups.get(name) != expanded.get(name)}
        assert len(changed) == 1, f'Main-image learning invalidated unrelated groups: {changed}'
    # A guarded word table can have its LUI in the bounds branch's delay slot.
    switch = [0x74000000] * 66
    switch[:9] = [0x2c820002, 0x10400016, 0x3c020020, 0x00041880,
                  0x24420100, 0x00621821, 0x8c640000, 0x00800008, 0]
    switch[24:26] = [0x03e00008, 0]
    switch[32:35] = [0x2402002a, 0x03e00008, 0]
    switch[36:39] = [0x2402002b, 0x03e00008, 0]
    switch[64:66] = [0x200080, 0x200090]
    def table(words):
        data = struct.pack(f'<{len(words)}I', *words)
        (root / 'image.bin').write_bytes(data)
        return run(name=hashlib.sha256(data).hexdigest())
    cases = table(switch)
    assert all(any(name.endswith(f'_0x{pc:x}.cpp') for name in cases)
               for pc in (0x200080, 0x200090)), 'Bounded raw jump table left its cases untranslated'
    for address in (0x200091, 0x200108):
        bad = switch.copy()
        bad[65] = address
        cases = table(bad)
        assert not any(name.endswith('_0x200080.cpp') for name in cases), 'Invalid table was partially accepted'
    bad = switch.copy()
    bad[3] = 0x000418c0  # Scaling by eight does not describe a word table.
    cases = table(bad)
    assert not any(name.endswith('_0x200080.cpp') for name in cases), 'Unproven raw table was decoded as code'
    bad = switch.copy()
    bad[2], bad[4], bad[5] = 0x3c040020, 0x24840100, 0x00641821
    cases = table(bad)
    assert not any(name.endswith('_0x200080.cpp') for name in cases), 'Clobbered switch index retained a stale bound'
    # The delay slot can instead hold an unrelated ALU instruction that runs on both paths.
    independent = switch.copy()
    independent[2:10] = [0x00a0802d, 0x3c020020, 0x00041880, 0x24420100,
                         0x00621821, 0x8c640000, 0x00800008, 0]
    cases = table(independent)
    assert all(any(name.endswith(f'_0x{pc:x}.cpp') for name in cases)
               for pc in (0x200080, 0x200090)), 'Switch with an independent delay slot left its cases untranslated'
    # A guest load into an unrelated register also leaves the bounded index intact.
    loaded = independent.copy()
    loaded[2] = 0x8cca0000  # lw t2,0(a2)
    cases = table(loaded)
    assert all(any(name.endswith(f'_0x{pc:x}.cpp') for name in cases)
               for pc in (0x200080, 0x200090)), 'Independent guard load left switch cases untranslated'
    code = b'\n'.join(value[0] for name, value in cases.items() if name.endswith('_0x200000.cpp'))
    assert b'SET_GPR_S32(10, (int32_t)READ32(' in code, 'Switch discovery removed the guest guard load'
    for register in (2, 3, 4):
        bad = loaded.copy()
        bad[2] = 0x8cc00000 | (register << 16)
        cases = table(bad)
        assert not any(name.endswith('_0x200080.cpp') for name in cases), 'Guard load clobbering a switch register was accepted'
    bad = independent.copy()
    bad[2] = 0x00a0202d  # The delay slot overwrites the switch index.
    cases = table(bad)
    assert not any(name.endswith('_0x200080.cpp') for name in cases), 'Delay slot clobbering the index was accepted'
    # Stack/global spills in the guard delay slot leave the switch registers unchanged.
    for spill, store in ((0xafb00010, b'WRITE32('), (0xffb00010, b'WRITE64('),
                         (0xaf8387b0, b'WRITE32('), (0xff8387b0, b'WRITE64(')):
        spilled = independent.copy()
        spilled[2] = spill
        cases = table(spilled)
        assert all(any(name.endswith(f'_0x{pc:x}.cpp') for name in cases)
                   for pc in (0x200080, 0x200090)), 'Guard stack spill left switch cases untranslated'
        code = b'\n'.join(value[0] for name, value in cases.items() if name.endswith('_0x200000.cpp'))
        assert store in code, 'Switch discovery removed the original stack spill'
    bad = independent.copy()
    bad[2] = 0xffb00010 - (29 << 21) + (5 << 21)  # A store through an arbitrary base is not a proven spill.
    cases = table(bad)
    assert not any(name.endswith('_0x200080.cpp') for name in cases), 'Non-stack store was accepted as a spill'
    bad[2] = 0x8fa40010  # A stack load changes the switch index.
    cases = table(bad)
    assert not any(name.endswith('_0x200080.cpp') for name in cases), 'Stack load clobbering the index was accepted'
    # Function prologues can schedule stack saves between SLTIU and BEQZ.
    # The delay slot can also save an FPR. Discovery must preserve the stores.
    for saves, delay in (([0xffb00010, 0xffb10020, 0xffb20030], 0xafa00004),
                         ([0xffb00010, 0xafb10020], 0xe7b40030)):
        scheduled = independent.copy()
        scheduled[:10 + len(saves)] = [switch[0], *saves, switch[1] - len(saves),
                                       delay, *independent[3:10]]
        cases = table(scheduled)
        assert all(any(name.endswith(f'_0x{pc:x}.cpp') for name in cases)
                   for pc in (0x200080, 0x200090)), 'Stack saves separated a switch from its bound'
        code = b'\n'.join(value[0] for name, value in cases.items() if name.endswith('_0x200000.cpp'))
        assert b'WRITE64(' in code and b'WRITE32(' in code, 'A guest stack save was removed'
        for slot, word in ((1, 0x8fa40010), (2, 0x24020001), (1, 0xfcb00010),
                           (1, 0x10000001), (2 + len(saves), 0xe4b40030),
                           (1 + len(saves), 0x1040fffe), (65, 0x200091)):
            bad = scheduled.copy()
            bad[slot] = word
            assert not any(name.endswith('_0x200080.cpp') for name in table(bad)), 'Unproven spill guard'
    # An ordinary BEQ can scale the index in its delay slot before constructing
    # the table base. ADDIU can then reuse the original index register.
    scaled = switch.copy()
    scaled[2:6] = [0x00041080, 0x3c050020, 0x24a40100, 0x00441821]
    cases = table(scaled)
    assert all(any(name.endswith(f'_0x{pc:x}.cpp') for name in cases)
               for pc in (0x200080, 0x200090)), 'Delay-slot scaling lost the table'
    for slot, word in ((1, 0x50400016), (2, 0x000410c0), (3, 0x3c020020), (4, 0x24a20100)):
        bad = scaled.copy()
        bad[slot] = word
        assert not any(name.endswith('_0x200080.cpp') for name in table(bad)), 'Unproven delay-slot scale'
    # The scaled switch index can be hoisted before the bounds check.
    hoisted = switch.copy()
    hoisted[:9] = [0x00049080, 0x2c820002, 0x10400015, 0x3c020020,
                    0x24420100, 0x02421821, 0x8c640000, 0x00800008, 0]
    cases = table(hoisted)
    assert all(any(name.endswith(f'_0x{pc:x}.cpp') for name in cases)
               for pc in (0x200080, 0x200090)), 'Hoisted switch index left its cases untranslated'
    # Both index registers survive ordinary calls, including a shift in a call delay slot.
    saved = switch.copy()
    saved[:12] = [0x0c080010, 0x00109080, 0x0c080010, 0,
                  0x2e020002, 0x10400012, 0x3c020020, 0x24420100,
                  0x02421821, 0x8c640000, 0x00800008, 0]
    saved[16:18] = [0x03e00008, 0]
    cases = table(saved)
    assert all(any(name.endswith(f'_0x{pc:x}.cpp') for name in cases)
               for pc in (0x200080, 0x200090)), 'Callee-preserved switch index was not discovered'
    for clobber in (0x24120000, 0x24100000):
        bad = saved.copy()
        bad[3] = clobber
        cases = table(bad)
        assert not any(name.endswith('_0x200080.cpp') for name in cases), 'Clobbered hoisted switch index was accepted'
    for shift, bound, add in ((0x00104080, 0x2e020002, 0x01021821),
                              (0x00049080, 0x2c820002, 0x02421821)):
        for following_call in (0x0c080010, 0):
            bad = saved.copy()
            bad[1], bad[2], bad[4], bad[8] = shift, following_call, bound, add
            cases = table(bad)
            assert not any(name.endswith('_0x200080.cpp') for name in cases), 'Caller-saved switch register survived a call'
    bad = saved.copy()
    bad[4:6] = [0x2e120002, 0x12400012]
    cases = table(bad)
    assert not any(name.endswith('_0x200080.cpp') for name in cases), 'Bounds comparison overwrote the scaled index'
    bad = saved.copy()
    bad[1] += 0x40  # Scaling by eight cannot address this word table.
    cases = table(bad)
    assert not any(name.endswith('_0x200080.cpp') for name in cases), 'Hoisted non-word stride was accepted'
    bad = saved.copy()
    bad[0:4] = [0x08080004, 0, 0x00109080, 0]
    cases = table(bad)
    assert not any(name.endswith('_0x200080.cpp') for name in cases), 'Unreachable shift defined a switch index'
    bad = saved.copy()
    bad[65] = 0x200091
    cases = table(bad)
    assert not any(name.endswith('_0x200080.cpp') for name in cases), 'Invalid hoisted table was partially accepted'
    # A saved register can retain the table high half across calls. The low half
    # may overwrite the original index after it has already been scaled.
    hoisted_base = switch.copy()
    hoisted_base[:14] = [0x3c110020, 0x0c08001c, 0, 0x0c08001c, 0,
                        0x2c620002, 0x50400011, 0x3c10001f, 0x00031080,
                        0x26230100, 0x00431021, 0x8c440000, 0x00800008, 0]
    hoisted_base[28:30] = [0x03e00008, 0]
    for guard in (0x50400011, 0x10400011):
        candidate = hoisted_base.copy()
        candidate[6] = guard
        cases = table(candidate)
        assert all(any(name.endswith(f'_0x{pc:x}.cpp') for name in cases)
                   for pc in (0x200080, 0x200090)), 'Hoisted table base left switch cases untranslated'
    for clobber in (0x24110000, 0x3c110021):
        bad = hoisted_base.copy()
        bad[2] = clobber
        cases = table(bad)
        assert not any(name.endswith('_0x200080.cpp') for name in cases), 'Changed table base retained an earlier LUI'
    bad = hoisted_base.copy()
    bad[0], bad[9] = 0x3c090020, 0x25230100
    cases = table(bad)
    assert not any(name.endswith('_0x200080.cpp') for name in cases), 'Caller-saved table base survived a call'
    for at, word in ((5, 0x2c630002), (7, 0x3c03001f), (8, 0x000310c0), (65, 0x200091)):
        bad = hoisted_base.copy()
        bad[at] = word
        cases = table(bad)
        assert not any(name.endswith('_0x200080.cpp') for name in cases), 'Unproven hoisted table was accepted'
    # Raw callback builders need the same address-taken discovery as ELF input.
    callbacks = [0x74000000] * 70
    callbacks[:5] = [0x3c080020, 0x25090080, 0xac890000, 0x03e00008, 0]
    callbacks[32:37] = [0x3c080020, 0x250900c0, 0xac890004, 0x03e00008, 0]
    callbacks[48:51] = [0x2402002a, 0x03e00008, 0]
    callbacks[30:32] = callbacks[46:48] = [0x03e00008, 0]
    # This unreachable byte sequence must not seed a third callback.
    callbacks[8:13] = [0x3c080020, 0x25090100, 0xac890000, 0x03e00008, 0]
    callbacks[64:67] = [0x2402002b, 0x03e00008, 0]
    cases = table(callbacks)
    assert all(any(name.endswith(f'_0x{pc:x}.cpp') for name in cases)
               for pc in (0x200080, 0x2000c0)), 'Raw callback discovery did not reach a fixed point'
    assert not any(name.endswith('_0x200100.cpp') for name in cases), 'Unreachable callback builder was scanned'
    code = b'\n'.join(data for name, (data, _) in cases.items() if name.endswith('.cpp'))
    assert b'WRITE32(' in code, 'Callback discovery removed the original registration store'
    loaded = callbacks.copy()
    loaded[1] = 0x8d090100  # LW t1,slot(t0), then register the loaded callback.
    loaded[64] = 0x200080
    cases = table(loaded)
    assert any(name.endswith('_0x200080.cpp') for name in cases), 'Initialized callback slot was not discovered'
    loaded[64] = 0x200082
    cases = table(loaded)
    assert not any(name.endswith('_0x200080.cpp') for name in cases), 'Misaligned loaded callback was accepted'
    for clobber in (0x0000482d, 0):
        bad = callbacks.copy()
        bad[2:6] = [clobber, 0xac890000 if clobber else 0, 0x03e00008, 0]
        cases = table(bad)
        assert not any(name.endswith('_0x200080.cpp') for name in cases), 'Unconsumed or clobbered address became a callback'
    bad = callbacks.copy()
    bad[31] = 0x03e00008  # The apparent entry is a return delay slot.
    cases = table(bad)
    assert not any(name.endswith('_0x200080.cpp') for name in cases), 'Callback split a control transfer from its delay slot'
    # An unreachable extra JR after a reachable return/delay pair can precede a real framed callback.
    padded = [0x74000000] * 40
    padded[:10] = [0x27bdfff0, 0xffbf0000, 0x3c050020, 0x0c080010, 0x24a50080,
                   0x0c080018, 0, 0xdfbf0000, 0x03e00008, 0x27bd0010]
    padded[16:18] = [0x03e00008, 0]
    padded[24:32] = [0]*5 + [0x03e00008, 0, 0x03e00008]
    padded[32:37] = [0x27bdffe0, 0xffbf0010, 0xdfbf0010, 0x03e00008, 0x27bd0020]
    cases = table(padded)
    assert any(name.endswith('_0x200080.cpp') for name in cases), 'Return padding hid a registered framed callback'
    for change in ('reachable-delay', 'no-frame-save', 'unknown-boundary'):
        bad = padded.copy()
        if change == 'reachable-delay': bad[5] = 0x0c08001f
        elif change == 'no-frame-save': bad[33] = 0
        else: bad[5] = 0
        cases = table(bad)
        assert not any(name.endswith('_0x200080.cpp') for name in cases), 'Unproven callback boundary after return padding was accepted'
    # A referenced {array, count} whose records feed an indexed call.
    records = [0x74000000] * 108
    records[:13] = [0x3c080020, 0x25090140, 0x250a0160, 0x0000802d,
                    0x8d240004, 0x26730001, 0x0c080010, 0x00902021,
                    0x26100010, 0x03e00008, 0, 0, 0]
    records[16:20] = [0x8c820008, 0x0040f809, 0, 0x03e00008]
    records[20] = 0
    for word in (32, 40, 48, 56):
        records[word-2:word+5] = [0x03e00008, 0, 0x27bdffe0, 0xffbf0010, 0xdfbf0010, 0x03e00008, 0x27bd0020]
    records[80:83] = [7, 0x200160, 3]
    records[88:100] = [1, 0x200080, 0x2000a0, 0x2000e0,
                       2, 0x2000a0, 0x2000c0, 0,
                       3, 0x2000c0, 0x200080, 0]
    cases = table(records)
    assert all(any(name.endswith(f'_0x{pc:x}.cpp') for name in cases)
               for pc in (0x200080, 0x2000a0, 0x2000c0, 0x2000e0)), 'Indexed callbacks were not translated'
    for field, value in ((1, 0), (2, 0), (5, 0x24040001), (7, 0x0000202d),
                         (8, 0x26100012), (81, 0x200161), (82, 0xffffffff),
                         (89, 0x200081), (31, 0x03e00008), (90, 0x200084)):
        bad = records.copy()
        bad[field] = value
        assert not any(name.endswith('_0x2000e0.cpp') for name in table(bad)), 'Unproven callback records'
    # A descriptor can also be proven by a direct indexed call. The array address
    # itself is never materialized, only the descriptor and an aligned stride.
    dispatch = records.copy()
    dispatch[:21] = [0x24090010, 0x3c080020, 0x00a95018, 0x250b0140,
                     0x8d6c0004, 0x0200302d, 0x0240382d, 0x018a2021,
                     0x8c820008, 0x0040f809, 0, 0x03e00008, 0] + [0x74000000] * 8
    cases = table(dispatch)
    assert all(any(name.endswith(f'_0x{pc:x}.cpp') for name in cases)
               for pc in (0x200080, 0x2000a0, 0x2000c0, 0x2000e0)), 'Descriptor call not translated'
    for field, value in ((0, 0x2409000f), (1, 0), (2, 0x00a90018), (3, 0x250b0144),
                         (4, 0x8d6c0008), (5, 0x240a0004), (6, 0x240c0004),
                         (7, 0x018a2023), (8, 0x8c82000c), (8, 0x8c820010),
                         (8, 0x8c820009), (9, 0x0060f809), (81, 0x200161),
                         (82, 1), (82, 0xffffffff), (89, 0x200081), (90, 0x200084)):
        bad = dispatch.copy()
        bad[field] = value
        assert not any(name.endswith('_0x2000e0.cpp') for name in table(bad)), f'Unproven dispatch {field}'
    # Passing the address in a call delay slot is also address-taken evidence.
    delayed = callbacks.copy()
    delayed[:6] = [0x3c080020, 0x0c080010, 0x25040080, 0x03e00008, 0, 0]
    delayed[16:18] = [0x03e00008, 0]
    cases = table(delayed)
    assert any(name.endswith('_0x200080.cpp') for name in cases), 'Callback argument in call delay slot was not discovered'
    # A caller-saved value cannot retain its identity through an unknown callee.
    bad = callbacks.copy()
    bad[:7] = [0x3c0c0020, 0x258d0080, 0x0c080010, 0, 0xac8d0000, 0x03e00008, 0]
    bad[16:18] = [0x03e00008, 0]
    cases = table(bad)
    assert not any(name.endswith('_0x200080.cpp') for name in cases), 'Call-clobbered pointer was treated as a callback'
    # Flat images have no code/data boundary: padding and distant accidental
    # returns in pointed-to data are not sufficient callable-entry evidence.
    leaf = callbacks.copy()
    leaf[32:48] = [0x3c022000, 0x00823025, 0x8cc20000, 0x18400009,
                   0x0000282d, 0x01051021, 0x00e52021, 0x90430000,
                   0x24a50001, 0xa0830000, 0x8cc20000, 0x14a2fff9,
                   0, 0x03e00008, 0, 0]
    cases = table(leaf)
    assert any(name.endswith('_0x200080.cpp') for name in cases), 'Registered long leaf callback was not prepared'
    for at, word in ((32, 0x74000000), (44, 0x03e00008), (46, 0x74000000)):
        bad = leaf.copy()
        bad[at] = word
        cases = table(bad)
        assert not any(name.endswith('_0x200080.cpp') for name in cases), 'Invalid long leaf code or delay slot became a callback'
    bad = callbacks.copy()
    bad[32:44] = [0x74000000] * 10 + [0x03e00008, 0]
    cases = table(bad)
    assert not any(name.endswith('_0x200080.cpp') for name in cases), 'Data with a distant return was promoted as code'
    bad[32:44] = [0, 0x09111111] + [0x74000000] * 10
    cases = table(bad)
    assert not any(name.endswith('_0x200080.cpp') for name in cases), 'Padding followed by a data word became a tail thunk'
    bad[30:32] = [0, 0]
    bad[32:36] = [0x5f464947, 0x54415453, 0x3830253d, 0x0a0d3e78]
    cases = table(bad)
    assert not any(name.endswith('_0x200080.cpp') for name in cases), 'Text containing a jump-like word became a callback'
    for padding in (1, 3):
        aligned = callbacks.copy()
        aligned[26:32] = [0x74000000] * 6
        aligned[30 - padding:32] = [0x03e00008, 0x27bd0010] + [0] * padding
        cases = table(aligned)
        assert any(name.endswith('_0x200080.cpp') for name in cases), 'Alignment NOPs hid a registered callback'
        aligned[30 - padding] = 0x0000102d
        cases = table(aligned)
        assert not any(name.endswith('_0x200080.cpp') for name in cases), 'Padding without a preceding block boundary was accepted'
    # Nested jumps outside the supported conditional pipeline fail explicitly.
    nested_jump = struct.pack('<5I', 0x10000001, 0x08080003, 0, 0x03e00008, 0)
    (root / 'image.bin').write_bytes(nested_jump)
    run(name=hashlib.sha256(nested_jump).hexdigest(), ok=False)
    # An ELF can join the same console as an isolated module, retaining PT_LOAD
    # holes/BSS and the ordinary ELF analyzer rather than decoding raw data as code.
    code = struct.pack('<2I', 0x03e00008, 0)
    flat = code + bytes(8)
    module_id = hashlib.sha256(flat).hexdigest()
    data = bytearray(0x120)
    data[0x100:0x108] = code
    names = b'\0.text\0.shstrtab\0'
    data[0x108:0x108 + len(names)] = names
    data += bytes(40)
    data += struct.pack('<10I', 1, 1, 6, 0x100000, 0x100, 8, 0, 0, 4, 0)
    data += struct.pack('<10I', 7, 3, 0, 0, 0x108, len(names), 0, 0, 1, 0)
    struct.pack_into('<16sHHIIIIIHHHHHH', data, 0,
                     b'\x7fELF\x01\x01\x01' + bytes(9), 2, 8, 1, 0x100000,
                     52, 0x120, 0x20924001, 52, 32, 1, 40, 3, 2)
    struct.pack_into('<8I', data, 52, 1, 0x100, 0x100000, 0x100000, 8, 16, 5, 4)
    (root / 'module.elf').write_bytes(data)
    (root / 'config.toml').write_text(
        '[general]\ninput="module.elf"\noutput="elf-generated"\n'
        f'module_id="{module_id}"\n')
    result = subprocess.run([tool, 'config.toml'], cwd=root, capture_output=True,
                            text=True, timeout=30)
    assert result.returncode == 0, result.stdout + result.stderr
    registry = (root / 'elf-generated/register_functions.cpp').read_text()
    assert f'g_ps2EeAot_{module_id}' in registry
    assert '1048576u,0u,image,sizeof(image)' in registry
    array = registry.split('const uint8_t image[] = {', 1)[1].split('};', 1)[0]
    assert bytes(int(x) for x in array.split(',') if x.strip()) == flat
    assert 'g_ps2RecompiledFunctionTable' not in registry
    (root / 'config.toml').write_text(
        '[general]\ninput="module.elf"\noutput="elf-stub"\n'
        f'module_id="{module_id}"\nstubs=["scePadEnd@0x100000"]\n')
    result = subprocess.run([tool, 'config.toml'], cwd=root, capture_output=True,
                            text=True, timeout=30)
    assert result.returncode == 0, result.stdout + result.stderr
    wrappers = [p.read_text() for p in (root / 'elf-stub').glob('*.cpp')
                if 'ps2_stubs::scePadEnd(' in p.read_text()]
    assert len(wrappers) == 1 and 'ps2CheckEeAotInstruction(' in wrappers[0]
    assert '#include "runtime/ee_aot.h"' in wrappers[0]
    # A file without loadable memory cannot be registered as executable content.
    struct.pack_into('<I', data, 52, 0)
    (root / 'module.elf').write_bytes(data)
    result = subprocess.run([tool, 'config.toml'], cwd=root, capture_output=True,
                            text=True, timeout=30)
    assert result.returncode != 0
    # A switch can overwrite the checked index, then reload it from the same RAM word.
    switch_words = [0x3c030020, 0x8c620090, 0x2c420002, 0x10400010, 0x24020001,
                    0x3c020020, 0x8c420090, 0x3c030020, 0x24630080, 0x00021080,
                    0x00431021, 0x8c440000, 0x00800008, 0,
                    0x2402002a, 0x03e00008, 0, 0x2402002b, 0x03e00008, 0,
                    0x2402002c, 0x03e00008, 0] + [0x74000000] * 9 + [0x200038, 0x200044, 0, 0, 1]
    def reloaded_switch(words):
        code = struct.pack('<' + 'I' * len(words), *words)
        (root / 'image.bin').write_bytes(code)
        return run(name=hashlib.sha256(code).hexdigest())
    prepared = reloaded_switch(switch_words)
    for address in ('0x200038.cpp', '0x200044.cpp'):
        assert any(name.endswith(address) for name in prepared), 'Bounded reloaded switch target was omitted'
    signed_low = switch_words + [0x74000000] * (0x8080 // 4 - len(switch_words)) + [0x200038, 0x200044]
    signed_low[7] = 0x3c030021; signed_low[8] = 0x24638080
    prepared = reloaded_switch(signed_low)
    assert all(any(name.endswith(address) for name in prepared) for address in ('0x200038.cpp', '0x200044.cpp')), 'Signed table base was zero extended'
    signed_load = switch_words.copy(); signed_load[8] = 0x24630090; signed_load[11] = 0x8c44fff0
    prepared = reloaded_switch(signed_load)
    assert all(any(name.endswith(address) for name in prepared) for address in ('0x200038.cpp', '0x200044.cpp')), 'Signed table load offset was zero extended'
    harmless_delay = switch_words.copy(); harmless_delay[4] = 0
    prepared = reloaded_switch(harmless_delay)
    assert all(any(name.endswith(address) for name in prepared) for address in ('0x200038.cpp', '0x200044.cpp'))
    memory_delay = switch_words.copy(); memory_delay[4] = 0xac640090
    rejected = reloaded_switch(memory_delay)
    assert not any(name.endswith(('0x200038.cpp', '0x200044.cpp')) for name in rejected), 'A delay-slot store invalidated the bound proof'
    changed_index = switch_words.copy(); changed_index[6] = 0x8c420094
    rejected = reloaded_switch(changed_index)
    assert not any(name.endswith(('0x200038.cpp', '0x200044.cpp')) for name in rejected), 'Unrelated reload was treated as the checked index'
    invalid_table = switch_words.copy(); invalid_table[33] = 0xfffffffc
    rejected = reloaded_switch(invalid_table)
    assert not any(name.endswith(('0x200038.cpp', '0x200044.cpp')) for name in rejected), 'Invalid switch table was partially prepared'
    # A resolved CDVD register must use the same device bus as a dynamic EE load.
    for high in (0x1f40, 0xbf40):
        code = struct.pack('<5I', 0x3c020000 | high, 0x3442200f, 0x90420000, 0x03e00008, 0)
        (root / 'image.bin').write_bytes(code)
        generated = run(name=hashlib.sha256(code).hexdigest())
        bodies = b'\n'.join(data for name, (data, _) in generated.items() if name.endswith('.cpp'))
        address = f'0x{high:04X}200Fu'.encode()
        assert b'runtime->Load8(rdram, ctx, ' + address + b')' in bodies
        assert b'FAST_READ8(' + address + b')' not in bodies
print('PASS raw/ELF EE identity, guarded tables, dispatch isolation, delay guards, cache and invalid inputs')
