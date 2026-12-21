@echo off
setlocal
set "PS2N_TARGET=%~1"
rem Do not inherit a different Visual Studio environment from the launcher shell.
set "VSCMD_VER="
set "VCToolsVersion="
set "WindowsSDKVersion="
set "WindowsSdkDir="
set "VCINSTALLDIR="
set "VSINSTALLDIR="
set "VSCMD_SKIP_SENDTELEMETRY=1"
rem VsDevCmd runs vswhere.exe from the Installer directory; that needs the current directory in the search.
set "NoDefaultCurrentDirectoryInExePath="
if not defined PS2N_TARGET set "PS2N_TARGET=x64"
if /I "%PS2N_TARGET%"=="arm64" (set "PS2N_COMPONENT=Microsoft.VisualStudio.Component.VC.Tools.ARM64") else (set "PS2N_COMPONENT=Microsoft.VisualStudio.Component.VC.Tools.x86.x64")
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" (
  echo Install Visual Studio Build Tools with Desktop development with C++ and the Windows SDK. 1>&2
  exit /b 1
)
for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -products * -requires %PS2N_COMPONENT% -property installationPath`) do set "VSINSTALL=%%i"
if not defined VSINSTALL (
  echo MSVC native tools were not found. Install Desktop development with C++ and the Windows SDK. 1>&2
  exit /b 1
)
call "%VSINSTALL%\Common7\Tools\VsDevCmd.bat" -arch=%PS2N_TARGET% -host_arch=%PS2N_TARGET% >nul
if errorlevel 1 exit /b 1
set INCLUDE
set LIB
set PATH
set VCToolsVersion
set WindowsSdkDir
set WindowsSDKVersion
