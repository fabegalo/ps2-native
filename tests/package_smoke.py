"""Exercise each native package and SDK without proprietary content."""
import argparse
import json
import os
from pathlib import Path
import subprocess

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('package', type=Path)
parser.add_argument('data', type=Path)
parser.add_argument('--fixture', type=Path, required=True)
args = parser.parse_args()
package, data = args.package.resolve(), args.data.resolve()
metadata = json.loads((package / 'package-manifest.json').read_text(encoding='utf-8'))
windows = metadata['platform'].startswith('windows-')
mac = metadata['platform'].startswith('macos-')
payload = package / 'ps2-native.app/Contents/MacOS' if mac else package
tool_root = payload.parent / 'Resources' if mac else payload
suffix = '.exe' if windows else ''
env = os.environ.copy()
for name in ['INCLUDE', 'LIB', 'LIBPATH', 'VCINSTALLDIR', 'VSINSTALLDIR', 'QTDIR', 'QT_PLUGIN_PATH', 'QML_IMPORT_PATH', 'QML2_IMPORT_PATH', 'CL', '_CL_', 'CMAKE_PREFIX_PATH']:
    env.pop(name, None)
if windows:
    env['PATH'] = str(Path(env['SYSTEMROOT']) / 'System32')
else:
    env['PATH'] = os.pathsep.join([str(tool_root / x) for x in
                                  ('tools/python/bin', 'tools/cmake/bin', 'tools')] + [env['PATH']])
if not windows and not mac:
    for name in ('LD_LIBRARY_PATH', 'QT_QPA_PLATFORM_PLUGIN_PATH', 'QT_PREFIX'):
        env.pop(name, None)
    for binary in ('ps2-native-ui', 'qt/plugins/platforms/libqxcb.so', 'qt/plugins/imageformats/libqwebp.so'):
        dependencies = subprocess.check_output(['ldd', str(payload / binary)], env=env, text=True)
        paths = [line.split(' => ', 1)[1].rsplit(' (', 1)[0] for line in dependencies.splitlines()
                 if line.strip().startswith('libQt6Core.so.6 => ')]
        if 'not found' in dependencies or len(paths) != 1 or Path(paths[0]).resolve().parent != payload / 'qt/lib':
            raise ValueError('Missing or external Qt runtime for ' + binary + ': ' + dependencies)
env['PS2N_DATA_DIR'] = str(data)
sdk_metadata = json.loads((payload / 'sdk/ps2n-sdk.json').read_text(encoding='utf-8'))
compilers = []
if sdk_metadata.get('compiler_id') == 'Clang':
    # The SDK's pinned LLVM: install it the way the launcher (Windows) or ps2n (Linux) does.
    toolchains = data / 'toolchains'
    architecture = metadata['platform'].split('-')[1]
    if windows:
        shell = Path(env['SYSTEMROOT']) / 'System32/WindowsPowerShell/v1.0/powershell.exe'
        subprocess.run([str(shell), '-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass', '-File',
                        str(payload / 'sdk/scripts/setup-windows.ps1'), '-SdkRoot', str(payload / 'sdk'), '-Architecture', architecture,
                        '-ToolchainRoot', str(toolchains), '-CacheDirectory', str(data / 'cache/setup'), '-Install'],
                       env=env, check=True, timeout=3600)
        tools = {'CMAKE_C_COMPILER': 'clang', 'CMAKE_CXX_COMPILER': 'clang++', 'CMAKE_AR': 'llvm-ar',
                 'CMAKE_RC_COMPILER': 'llvm-rc', 'CMAKE_MT': 'llvm-mt'}
    else:
        subprocess.run([str(tool_root / 'tools/cmake/bin/cmake'), '-DSDK_JSON=' + str(payload / 'sdk/ps2n-sdk.json'), '-DARCH=' + architecture,
                        '-DTOOLCHAIN_ROOT=' + str(toolchains), '-P', str(payload / 'sdk/cmake/InstallLLVM.cmake')],
                       env=env, check=True, timeout=3600)
        tools = {'CMAKE_C_COMPILER': 'clang', 'CMAKE_CXX_COMPILER': 'clang++', 'CMAKE_AR': 'llvm-ar',
                 'CMAKE_RANLIB': 'llvm-ranlib'}
    bin = toolchains / ('llvm-' + sdk_metadata['llvm']['version'] + '-' + architecture) / 'bin'
    compilers = ['-D' + variable + '=' + (bin / (tool + suffix)).as_posix() for variable, tool in tools.items()]
    compilers.append('-DCMAKE_LINKER_TYPE=LLD')
subprocess.run([str(payload / ('ps2n' + suffix)), '--check-setup'], env=env, check=True, timeout=120)
if windows:
    cmd = Path(env['SYSTEMROOT']) / 'System32/cmd.exe'
    architecture = metadata['platform'].split('-')[1]
    result = subprocess.check_output([str(cmd), '/d', '/u', '/c', r'.\msvc.cmd', architecture], cwd=payload / 'sdk', env=env, timeout=120)
    for line in result.decode('utf-16-le').splitlines():
        name, separator, value = line.partition('=')
        if separator and name.upper() in {'INCLUDE', 'LIB', 'LIBPATH', 'PATH'}:
            env[name.upper()] = value
cmake = tool_root / 'tools/cmake/bin' / ('cmake' + suffix)
if subprocess.check_output([str(cmake), '--version'], env=env, text=True, timeout=15).splitlines()[0] != 'cmake version 4.5.2':
    raise ValueError('Packaged CMake does not match the toolchain')
ninja = tool_root / 'tools' / ('ninja' + suffix)
python = tool_root / ('tools/python/python.exe' if windows else 'tools/python/bin/python3')
env['PYTHONDONTWRITEBYTECODE'] = '1'
build = data / 'native/build'
subprocess.run([str(cmake), '--fresh', '-S', str(payload / 'sdk'), '-B', str(build), '-G', 'Ninja',
                '-DCMAKE_BUILD_TYPE=Release', '-DPS2N_SDK_PROBE=ON', *compilers,
                '-DCMAKE_MAKE_PROGRAM=' + str(ninja), '-DPython3_EXECUTABLE=' + str(python)], env=env, check=True, timeout=600)
subprocess.run([str(cmake), '--build', str(build), '--parallel', '2', '--target', 'ps2n-sdk-probe'], env=env, check=True, timeout=600)
probe = subprocess.check_output([str(build / ('bin/ps2n-sdk-probe' + suffix))], env=env, timeout=30)
if b'RetroAchievements offline session linked' not in probe:
    raise ValueError('Prepared SDK probe did not link RetroAchievements')
print(probe.decode(errors='replace'))
env['QT_QPA_PLATFORM'] = 'offscreen'
env['QT_QUICK_BACKEND'] = 'software'
subprocess.run([str(payload / ('ps2-native' + suffix)), '--automate', '--data-dir', str(data / 'launcher'),
                '--import', str(args.fixture.resolve()), '--expect-entries', '1', '--expect-valid', '1'], env=env, check=True, timeout=120)
