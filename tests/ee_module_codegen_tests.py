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

        groups = configure()
        assert groups, 'SDK did not generate unity groups'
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
    assert b'SET_GPR_S32(ctx, 10, (int32_t)READ32(' in code, 'Switch discovery removed the guest guard load'
    for register in (2, 3, 4):
        bad = loaded.copy()
        bad[2] = 0x8cc00000 | (register << 16)
        cases = table(bad)
        assert not any(name.endswith('_0x200080.cpp') for name in cases), 'Guard load clobbering a switch register was accepted'
    bad = independent.copy()
    bad[2] = 0x00a0202d  # The delay slot overwrites the switch index.
    cases = table(bad)
    assert not any(name.endswith('_0x200080.cpp') for name in cases), 'Delay slot clobbering the index was accepted'
    # A stack spill in the guard delay slot leaves every switch register unchanged.
    for spill, store in ((0xafb00010, b'WRITE32('), (0xffb00010, b'WRITE64(')):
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
print('PASS raw EE identity, guarded tables, dispatch isolation, delay guards, cache and invalid inputs')
