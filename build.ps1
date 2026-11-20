#requires -Version 5.1
# بناء Universal Media Player C++ في مجلد bin، مثل المصحف ومواقيت الصلاة.
# Builds Universal Media Player C++ into the bin folder.
#
# الاستعمال / Usage:
#   build.bat              بناء نسختي 64 و32 بت في bin
#   build.bat x64          نسخة 64 بت فقط
#   build.bat x86          نسخة 32 بت فقط (ويندوز 7 فأحدث)
#   build.bat clean        حذف مجلدات البناء ثم البناء من الصفر
#   build.bat debug        نسخة Debug بـ 64 بت للتطوير (في build فقط، لا في bin)
#   build.bat help         عرض هذه المساعدة
# يمكن الجمع: build.bat clean x86

param([Parameter(ValueFromRemainingArguments = $true)][string[]]$Options)

$ErrorActionPreference = "Stop"
$root = $PSScriptRoot
$binDir = Join-Path $root "bin"
$archs = @()
$clean = $false
$debug = $false

function Say([string]$text) { Write-Host "==> $text" -ForegroundColor Cyan }
function Fail([string]$text) {
    Write-Host "خطأ / Error: $text" -ForegroundColor Red
    exit 1
}

foreach ($option in $Options) {
    switch ($option.ToLowerInvariant().TrimStart('-', '/')) {
        "x64"   { $archs += "x64" }
        "x86"   { $archs += "x86" }
        "32"    { $archs += "x86" }
        "64"    { $archs += "x64" }
        "clean" { $clean = $true }
        "debug" { $debug = $true }
        { $_ -in "help", "h", "?" } {
            Get-Content $PSCommandPath -Encoding UTF8 | Select-Object -Skip 1 -First 11 |
                ForEach-Object { $_ -replace '^# ?', '' }
            exit 0
        }
        default { Fail "خيار غير معروف '$option'. اكتب build.bat help / Unknown option." }
    }
}
if ($debug) {
    if ($archs | Where-Object { $_ -ne "x64" }) { Fail "نسخة Debug بـ 64 بت فقط / Debug is x64-only." }
    $archs = @("x64")
} elseif (-not $archs) {
    $archs = @("x64", "x86")
}
$archs = $archs | Select-Object -Unique

# CMake: من PATH، وإلا النسخة المرفقة مع Visual Studio.
$cmake = (Get-Command cmake -ErrorAction SilentlyContinue).Source
if (-not $cmake) {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer\vswhere.exe"
    if (Test-Path $vswhere) {
        $vs = & $vswhere -latest -products * -property installationPath
        $candidate = Join-Path $vs "Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
        if (Test-Path $candidate) { $cmake = $candidate }
    }
}
if (-not $cmake) { Fail "لم أجد CMake. ثبّته أو ثبّت Visual Studio 2022 مع أدوات C++ / CMake not found." }

$env:VCPKG_DISABLE_METRICS = "1"
$built = @()

foreach ($arch in $archs) {
    $config = if ($debug) { "Debug" } else { "Release" }
    $preset = "msvc-$arch-" + $config.ToLowerInvariant()
    $buildDir = Join-Path $root "build\$preset"
    $bits = if ($arch -eq "x64") { "64" } else { "32" }

    # المكتبات: أول مرة فقط، ولهذه المعمارية فقط.
    # wxWidgets وFFmpeg عبر الوصلة C:\ump-deps (مسار بلا مسافات، tools\setup_deps.ps1).
    $haveWx = (Test-Path "C:\ump-deps\$arch\$arch-windows-static\share\wxwidgets") -and
              (Test-Path "C:\ump-deps\$arch\$arch-windows-static\share\ffmpeg")
    $haveVlc = (Test-Path (Join-Path $root "third_party\vlc-sdk-$arch\lib\libvlc.lib")) -and
               (Test-Path (Join-Path $root "resources\vlc-$arch\libvlc.dll"))
    if (-not ($haveWx -and $haveVlc)) {
        Say "تجهيز مكتبات $bits بت لأول مرة (قد يستغرق ربع ساعة أو أكثر) / Setting up $arch dependencies"
        $setupArgs = @("-NoProfile", "-ExecutionPolicy", "Bypass", "-File",
                       (Join-Path $root "tools\setup_deps.ps1"), "-Arch", $arch)
        if ($haveWx) { $setupArgs += "-SkipVcpkg" }
        if ($haveVlc) { $setupArgs += "-SkipVlc" }
        & powershell @setupArgs
        if ($LASTEXITCODE -ne 0) { Fail "فشل تجهيز مكتبات $bits بت / Dependency setup failed." }
    }

    if ($clean -and (Test-Path $buildDir)) {
        Say "حذف مجلد البناء القديم / Removing $buildDir"
        Remove-Item $buildDir -Recurse -Force
    }

    Push-Location $root
    try {
        Say "تهيئة $bits بت / Configuring $preset"
        & $cmake --preset $preset
        if ($LASTEXITCODE -ne 0) { Fail "فشلت تهيئة $bits بت / Configure failed." }

        Say "بناء $bits بت / Building $preset"
        & $cmake --build --preset $preset --parallel
        if ($LASTEXITCODE -ne 0) { Fail "فشل بناء $bits بت / Build failed." }

        if ($debug) {
            $built += Get-ChildItem (Join-Path $buildDir $config) -Filter "UniversalMediaPlayer-*.exe" |
                Select-Object -ExpandProperty FullName
        } else {
            Say "نسخ $bits بت إلى bin / Installing into $binDir"
            & $cmake --install $buildDir --config $config --prefix $binDir
            if ($LASTEXITCODE -ne 0) { Fail "فشل النسخ إلى bin / Install step failed." }
            $exeName = if ($arch -eq "x64") { "UniversalMediaPlayer-x64.exe" } else { "UniversalMediaPlayer-win7-x86.exe" }
            $built += Join-Path $binDir $exeName
        }
    } finally {
        Pop-Location
    }
}

Write-Host ""
Write-Host "تم البناء بنجاح / Build succeeded" -ForegroundColor Green
foreach ($exe in $built) { Write-Host "  $exe" }
exit 0
