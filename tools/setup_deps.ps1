#requires -Version 5.1
# Sets up the C++ project dependencies for 64-bit and 32-bit builds:
#   - vcpkg + static wxWidgets (x64-windows-static, x86-windows-static)
#   - the VLC SDK and runtime for each architecture
# Run once (build.bat runs it by itself when something is missing).
param(
    [ValidateSet("x64", "x86")][string[]]$Arch = @("x64", "x86"),
    [switch]$SkipVlc,
    [switch]$SkipVcpkg
)
$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
$vcpkgDir = Join-Path $PSScriptRoot "vcpkg"
$vlcVersion = "3.0.23"
$buildtrees = "C:\vcb"
$depsLink = "C:\ump-deps"
$env:VCPKG_DISABLE_METRICS = "1"

if (-not $SkipVcpkg) {
    Write-Host "==> vcpkg" -ForegroundColor Cyan
    if (-not (Test-Path (Join-Path $vcpkgDir "vcpkg.exe"))) {
        if (-not (Test-Path $vcpkgDir)) {
            git clone --depth 1 https://github.com/microsoft/vcpkg.git $vcpkgDir
            if ($LASTEXITCODE -ne 0) { throw "git clone vcpkg failed." }
        }
        & (Join-Path $vcpkgDir "bootstrap-vcpkg.bat") -disableMetrics
        if ($LASTEXITCODE -ne 0) { throw "vcpkg bootstrap failed." }
    }

    # FFmpeg's configure breaks on paths with spaces ("Universal Media Player C++"):
    # the libraries are reached through a space-free junction to vcpkg_installed.
    $installed = Join-Path $root "vcpkg_installed"
    New-Item -ItemType Directory -Path $installed -Force | Out-Null
    if (-not (Test-Path $depsLink)) {
        New-Item -ItemType Junction -Path $depsLink -Target $installed | Out-Null
    }

    foreach ($a in $Arch) {
        Write-Host "==> static wxWidgets and FFmpeg for $a via vcpkg (can take an hour)" -ForegroundColor Cyan
        Push-Location $root
        try {
            # A short build folder: wxWidgets object paths under this project's long
            # path (with spaces) exceed MAX_PATH and the build fails without a log.
            & (Join-Path $vcpkgDir "vcpkg.exe") install --triplet "$a-windows-static" `
                "--x-install-root=$depsLink/$a" "--x-buildtrees-root=$buildtrees" --no-print-usage
            if ($LASTEXITCODE -ne 0) { throw "vcpkg install failed for $a." }
        } finally {
            Pop-Location
        }
    }
    # The build trees are only needed while building; they take several GB.
    if (Test-Path $buildtrees) { Remove-Item $buildtrees -Recurse -Force }
}

if (-not $SkipVlc) {
    foreach ($a in $Arch) {
        $vlcFlavor = if ($a -eq "x64") { "win64" } else { "win32" }
        $sdkDir = Join-Path $root "third_party\vlc-sdk-$a"
        $runtimeDir = Join-Path $root "resources\vlc-$a"
        if ((Test-Path (Join-Path $sdkDir "lib\libvlc.lib")) -and
            (Test-Path (Join-Path $runtimeDir "libvlc.dll"))) {
            continue
        }
        Write-Host "==> VLC $vlcVersion ($vlcFlavor)" -ForegroundColor Cyan
        # download.videolan.org serves the file itself; get.videolan.org returns a mirror page.
        $vlcUrl = "https://download.videolan.org/pub/videolan/vlc/$vlcVersion/$vlcFlavor/vlc-$vlcVersion-$vlcFlavor.zip"
        $tmpZip = Join-Path $env:TEMP "ump-cpp-vlc-$vlcVersion-$vlcFlavor.zip"
        $tmpExtract = Join-Path $env:TEMP "ump-cpp-vlc-extract-$vlcFlavor"
        if ((Test-Path $tmpZip) -and (Get-Item $tmpZip).Length -lt 10MB) {
            Remove-Item $tmpZip -Force
        }
        if (-not (Test-Path $tmpZip)) {
            $ProgressPreference = "SilentlyContinue"
            Invoke-WebRequest -Uri $vlcUrl -OutFile $tmpZip -UseBasicParsing
            if ((Get-Item $tmpZip).Length -lt 10MB) {
                Remove-Item $tmpZip -Force
                throw "VLC download from $vlcUrl is not a zip archive."
            }
        }
        if (Test-Path $tmpExtract) { Remove-Item $tmpExtract -Recurse -Force }
        Expand-Archive -Path $tmpZip -DestinationPath $tmpExtract -Force
        $vlcRoot = Get-ChildItem -Path $tmpExtract -Directory | Select-Object -First 1
        if (-not $vlcRoot) { throw "VLC archive did not contain a top-level folder." }

        $sdkSource = Join-Path $vlcRoot.FullName "sdk"
        if (Test-Path $sdkDir) { Remove-Item $sdkDir -Recurse -Force }
        New-Item -ItemType Directory -Path $sdkDir -Force | Out-Null
        if (Test-Path (Join-Path $sdkSource "lib\libvlc.lib")) {
            Copy-Item (Join-Path $sdkSource "include") $sdkDir -Recurse
            Copy-Item (Join-Path $sdkSource "lib") $sdkDir -Recurse
        } else {
            # The win32 archive ships no SDK. The headers are the same for both
            # architectures; the import library is generated from the DLL exports.
            $headers = Join-Path $root "third_party\vlc-sdk-x64\include"
            if (-not (Test-Path $headers)) { throw "Set up x64 first: its SDK provides the VLC headers." }
            Copy-Item $headers $sdkDir -Recurse
            $vswhere = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer\vswhere.exe"
            $vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
            $tools = Get-ChildItem (Join-Path $vs "VC\Tools\MSVC") -Directory | Sort-Object Name | Select-Object -Last 1
            $bin = Join-Path $tools.FullName "bin\Hostx64\x86"
            $exports = & (Join-Path $bin "dumpbin.exe") /nologo /exports (Join-Path $vlcRoot.FullName "libvlc.dll")
            $names = $exports | ForEach-Object { if ($_ -match '^\s+\d+\s+[0-9A-F]+\s+[0-9A-F]{8}\s+(libvlc_\w+)') { $Matches[1] } }
            if (-not $names) { throw "Could not read the exports of the 32-bit libvlc.dll." }
            $def = Join-Path $sdkDir "libvlc.def"
            (@("LIBRARY libvlc.dll", "EXPORTS") + ($names | ForEach-Object { "    $_" })) | Set-Content $def -Encoding ascii
            New-Item -ItemType Directory -Path (Join-Path $sdkDir "lib") -Force | Out-Null
            & (Join-Path $bin "lib.exe") /nologo /machine:x86 "/def:$def" "/out:$(Join-Path $sdkDir 'lib\libvlc.lib')"
            if ($LASTEXITCODE -ne 0) { throw "lib.exe failed to create the 32-bit libvlc.lib." }
        }

        # Runtime: same VLC files the Python build bundles.
        if (Test-Path $runtimeDir) { Remove-Item $runtimeDir -Recurse -Force }
        New-Item -ItemType Directory -Path $runtimeDir -Force | Out-Null
        Copy-Item (Join-Path $vlcRoot.FullName "libvlc.dll") $runtimeDir
        Copy-Item (Join-Path $vlcRoot.FullName "libvlccore.dll") $runtimeDir
        Copy-Item (Join-Path $vlcRoot.FullName "plugins") $runtimeDir -Recurse
        Remove-Item $tmpExtract -Recurse -Force
    }
}

Write-Host "Done. Now run build.bat" -ForegroundColor Green
