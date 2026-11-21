# بناء ملف التثبيت لمشغل الوسائط الشامل (نسخة C++) بـ Inno Setup 6.
# الاستعمال من build_installer.bat:
#   build_installer.bat            مثبّتان: 64 بت و32 بت
#   build_installer.bat x64        64 بت فقط
#   build_installer.bat x86        32 بت فقط (ويندوز 7 فما بعده)
#   build_installer.bat rebuild    يبني البرنامج من جديد أولًا
# الناتج في installer_output.

param([Parameter(ValueFromRemainingArguments = $true)][string[]]$Options)

$ErrorActionPreference = "Stop"
$root = $PSScriptRoot
$bin = Join-Path $root "bin"
$installerDir = Join-Path $root "installer"

function Say($text) { Write-Host $text }
function Fail($text) { Write-Host "خطأ / Error: $text" -ForegroundColor Red; exit 1 }

$archs = @()
$rebuild = $false
foreach ($option in $Options) {
    switch ($option.ToLowerInvariant()) {
        "x64" { $archs += "x64" }
        "x86" { $archs += "x86" }
        "rebuild" { $rebuild = $true }
        { $_ -in "help", "-h", "/?" } {
            Say "build_installer.bat [x64] [x86] [rebuild]"
            exit 0
        }
        default { Fail "خيار غير معروف '$option' / Unknown option." }
    }
}
if (-not $archs) { $archs = @("x64", "x86") }

# Inno Setup 6: من PATH، وإلا مكان تثبيته المعتاد
$iscc = (Get-Command ISCC.exe -ErrorAction SilentlyContinue).Source
if (-not $iscc) {
    foreach ($candidate in @("${env:ProgramFiles(x86)}\Inno Setup 6\ISCC.exe", "$env:ProgramFiles\Inno Setup 6\ISCC.exe",
                             "$env:LOCALAPPDATA\Programs\Inno Setup 6\ISCC.exe")) {
        if (Test-Path $candidate) { $iscc = $candidate; break }
    }
}
if (-not $iscc) { Fail "لم أجد Inno Setup 6. ثبّته من https://jrsoftware.org/isdl.php / Inno Setup 6 not found." }

# الإصدار من CMakeLists.txt (project(... VERSION x.y.z))
$cmake = Get-Content (Join-Path $root "CMakeLists.txt") -Raw
if ($cmake -notmatch 'project\([^)]*VERSION\s+([0-9.]+)') { Fail "لم أجد رقم الإصدار في CMakeLists.txt" }
$version = $Matches[1]

# الصيغ المسجّلة مع البرنامج، كما في مثبّت النسخة البايثون
$extensions = @(".mp3", ".wav", ".flac", ".m4a", ".aac", ".ogg", ".wma", ".oga", ".opus", ".aiff", ".aif", ".ape",
    ".alac", ".amr", ".caf", ".au", ".mid", ".midi", ".ac3", ".dts", ".mka", ".weba", ".tta", ".wv", ".mpc",
    ".spx", ".dsf", ".dff", ".voc", ".gsm", ".mpa", ".tsa", ".mus", ".mp4", ".mkv", ".avi", ".mov", ".wmv",
    ".flv", ".webm", ".mpg", ".mpeg", ".mpe", ".mas", ".npa", ".m4v", ".3gp", ".3g2", ".ts", ".mts", ".m2ts",
    ".vob", ".ogv", ".rm", ".rmvb", ".asf", ".divx", ".f4v", ".mxf", ".qt", ".wtv", ".ogm", ".y4m", ".nut")
$lines = New-Object System.Collections.Generic.List[string]
foreach ($ext in $extensions) {
    $lines.Add("; --- $ext ---")
    $lines.Add("Root: HKCR; Subkey: `"$ext\OpenWithProgIds`"; ValueType: string; ValueName: `"UMPCpp.MediaFile`"; ValueData: `"`"; Flags: uninsdeletevalue")
    $lines.Add("Root: HKLM; Subkey: `"Software\Universal Media Player C++\Capabilities\FileAssociations`"; ValueType: string; ValueName: `"$ext`"; ValueData: `"UMPCpp.MediaFile`"; Flags: uninsdeletevalue")
    foreach ($verb in @(@("UMPCppPlay", "{cm:MenuPlay}", ""), @("UMPCppConvert", "{cm:MenuConvert}", "--convert "))) {
        $key = "SystemFileAssociations\$ext\shell\$($verb[0])"
        $lines.Add("Root: HKCR; Subkey: `"$key`"; ValueType: string; ValueName: `"`"; ValueData: `"$($verb[1])`"; Flags: uninsdeletekey")
        $lines.Add("Root: HKCR; Subkey: `"$key`"; ValueType: string; ValueName: `"Icon`"; ValueData: `"`"`"{app}\{#MyAppExeName}`"`"`"")
        $lines.Add("Root: HKCR; Subkey: `"$key\command`"; ValueType: string; ValueName: `"`"; ValueData: `"`"`"{app}\{#MyAppExeName}`"`" $($verb[2])`"`"%1`"`"`"")
    }
}
$utf8Bom = New-Object System.Text.UTF8Encoding $true
[IO.File]::WriteAllLines((Join-Path $installerDir "extensions.iss"), $lines, $utf8Bom)
$list = ($extensions -join "|") + "|"
[IO.File]::WriteAllLines((Join-Path $installerDir "extension_list.iss"), @(
    "function GetExtensionList(): String;", "begin", "  Result := '$list';", "end;"), $utf8Bom)

$built = @()
foreach ($arch in $archs) {
    $bits = if ($arch -eq "x64") { "64" } else { "32" }
    $exe = if ($arch -eq "x64") { "UniversalMediaPlayer-x64.exe" } else { "UniversalMediaPlayer-win7-x86.exe" }
    if ($rebuild -or -not (Test-Path (Join-Path $bin $exe))) {
        Say "بناء البرنامج $bits بت أولًا / Building the $arch program"
        & (Join-Path $root "build.bat") $arch
        if ($LASTEXITCODE -ne 0) { Fail "فشل بناء البرنامج $bits بت / Program build failed." }
    }
    foreach ($needed in @($exe, "vlc-$arch\libvlc.dll", "vlc-$arch\plugins")) {
        if (-not (Test-Path (Join-Path $bin $needed))) { Fail "ناقص في bin: $needed" }
    }
    Say "بناء مثبّت $bits بت / Compiling the $arch installer"
    & $iscc "/Q" "/DArch=$arch" "/DAppVersion=$version" (Join-Path $installerDir "UniversalMediaPlayer.iss")
    if ($LASTEXITCODE -ne 0) { Fail "فشل بناء مثبّت $bits بت / Installer build failed." }
    $built += Join-Path $root "installer_output\Universal_Media_Player_Cpp_Setup_${version}_$arch.exe"
}

Say ""
Say "تم / Done:"
foreach ($file in $built) {
    $size = [math]::Round((Get-Item $file).Length / 1MB, 1)
    Say "  $file  ($size MB)"
}
