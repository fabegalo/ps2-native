# The launcher obtains consent before -Install. Microsoft owns elevation and licensing.
param(
    [Parameter(Mandatory=$true)][string]$SdkRoot,
    [ValidateSet('x64','arm64')][string]$Architecture = 'x64',
    [string]$CacheDirectory,
    # Shared LLVM for clang-cl SDKs; defaults to ps2n's data directory (PS2N_DATA_DIR or %LOCALAPPDATA%\ps2-native).
    [string]$ToolchainRoot,
    [switch]$Install,
    [switch]$DownloadOnly
)
$ErrorActionPreference = 'Stop'
$env:PSModulePath = Join-Path $PSHOME 'Modules'
[Console]::OutputEncoding = New-Object Text.UTF8Encoding($false)

function Test-BuildEnvironment($Environment, [int]$Minimum, [string]$Target) {
    $version = $null
    if (-not [Version]::TryParse([string]$Environment['VCTOOLSVERSION'], [ref]$version) -or
        (($version.Major + 5) * 100 + $version.Minor) -lt $Minimum) {
        return "Microsoft C++ build tools $Minimum or newer are required."
    }
    $kit = [string]$Environment['WINDOWSSDKDIR']
    $revision = ([string]$Environment['WINDOWSSDKVERSION']).TrimEnd('\')
    if (-not $kit -or -not $revision -or
        -not (Test-Path -LiteralPath (Join-Path $kit "Include/$revision/um/Windows.h")) -or
        -not (Test-Path -LiteralPath (Join-Path $kit "Include/$revision/ucrt/stdio.h")) -or
        -not (Test-Path -LiteralPath (Join-Path $kit "Lib/$revision/um/$Target/kernel32.lib")) -or
        -not (Test-Path -LiteralPath (Join-Path $kit "Lib/$revision/ucrt/$Target/ucrt.lib"))) {
        return "The Windows SDK for $Target is required."
    }
    return ''
}

function Get-SetupIssue([string]$Directory, [int]$Minimum, [string]$Target) {
    $output = [IO.Path]::GetTempFileName()
    $errors = [IO.Path]::GetTempFileName()
    $start = New-Object Diagnostics.ProcessStartInfo
    $start.FileName = Join-Path $env:SystemRoot 'System32/cmd.exe'
    # File capture avoids inherited pipe handles keeping detection alive after cmd exits. The explicit .\ path
    # still runs where Windows sets NoDefaultCurrentDirectoryInExePath.
    $start.Arguments = "/d /u /c .\msvc.cmd $Target >`"%PS2N_SETUP_OUTPUT%`" 2>`"%PS2N_SETUP_ERROR%`""
    $start.EnvironmentVariables['PS2N_SETUP_OUTPUT'] = $output
    $start.EnvironmentVariables['PS2N_SETUP_ERROR'] = $errors
    $start.WorkingDirectory = $Directory
    $start.UseShellExecute = $false
    $start.CreateNoWindow = $true
    $process = $null
    try {
        $process = [Diagnostics.Process]::Start($start)
        if (-not $process.WaitForExit(60000)) { $process.Kill(); throw 'Windows component detection timed out.' }
        $text = [IO.File]::ReadAllText($output, [Text.Encoding]::Unicode)
        if ($process.ExitCode -ne 0) { return 'Microsoft C++ build tools and Windows SDK are required.' }
        $values = @{}
        foreach ($line in ($text -split "`n")) {
            $fields = $line.TrimEnd("`r").Split('=',2)
            if ($fields.Count -eq 2) { $values[$fields[0].ToUpperInvariant()] = $fields[1] }
        }
        return Test-BuildEnvironment $values $Minimum $Target
    } finally {
        if ($process) { $process.Dispose() }
        Remove-Item -LiteralPath $output, $errors -ErrorAction SilentlyContinue
    }
}

function Get-ToolchainRoot {
    if ($ToolchainRoot) { return $ToolchainRoot }
    $data = if ($env:PS2N_DATA_DIR) { $env:PS2N_DATA_DIR } else { Join-Path $env:LOCALAPPDATA 'ps2-native' }
    return Join-Path $data 'toolchains'
}

# A clang-cl SDK builds games with the pinned LLVM it names; MSVC still provides the STL, CRT and Windows SDK.
function Invoke-Llvm($Sdk, [switch]$Check) {
    $arguments = @{ ToolchainRoot = (Get-ToolchainRoot); Version = $Sdk.llvm.version; Url = $Sdk.llvm.url
        Sha256 = $Sdk.llvm.sha256; Members = (@($Sdk.llvm.members) -join ',') }
    if ($Check) { $arguments.Check = $true } else { $arguments.CacheDirectory = $CacheDirectory }
    $text = & (Join-Path $PSScriptRoot 'setup-llvm.ps1') @arguments 2>&1
    return @{ Code = $LASTEXITCODE; Text = ($text | Out-String).Trim() }
}

function Get-LlvmIssue($Sdk) {
    if ($Sdk.compiler_id -ne 'Clang') { return '' }
    if ((Invoke-Llvm $Sdk -Check).Code -eq 0) { return '' }
    return "The pinned LLVM $($Sdk.llvm.version) compiler is required."
}

function Assert-MicrosoftInstaller([string]$Path) {
    $signature = Get-AuthenticodeSignature -LiteralPath $Path
    if ($signature.Status -ne 'Valid' -or
        $signature.SignerCertificate.Subject -notmatch '(^|,\s*)O=Microsoft Corporation(,|$)') {
        throw 'The installer does not have a valid Microsoft signature. It was not executed.'
    }
    $version = [Diagnostics.FileVersionInfo]::GetVersionInfo($Path)
    if ($version.ProductName -ne 'Microsoft Visual Studio BuildTools' -or
        $version.ProductVersion -ne 'Visual Studio 2026' -or $version.FileMajorPart -ne 18) {
        throw 'Unexpected Microsoft Build Tools installer product/version. It was not executed.'
    }
}

function Get-InstallArguments([string]$Target) {
    $component = if ($Target -eq 'arm64') { 'Microsoft.VisualStudio.Component.VC.Tools.ARM64' } else { 'Microsoft.VisualStudio.Component.VC.Tools.x86.x64' }
    return @('--wait', '--add', $component, '--add', 'Microsoft.VisualStudio.Component.Windows11SDK.26100')
}

# Functions are also exercised by the side-effect-free regression script.
if ($MyInvocation.InvocationName -eq '.') { return }
$cacheLock = $null
try {
    if ($Install -and $DownloadOnly) { throw 'Choose installation or download verification.' }
    $SdkRoot = (Resolve-Path -LiteralPath $SdkRoot).Path
    $sdk = Get-Content -LiteralPath (Join-Path $SdkRoot 'ps2n-sdk.json') -Raw -Encoding UTF8 | ConvertFrom-Json
    if ($sdk.format -ne 1 -or $sdk.compiler_id -notin @('MSVC', 'Clang') -or
        ($sdk.compiler_id -eq 'Clang' -and ($Architecture -ne 'x64' -or -not $sdk.llvm)) -or
        $sdk.platform -ne "windows-$Architecture" -or $sdk.minimum_msvc -lt 1900) {
        throw 'Invalid or incompatible native SDK metadata.'
    }
    $issue = Get-SetupIssue $SdkRoot $sdk.minimum_msvc $Architecture
    $llvmIssue = Get-LlvmIssue $sdk
    if (-not $DownloadOnly -and -not $issue -and -not $llvmIssue) { Write-Output 'Windows build components ready.'; exit 0 }
    if (-not ($Install -or $DownloadOnly)) { Write-Output ((@($issue, $llvmIssue) | Where-Object { $_ }) -join ' '); exit 2 }
    if (-not $CacheDirectory) { throw 'A writable setup cache is required.' }
    $null = New-Item -ItemType Directory -Force -Path $CacheDirectory
    $cacheLock = [IO.File]::Open((Join-Path $CacheDirectory 'setup.lock'), [IO.FileMode]::OpenOrCreate,
        [IO.FileAccess]::ReadWrite, [IO.FileShare]::None)
    if ($Install -and -not $issue) {
        # The Microsoft tools are ready: only the pinned LLVM is missing.
        $result = Invoke-Llvm $sdk
        if ($result.Text) { Write-Output $result.Text }
        if ($result.Code -ne 0) { throw 'LLVM installation failed. Retry when connected.' }
        if (Get-LlvmIssue $sdk) { throw 'LLVM installation did not complete.' }
        Write-Output 'Windows build components ready.'
        exit 0
    }
    $installer = Join-Path ([IO.Path]::GetFullPath($CacheDirectory)) 'vs_buildtools_2026.exe'
    if (Test-Path -LiteralPath $installer) {
        try { Assert-MicrosoftInstaller $installer }
        catch { Remove-Item -LiteralPath $installer; Write-Output 'Discarded an invalid cached installer.' }
    }
    if (-not (Test-Path -LiteralPath $installer)) {
        $partial = "$installer.part"
        try {
            Write-Output 'Downloading the official Microsoft Build Tools installer...'
            & (Join-Path $env:SystemRoot 'System32/curl.exe') --silent --show-error --fail --location --proto '=https' --proto-redir '=https' --retry 2 --max-time 120 --max-filesize 16777216 --output $partial 'https://aka.ms/vs/stable/vs_buildtools.exe'
            if ($LASTEXITCODE -ne 0) { throw 'Microsoft installer download failed. Retry when connected.' }
            Assert-MicrosoftInstaller $partial
            Move-Item -LiteralPath $partial -Destination $installer
        } finally { if (Test-Path -LiteralPath $partial) { Remove-Item -LiteralPath $partial } }
    }
    Assert-MicrosoftInstaller $installer
    Write-Output "Verified Microsoft installer SHA-256: $((Get-FileHash -LiteralPath $installer -Algorithm SHA256).Hash)"
    if ($DownloadOnly) { exit 0 }
    Write-Output 'Follow the Microsoft installer; required components are already selected.'
    # User approved the visible interactive installer. Never force-close other VS sessions.
    $process = Start-Process -FilePath $installer -ArgumentList (Get-InstallArguments $Architecture) -WindowStyle Normal -PassThru -Wait
    if ($process.ExitCode -eq 3010) { Write-Output 'Restart Windows before preparing content.'; exit 3010 }
    if ($process.ExitCode -ne 0) { throw "Microsoft installer ended with $($process.ExitCode)." }
    $issue = Get-SetupIssue $SdkRoot $sdk.minimum_msvc $Architecture
    if ($issue) { throw "Setup is not ready: $issue" }
    if ($llvmIssue) {
        $result = Invoke-Llvm $sdk
        if ($result.Text) { Write-Output $result.Text }
        if ($result.Code -ne 0 -or (Get-LlvmIssue $sdk)) { throw 'LLVM installation failed. Retry when connected.' }
    }
    Write-Output 'Windows build components ready.'
    exit 0
} catch { [Console]::Error.WriteLine($_.Exception.Message); exit 1 }
finally { if ($cacheLock) { $cacheLock.Dispose() } }
