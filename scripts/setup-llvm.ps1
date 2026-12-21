# Installs the pinned official LLVM subset ps2-native compiles with (clang, clang++, lld-link, llvm-ar, llvm-rc, llvm-mt
# and Clang's own headers) into <ToolchainRoot>\llvm-<Version>-<Architecture>, shared by every game. Only building uses
# it: a prepared game runs on the MSVC runtime alone. The archive is verified by SHA-256 before anything is extracted, and
# the extraction goes to a staging folder renamed into place, so a partial install never looks installed.
param(
    [Parameter(Mandatory=$true)][string]$ToolchainRoot,
    [Parameter(Mandatory=$true)][string]$Version,
    [Parameter(Mandatory=$true)][string]$Url,
    [Parameter(Mandatory=$true)][string]$Sha256,
    [Parameter(Mandatory=$true)][string[]]$Members,
    [string]$CacheDirectory,
    [string]$Archive,       # an already downloaded copy of the pinned archive (still verified)
    [ValidateSet('x64', 'arm64')][string]$Architecture = 'x64',
    [switch]$Check          # report only: exit 0 when installed, 2 when not
)
$ErrorActionPreference = 'Stop'
$env:PSModulePath = Join-Path $PSHOME 'Modules'
$Sha256 = $Sha256.ToLowerInvariant()
$Members = @($Members | ForEach-Object { $_ -split ',' } | Where-Object { $_ })  # -File passes a list as one string
$target = Join-Path ([IO.Path]::GetFullPath($ToolchainRoot)) "llvm-$Version-$Architecture"
$manifest = Join-Path $target '.ps2n-toolchain.json'

function Test-Installed {
    if (-not (Test-Path -LiteralPath $manifest)) { return $false }
    $recorded = Get-Content -LiteralPath $manifest -Raw -Encoding UTF8 | ConvertFrom-Json
    if ($recorded.sha256 -ne $Sha256 -or $recorded.version -ne $Version) { return $false }
    foreach ($member in $Members) { if (-not (Test-Path -LiteralPath (Join-Path $target $member))) { return $false } }
    return $true
}

if ($Check) { if (Test-Installed) { Write-Output "LLVM $Version ready: $target"; exit 0 } else { Write-Output "LLVM $Version is not installed."; exit 2 } }
$lock = $null
try {
    $null = New-Item -ItemType Directory -Force -Path $ToolchainRoot
    $lock = [IO.File]::Open((Join-Path $ToolchainRoot "llvm-$Version.lock"), [IO.FileMode]::OpenOrCreate,
        [IO.FileAccess]::ReadWrite, [IO.FileShare]::None)
    if (Test-Installed) { Write-Output "LLVM $Version ready: $target"; exit 0 }
    $leaf = [Uri]::UnescapeDataString(([Uri]$Url).Segments[-1])
    if (-not $Archive) {
        if (-not $CacheDirectory) { throw 'A download cache directory is required.' }
        $null = New-Item -ItemType Directory -Force -Path $CacheDirectory
        $Archive = Join-Path ([IO.Path]::GetFullPath($CacheDirectory)) $leaf
        if (-not (Test-Path -LiteralPath $Archive)) {
            $partial = "$Archive.part"
            Write-Output "Downloading LLVM $Version from the official release (resumable)..."
            & (Join-Path $env:SystemRoot 'System32/curl.exe') --fail --location --proto '=https' --proto-redir '=https' `
                --continue-at - --retry 3 --connect-timeout 30 --speed-limit 65536 --speed-time 60 --silent --show-error `
                --output $partial $Url
            if ($LASTEXITCODE -ne 0) { throw "LLVM download stopped (curl $LASTEXITCODE). The partial file is kept; retry to resume." }
            Move-Item -LiteralPath $partial -Destination $Archive
        }
    }
    $actual = (Get-FileHash -LiteralPath $Archive -Algorithm SHA256).Hash.ToLowerInvariant()
    if ($actual -ne $Sha256) {
        if ($CacheDirectory -and $Archive.StartsWith([IO.Path]::GetFullPath($CacheDirectory))) { Remove-Item -LiteralPath $Archive }
        throw "LLVM archive SHA-256 mismatch (expected $Sha256, got $actual). It was not used."
    }
    $prefix = $leaf -replace '\.tar\.xz$', ''
    $staging = "$target.staging-$([guid]::NewGuid().ToString('N'))"
    $null = New-Item -ItemType Directory -Path $staging
    try {
        Write-Output "Extracting the LLVM components ps2-native uses..."
        & (Join-Path $env:SystemRoot 'System32/tar.exe') -xf $Archive -C $staging --strip-components 1 ($Members | ForEach-Object { "$prefix/$_" })
        if ($LASTEXITCODE -ne 0) { throw "tar failed with exit code $LASTEXITCODE." }
        foreach ($member in $Members) { if (-not (Test-Path -LiteralPath (Join-Path $staging $member))) { throw "The archive lacks $member." } }
        [ordered]@{ version = $Version; sha256 = $Sha256; url = $Url; members = $Members; license = 'Apache-2.0 WITH LLVM-exception' } |
            ConvertTo-Json | Set-Content -LiteralPath (Join-Path $staging '.ps2n-toolchain.json') -Encoding UTF8
        if (Test-Path -LiteralPath $target) { Remove-Item -LiteralPath $target -Recurse -Force }  # an older, incomplete install
        Move-Item -LiteralPath $staging -Destination $target
    } finally { if (Test-Path -LiteralPath $staging) { Remove-Item -LiteralPath $staging -Recurse -Force } }
    # The download is only needed again for another version: keep the disk for the games.
    if ($CacheDirectory -and $Archive.StartsWith([IO.Path]::GetFullPath($CacheDirectory))) { Remove-Item -LiteralPath $Archive }
    Write-Output "LLVM $Version ready: $target"
    exit 0
} catch { [Console]::Error.WriteLine($_.Exception.Message); exit 1 }
finally { if ($lock) { $lock.Dispose() } }
