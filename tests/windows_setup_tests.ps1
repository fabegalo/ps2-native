param([string]$Directory)
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot '../scripts/setup-windows.ps1') -SdkRoot $Directory
function Assert($Condition, [string]$Message) { if (-not $Condition) { throw $Message } }
$null = New-Item -ItemType Directory -Force -Path $Directory
$kit = Join-Path ([IO.Path]::GetFullPath($Directory)) 'SDK with spaces'
$revision = '10.0.26100.0'
foreach ($name in @("Include/$revision/um/Windows.h", "Include/$revision/ucrt/stdio.h",
                    "Lib/$revision/um/x64/kernel32.lib", "Lib/$revision/ucrt/x64/ucrt.lib")) {
    $path = Join-Path $kit $name
    $null = New-Item -ItemType Directory -Force -Path (Split-Path $path -Parent)
    [IO.File]::WriteAllText($path, 'public fixture')
}
$environment = @{ VCTOOLSVERSION='14.52.37029'; WINDOWSSDKDIR=$kit; WINDOWSSDKVERSION="$revision\" }
Assert (-not (Test-BuildEnvironment $environment 1952 x64)) 'Complete matching environment rejected'
$environment.VCTOOLSVERSION = '14.44.35207'
Assert ((Test-BuildEnvironment $environment 1952 x64) -match '1952') 'Old MSVC accepted'
$environment.VCTOOLSVERSION = 'invalid'
Assert ((Test-BuildEnvironment $environment 1952 x64) -match '1952') 'Invalid version accepted'
$environment.VCTOOLSVERSION = '14.52.37029'
Assert ((Test-BuildEnvironment $environment 1952 arm64) -match 'Windows SDK') 'Wrong SDK architecture accepted'
$command = Join-Path $Directory 'msvc.cmd'
[IO.File]::WriteAllText($command, "@echo off`r`necho VCTOOLSVERSION=14.52.37029`r`necho WINDOWSSDKDIR=%~dp0SDK with spaces`r`necho WINDOWS SDK UNUSED=public fixture`r`necho WINDOWSSDKVERSION=$revision\`r`n")
Assert (-not (Get-SetupIssue ([IO.Path]::GetFullPath($Directory)) 1952 x64)) 'Captured environment rejected'
Assert ((Get-SetupIssue ([IO.Path]::GetFullPath($Directory)) 1953 x64) -match '1953') 'Captured compiler version ignored'
Assert ((Get-InstallArguments arm64) -contains 'Microsoft.VisualStudio.Component.VC.Tools.ARM64') 'ARM64 compiler missing'
Assert (-not ((Get-InstallArguments arm64) -contains 'Microsoft.VisualStudio.Component.VC.Tools.x86.x64')) 'Unneeded x64 compiler selected'
Assert ((Get-InstallArguments x64) -contains 'Microsoft.VisualStudio.Component.Windows11SDK.26100') 'Windows SDK missing'
foreach ($argument in @('--quiet','--force','--remove','updateall')) {
    Assert (-not ((Get-InstallArguments x64) -contains $argument)) 'Unexpected destructive/unattended installer flag'
}
$invalid = Join-Path $Directory 'invalid-installer.exe'
[IO.File]::WriteAllText($invalid, 'unsigned public fixture')
$rejected = $false
try { Assert-MicrosoftInstaller $invalid } catch { $rejected = $true }
Assert $rejected 'Unsigned installer accepted'
# A clang-cl SDK needs the pinned LLVM it names, checked without downloading anything.
$ToolchainRoot = Join-Path ([IO.Path]::GetFullPath($Directory)) 'toolchains'
$clang = [pscustomobject]@{ compiler_id = 'Clang'; llvm = [pscustomobject]@{ version = '23.1.7'; url = 'https://example.invalid/llvm.tar.xz'
    sha256 = ('ab' * 32); members = @('bin/clang-cl.exe', 'lib/clang/23/include') } }
Assert ((Get-LlvmIssue $clang) -match 'LLVM 23\.1\.7') 'Missing LLVM accepted'
$llvm = Join-Path $ToolchainRoot 'llvm-23.1.7-x64'
$null = New-Item -ItemType Directory -Force -Path (Join-Path $llvm 'bin'), (Join-Path $llvm 'lib/clang/23/include')
[IO.File]::WriteAllText((Join-Path $llvm 'bin/clang-cl.exe'), 'public fixture')
@{ version = '23.1.7'; sha256 = ('cd' * 32) } | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $llvm '.ps2n-toolchain.json')
Assert ((Get-LlvmIssue $clang) -match 'LLVM') 'LLVM from another archive accepted'
@{ version = '23.1.7'; sha256 = ('ab' * 32) } | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $llvm '.ps2n-toolchain.json')
Assert (-not (Get-LlvmIssue $clang)) 'Installed LLVM rejected'
Remove-Item -LiteralPath (Join-Path $llvm 'bin/clang-cl.exe')
Assert ((Get-LlvmIssue $clang) -match 'LLVM') 'Incomplete LLVM accepted'
Assert (-not (Get-LlvmIssue ([pscustomobject]@{ compiler_id = 'MSVC' }))) 'MSVC SDK asked for LLVM'
Write-Output 'Windows setup contracts passed; no installation executed.'
