# بناء ملف التثبيت لمشغل الوسائط الشامل بـ Inno Setup 6.
# مثبّت واحد فيه النسختان، ويختار نسخة الجهاز وقت التثبيت.
# الاستعمال من build_installer.bat:
#   build_installer.bat            يبني المثبّت (والبرنامجين أولًا إن لم يكونا مبنيين)
#   build_installer.bat rebuild    يبني البرنامجين من جديد أولًا
# الناتج في installer_output.

param([Parameter(ValueFromRemainingArguments = $true)][string[]]$Options)

$ErrorActionPreference = "Stop"
$root = $PSScriptRoot
$bin = Join-Path $root "bin"
$installerDir = Join-Path $root "installer"

function Say($text) { Write-Host $text }
function Fail($text) { Write-Host "خطأ / Error: $text" -ForegroundColor Red; exit 1 }

$rebuild = $false
foreach ($option in $Options) {
    switch ($option.ToLowerInvariant()) {
        "rebuild" { $rebuild = $true }
        { $_ -in "help", "-h", "/?" } {
            Say "build_installer.bat [rebuild]"
            exit 0
        }
        default { Fail "خيار غير معروف '$option' / Unknown option." }
    }
}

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
    $lines.Add("Root: HKCR; Subkey: `"$ext\OpenWithProgIds`"; ValueType: string; ValueName: `"UMP.MediaFile`"; ValueData: `"`"; Flags: uninsdeletevalue")
    $lines.Add("Root: HKLM; Subkey: `"Software\Universal Media Player\Capabilities\FileAssociations`"; ValueType: string; ValueName: `"$ext`"; ValueData: `"UMP.MediaFile`"; Flags: uninsdeletevalue")
    foreach ($verb in @(@("UMPPlay", "{cm:MenuPlay}", ""), @("UMPConvert", "{cm:MenuConvert}", "--convert "))) {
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

# البرنامجان كلاهما: المثبّت يختار نسخة الجهاز وقت التثبيت
foreach ($arch in @("x64", "x86")) {
    $bits = if ($arch -eq "x64") { "64" } else { "32" }
    $exe = if ($arch -eq "x64") { "UniversalMediaPlayer-x64.exe" } else { "UniversalMediaPlayer-win7-x86.exe" }
    if ($rebuild -or -not (Test-Path (Join-Path $bin $exe))) {
        Say "بناء البرنامج $bits بت أولًا / Building the $arch program"
        & (Join-Path $root "build.bat") $arch
        if ($LASTEXITCODE -ne 0) { Fail "فشل بناء البرنامج $bits بت / Program build failed." }
    }
    foreach ($needed in @($exe, "vlc-$arch\libvlc.dll", "vlc-$arch\plugins", "nvdaControllerClient$bits.dll")) {
        if (-not (Test-Path (Join-Path $bin $needed))) { Fail "ناقص في bin: $needed" }
    }
}

# تراخيص المكتبات كما وردت مع كل حزمة: من vcpkg للنسختين، ومن third_party
Say "جمع التراخيص / Collecting licenses"
$licenses = Join-Path $bin "licenses"
if (Test-Path $licenses) { Remove-Item -Recurse -Force $licenses }
New-Item -ItemType Directory -Force $licenses | Out-Null
foreach ($triplet in @("x64\x64-windows-static", "x86\x86-windows-static")) {
    $share = Join-Path $root "vcpkg_installed\$triplet\share"
    if (-not (Test-Path $share)) { continue }
    Get-ChildItem $share -Directory | ForEach-Object {
        $copyright = Join-Path $_.FullName "copyright"
        if (Test-Path $copyright) { Copy-Item $copyright (Join-Path $licenses "$($_.Name).txt") -Force }
    }
}
Copy-Item (Join-Path $root "third_party\signalsmith\signalsmith-stretch\LICENSE.txt") (Join-Path $licenses "signalsmith-stretch.txt")
Copy-Item (Join-Path $root "third_party\signalsmith\signalsmith-linear\LICENSE.txt") (Join-Path $licenses "signalsmith-linear.txt")
if ((Get-ChildItem $licenses).Count -lt 10) { Fail "تراخيص المكتبات ناقصة في $licenses" }

Say "بناء المثبّت / Compiling the installer"
& $iscc "/Q" "/DAppVersion=$version" (Join-Path $installerDir "UniversalMediaPlayer.iss")
if ($LASTEXITCODE -ne 0) { Fail "فشل بناء المثبّت / Installer build failed." }
$file = Join-Path $root "installer_output\Universal_Media_Player_Setup_$version.exe"
$size = [math]::Round((Get-Item $file).Length / 1MB, 1)

# update.json: به ينزّل البرنامج التحديث ويثبّته من داخله (core/update_check.cpp).
# الرابط إلى ملف آخر إصدار باسمه، لا إلى اسم الوسم: يعمل أيًّا كان الوسم
# (1.6.0 أو v1.6.0). والبصمة والحجم يتأكد بهما البرنامج أن الملف وصل كاملًا وسليمًا.
Say "كتابة update.json / Writing update.json"
$name = Split-Path $file -Leaf
$info = [ordered]@{
    version = $version
    full = [ordered]@{
        url = "https://github.com/omnya-tech/UniversalMediaPlayer/releases/latest/download/$name"
        sha256 = (Get-FileHash $file -Algorithm SHA256).Hash.ToLowerInvariant()
        size = (Get-Item $file).Length
    }
}
$infoFile = Join-Path $root "installer_output\update.json"
[IO.File]::WriteAllText($infoFile, ($info | ConvertTo-Json -Depth 4) + "`n", (New-Object System.Text.UTF8Encoding $false))

Say ""
Say "تم / Done:"
Say "  $file  ($size MB)"
Say "  $infoFile"
Say ""
Say "ارفع الملفين معًا في الإصدار على GitHub، بلا ملف .exe آخر، وإصدارًا عاديًا لا مسودة ولا تجريبيًا."
Say "Upload both files to the GitHub release, with no other .exe, as a normal release (not a draft or pre-release)."
