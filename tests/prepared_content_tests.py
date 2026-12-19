"""Ninja must rediscover a retained game as soon as its inputs are complete."""
from pathlib import Path
import subprocess
import sys
import tempfile


def run(cmake, ninja, module):
    with tempfile.TemporaryDirectory() as tmp:
        source = Path(tmp)
        build = source / 'build'
        game = source / 'games' / 'retained'
        game.mkdir(parents=True)
        (source / 'CMakeLists.txt').write_text(r"""
cmake_minimum_required(VERSION 3.22)
project(PreparedContentTest NONE)
set(PS2N_GAMES_DIR "${CMAKE_CURRENT_SOURCE_DIR}/games")
function(ps2n_add_game id dir)
    add_custom_target("ps2n-game-${id}")
endfunction()
function(ps2x_add_ee_aot_module target dir)
    add_custom_target("${target}")
endfunction()
include("${MODULE}")
file(APPEND "${CMAKE_BINARY_DIR}/passes" "configured\n")
""", encoding='utf-8')

        def build_target(name):
            subprocess.run([cmake, '--build', build, '--target', name], check=True)

        subprocess.run([cmake, '-S', source, '-B', build, '-G', 'Ninja',
                        f'-DCMAKE_MAKE_PROGRAM={ninja}', '-DPS2N_BUILD_GAME=retained',
                        f'-DMODULE={Path(module).resolve().as_posix()}'], check=True)
        # An intermediate configure can see the unpacked EE before the main
        # program exists. Neither an empty directory nor metadata is a target.
        (game / 'game.txt').touch()
        (build / 'ee-aot' / 'test' / 'g').mkdir(parents=True)
        build_target('ps2n-ee-test')
        (game / 'generated').mkdir()
        build_target('ps2n-game-retained')
        passes = (build / 'passes').read_bytes()
        build_target('ps2n-game-retained')
        if (build / 'passes').read_bytes() != passes:
            raise AssertionError('Unchanged content triggered another configure')


if __name__ == '__main__':
    run(*sys.argv[1:])
