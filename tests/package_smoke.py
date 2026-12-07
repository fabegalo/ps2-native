"""Exercise the portable SDK in a clean environment, without proprietary content."""
import argparse
import os
from pathlib import Path
import subprocess

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('package', type=Path)
parser.add_argument('data', type=Path)
args = parser.parse_args()
package, data = args.package.resolve(), args.data.resolve()
env = os.environ.copy()
for name in ['INCLUDE', 'LIB', 'LIBPATH', 'VCINSTALLDIR', 'VSINSTALLDIR', 'QTDIR', 'QT_PLUGIN_PATH', 'CL', '_CL_']:
    env.pop(name, None)
env['PATH'] = str(Path(env['SYSTEMROOT']) / 'System32')
env['PS2N_DATA_DIR'] = str(data)
env['VSLANG'] = '1033'
subprocess.run([str(package / 'ps2n.exe'), '--check-setup'], env=env, check=True, timeout=120)
# The same detector used by ps2n, with Unicode output to preserve localized paths.
cmd = Path(env['SYSTEMROOT']) / 'System32/cmd.exe'
result = subprocess.check_output([str(cmd), '/d', '/u', '/c', 'msvc.cmd'], cwd=package / 'sdk', env=env, timeout=120)
for line in result.decode('utf-16-le').splitlines():
    name, separator, value = line.partition('=')
    if separator and name.upper() in {'INCLUDE', 'LIB', 'LIBPATH', 'PATH'}:
        env[name.upper()] = value
cmake = package / 'tools/cmake/bin/cmake.exe'
build = data / 'native/build'
subprocess.run([str(cmake), '--fresh', '-S', str(package / 'sdk'), '-B', str(build), '-G', 'Ninja',
                '-DCMAKE_BUILD_TYPE=Release', '-DPS2N_SDK_PROBE=ON',
                '-DCMAKE_MAKE_PROGRAM=' + str(package / 'tools/ninja.exe'),
                '-DPython3_EXECUTABLE=' + str(package / 'tools/python/python.exe')], env=env, check=True, timeout=600)
subprocess.run([str(cmake), '--build', str(build), '--parallel', '2', '--target', 'ps2n-sdk-probe'], env=env, check=True, timeout=600)
subprocess.run([str(build / 'bin/ps2n-sdk-probe.exe')], env=env, check=True, timeout=30)
