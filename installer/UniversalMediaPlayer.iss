; مثبّت مشغل الوسائط الشامل بـ Inno Setup 6، منقول من omnya_player_installer.iss.
;
; هوية البرنامج نفسها في ويندوز (المعرّف، والمجلد، واسم البرنامج، ومفاتيح
; الصيغ وقائمة الزر الأيمن): تثبيته على جهاز فيه الإصدار السابق تحديثٌ له،
; لا برنامج ثانٍ بجانبه.
;
; مثبّت واحد فيه المعماريتان: على ويندوز 64 بت يُثبّت برنامج 64 بت ومجلد
; vlc-x64، وعلى ويندوز 32 بت (ومنه ويندوز 7) برنامج 32 بت ومجلد vlc-x86،
; والبرنامج يُثبّت باسم واحد في الحالتين.
;
; لا تبنيه من هنا مباشرة: build_installer.bat يبني البرنامجين إن لزم، ويولّد
; قائمة الصيغ (extensions.iss)، ويمرر رقم الإصدار.

#ifndef AppVersion
  #define AppVersion "1.6.0"
#endif

#define MyAppName "Universal Media Player"
#define MyAppPublisher "Omnya Technology"
#define MyAppExeName "Universal Media Player.exe"
#define BinDir "..\bin"

[Setup]
AppId={{0D11ED1A-113D-4575-B7B0-E8F54093FE0D}
AppName={#MyAppName}
AppVersion={#AppVersion}
AppVerName={#MyAppName} {#AppVersion}
AppPublisher={#MyAppPublisher}
; يعمل على 32 و64 بت، وعلى 64 بت يُثبّت في وضع 64 بت (Program Files)
ArchitecturesAllowed=x86compatible x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
DefaultDirName={autopf}\Universal Media Player
DefaultGroupName={#MyAppName}
DisableProgramGroupPage=yes
UninstallDisplayIcon={app}\{#MyAppExeName}
SetupIconFile=..\resources\omnya_icon.ico
LicenseFile=..\LICENSE
OutputDir=..\installer_output
OutputBaseFilename=Universal_Media_Player_Setup_{#AppVersion}
Compression=lzma2/max
SolidCompression=yes
WizardStyle=classic
PrivilegesRequired=admin
; ويندوز 7 بتحديث SP1 فما بعده
MinVersion=6.1sp1
ShowLanguageDialog=yes
LanguageDetectionMethod=none
; البرنامج مفتوح أثناء التثبيت أو الإزالة: يُطلب إغلاقه
CloseApplications=yes

[Languages]
Name: "arabic"; MessagesFile: "compiler:Languages\Arabic.isl"
Name: "english"; MessagesFile: "compiler:Default.isl"

[CustomMessages]
arabic.AppName=مشغل الوسائط الشامل
arabic.AppDesc=مشغل وسائط متاح وسهل الاستخدام لقارئات الشاشة
arabic.MenuPlay=تشغيل بواسطة مشغل الوسائط الشامل
arabic.MenuConvert=تحويل بواسطة مشغل الوسائط الشامل
arabic.MenuConvertDir=تحويل المجلد بواسطة مشغل الوسائط الشامل
arabic.MediaFileDesc=ملف وسائط (مشغل الوسائط الشامل)
arabic.WarmingUp=جاري تجهيز محرك التشغيل لأول استخدام...
arabic.DeleteUserData=هل تريد حذف إعداداتك أيضًا؟%n%nيشمل ذلك العلامات المرجعية، ومواضع الاستئناف، والسرعة المحفوظة لكل ملف، والسجل.%n%nاختر «لا» إن كنت ستثبّت البرنامج مرة أخرى، فتجد كل شيء كما تركته.

english.AppName=Universal Media Player
english.AppDesc=Accessible and easy-to-use media player for screen readers
english.MenuPlay=Play with Universal Media Player
english.MenuConvert=Convert with Universal Media Player
english.MenuConvertDir=Convert folder with Universal Media Player
english.MediaFileDesc=Universal Media Player Media File
english.WarmingUp=Preparing the playback engine for first use...
english.DeleteUserData=Do you also want to delete your settings?%n%nThis includes bookmarks, resume positions, the saved speed of each file, and the log.%n%nChoose "No" if you will install the program again, so you find everything as you left it.

[Files]
; نسخة معمارية الجهاز وحدها، باسم واحد في الحالتين
Source: "{#BinDir}\UniversalMediaPlayer-x64.exe"; DestDir: "{app}"; DestName: "{#MyAppExeName}"; Check: Is64BitInstallMode; Flags: ignoreversion
Source: "{#BinDir}\UniversalMediaPlayer-win7-x86.exe"; DestDir: "{app}"; DestName: "{#MyAppExeName}"; Check: not Is64BitInstallMode; Flags: ignoreversion
Source: "{#BinDir}\nvdaControllerClient64.dll"; DestDir: "{app}"; Check: Is64BitInstallMode; Flags: ignoreversion
Source: "{#BinDir}\nvdaControllerClient32.dll"; DestDir: "{app}"; Check: not Is64BitInstallMode; Flags: ignoreversion
; محرك التشغيل: البرنامج يبحث عن مجلد معماريته بجانبه
Source: "{#BinDir}\vlc-x64\*"; DestDir: "{app}\vlc-x64"; Check: Is64BitInstallMode; Flags: ignoreversion recursesubdirs createallsubdirs
Source: "{#BinDir}\vlc-x86\*"; DestDir: "{app}\vlc-x86"; Check: not Is64BitInstallMode; Flags: ignoreversion recursesubdirs createallsubdirs
Source: "{#BinDir}\resources\*"; DestDir: "{app}\resources"; Flags: ignoreversion recursesubdirs createallsubdirs
Source: "..\LICENSE"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\THIRD-PARTY.md"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#BinDir}\licenses\*"; DestDir: "{app}\licenses"; Flags: ignoreversion

[InstallDelete]
; ما تركه الإصدار السابق (البايثون) في المجلد: مكتباته وVLC في _internal
Type: filesandordirs; Name: "{app}\_internal"

[Icons]
Name: "{group}\{cm:AppName}"; Filename: "{app}\{#MyAppExeName}"
Name: "{autodesktop}\{cm:AppName}"; Filename: "{app}\{#MyAppExeName}"

[UninstallDelete]
; مجلد الإعدادات لا يُمسح هنا: الإزالة تسأل أولًا (CurUninstallStepChanged)
Type: filesandordirs; Name: "{app}"

[Run]
; تسخين المحرك: البرنامج يقرأ مكتبات VLC مرة ويخرج بلا نافذة، فأول فتح حقيقي أسرع
Filename: "{app}\{#MyAppExeName}"; Parameters: "--warmup"; StatusMsg: "{cm:WarmingUp}"; Flags: runhidden waituntilterminated
Filename: "{app}\{#MyAppExeName}"; Description: "{cm:LaunchProgram,{cm:AppName}}"; Flags: nowait postinstall skipifsilent

[UninstallRun]
; مواعيد التسجيل في «جدولة المهام» تُحذف مع البرنامج (--remove-scheduled-tasks)
Filename: "{app}\{#MyAppExeName}"; Parameters: "--remove-scheduled-tasks"; Flags: runhidden waituntilterminated; RunOnceId: "RemoveScheduledTasks"

[Registry]
Root: HKCR; Subkey: "UMP.MediaFile"; ValueType: string; ValueName: ""; ValueData: "{cm:MediaFileDesc}"; Flags: uninsdeletekey
Root: HKCR; Subkey: "UMP.MediaFile\DefaultIcon"; ValueType: string; ValueName: ""; ValueData: "{app}\{#MyAppExeName},0"; Flags: uninsdeletekey
Root: HKCR; Subkey: "UMP.MediaFile\shell\open\command"; ValueType: string; ValueName: ""; ValueData: """{app}\{#MyAppExeName}"" ""%1"""; Flags: uninsdeletekey
Root: HKLM; Subkey: "Software\Universal Media Player\Capabilities"; ValueType: string; ValueName: "ApplicationName"; ValueData: "{cm:AppName}"; Flags: uninsdeletekey
Root: HKLM; Subkey: "Software\Universal Media Player\Capabilities"; ValueType: string; ValueName: "ApplicationDescription"; ValueData: "{cm:AppDesc}"; Flags: uninsdeletekey
Root: HKLM; Subkey: "Software\RegisteredApplications"; ValueType: string; ValueName: "UniversalMediaPlayer_UMP"; ValueData: "Software\Universal Media Player\Capabilities"; Flags: uninsdeletevalue
; «تحويل المجلد» في قائمة المجلدات
Root: HKCR; Subkey: "Directory\shell\UMPConvertDir"; ValueType: string; ValueName: ""; ValueData: "{cm:MenuConvertDir}"; Flags: uninsdeletekey
Root: HKCR; Subkey: "Directory\shell\UMPConvertDir"; ValueType: string; ValueName: "Icon"; ValueData: """{app}\{#MyAppExeName}"""; Flags: uninsdeletekey
Root: HKCR; Subkey: "Directory\shell\UMPConvertDir\command"; ValueType: string; ValueName: ""; ValueData: """{app}\{#MyAppExeName}"" --convert-folder ""%1"""; Flags: uninsdeletekey
; لكل صيغة: «فتح باستخدام»، و«تشغيل» و«تحويل» في القائمة (يولّدها build_installer.ps1)
#include "extensions.iss"

[Code]
{ قائمة الامتدادات المسجّلة، يولّدها build_installer.ps1 مع extensions.iss }
#include "extension_list.iss"

function GetSettingsFilePath(): String;
begin
  Result := ExpandConstant('{userappdata}') + '\Omnya\settings.json';
end;

{ أول تثبيت: لغة البرنامج هي لغة المثبّت. ملف موجود (من النسخة البايثون
  أو تثبيت سابق) لا يُلمس }
procedure WriteInitialLanguageSetting();
var
  SettingsPath, LangCode: String;
begin
  SettingsPath := GetSettingsFilePath();
  if FileExists(SettingsPath) then
    exit;
  if ActiveLanguage() = 'arabic' then
    LangCode := 'ar'
  else
    LangCode := 'en';
  ForceDirectories(ExtractFileDir(SettingsPath));
  SaveStringToFile(SettingsPath, '{"language": "' + LangCode + '"}', False);
end;

procedure CleanOldRegistryGhosts();
var
  ExtString, Ext: String;
  P: Integer;
begin
  { أشباح أسماء قديمة قبل تسجيل المفاتيح الجديدة }
  RegDeleteKeyIncludingSubkeys(HKEY_CURRENT_USER, 'Software\Classes\Directory\shell\OmnyaConvertDir');
  RegDeleteKeyIncludingSubkeys(HKEY_CURRENT_USER, 'Software\Classes\Directory\shell\UMPConvertDir');
  RegDeleteKeyIncludingSubkeys(HKEY_CURRENT_USER, 'Software\Classes\Omnya.MediaFile');
  RegDeleteKeyIncludingSubkeys(HKEY_CURRENT_USER, 'Software\Classes\UMP.MediaFile');
  ExtString := GetExtensionList();
  while Length(ExtString) > 0 do
  begin
    P := Pos('|', ExtString);
    if P = 0 then
      break;
    Ext := Copy(ExtString, 1, P - 1);
    Delete(ExtString, 1, P);
    RegDeleteKeyIncludingSubkeys(HKEY_CURRENT_USER, 'Software\Classes\SystemFileAssociations\' + Ext + '\shell\OmnyaPlay');
    RegDeleteKeyIncludingSubkeys(HKEY_CURRENT_USER, 'Software\Classes\SystemFileAssociations\' + Ext + '\shell\OmnyaConvert');
    RegDeleteKeyIncludingSubkeys(HKEY_CURRENT_USER, 'Software\Classes\SystemFileAssociations\' + Ext + '\shell\UMPPlay');
    RegDeleteKeyIncludingSubkeys(HKEY_CURRENT_USER, 'Software\Classes\SystemFileAssociations\' + Ext + '\shell\UMPConvert');
  end;
end;

procedure CurStepChanged(CurStep: TSetupStep);
begin
  if CurStep = ssInstall then
    CleanOldRegistryGhosts();
  if CurStep = ssPostInstall then
    WriteInitialLanguageSetting();
end;

{ أسماء البرامج التي يحفظها ويندوز في MuiCache بمسار الـ exe: بعد الإزالة كان
  الاسم يبقى ظاهرًا في «فتح باستخدام» }
procedure CleanMuiCache();
var
  Names: TArrayOfString;
  I: Integer;
  ExePath, Key: String;
begin
  Key := 'Software\Classes\Local Settings\Software\Microsoft\Windows\Shell\MuiCache';
  ExePath := LowerCase(ExpandConstant('{app}\{#MyAppExeName}'));
  if RegGetValueNames(HKEY_CURRENT_USER, Key, Names) then
    for I := 0 to GetArrayLength(Names) - 1 do
      if Pos(ExePath, LowerCase(Names[I])) = 1 then
        RegDeleteValue(HKEY_CURRENT_USER, Key, Names[I]);
end;

{ ما يكتبه ويندوز وحده حين يفتح المستخدم ملفًا بالبرنامج. UserChoice يُمسح
  فقط إن كان برنامجنا، فلا تُلمس اختيارات المستخدم لبرامج أخرى }
procedure CleanWindowsGeneratedKeys(Ext: String);
var
  Names: TArrayOfString;
  I: Integer;
  Base, Value: String;
begin
  Base := 'Software\Microsoft\Windows\CurrentVersion\Explorer\FileExts\' + Ext;
  RegDeleteValue(HKEY_CURRENT_USER, Base + '\OpenWithProgids', 'UMP.MediaFile');
  if RegGetValueNames(HKEY_CURRENT_USER, Base + '\OpenWithList', Names) then
    for I := 0 to GetArrayLength(Names) - 1 do
      if RegQueryStringValue(HKEY_CURRENT_USER, Base + '\OpenWithList', Names[I], Value) then
        if LowerCase(Value) = LowerCase('{#MyAppExeName}') then
          RegDeleteValue(HKEY_CURRENT_USER, Base + '\OpenWithList', Names[I]);
  if RegQueryStringValue(HKEY_CURRENT_USER, Base + '\UserChoice', 'ProgId', Value) then
    if (Value = 'UMP.MediaFile') or (Pos(LowerCase('{#MyAppExeName}'), LowerCase(Value)) > 0) then
      RegDeleteKeyIncludingSubkeys(HKEY_CURRENT_USER, Base + '\UserChoice');
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
var
  ExtString, Ext: String;
  P: Integer;
begin
  { الإعدادات بعد الإزالة بسؤال المستخدم: الافتراضي «لا»، والإزالة الصامتة تحتفظ بها }
  if CurUninstallStep = usPostUninstall then
  begin
    if (not UninstallSilent) and
       (SuppressibleMsgBox(CustomMessage('DeleteUserData'), mbConfirmation, MB_YESNO or MB_DEFBUTTON2, IDNO) = IDYES) then
    begin
      DelTree(ExpandConstant('{userappdata}\Omnya'), True, True, True);
      DelTree(ExpandConstant('{userappdata}\OmniaPlayer'), True, True, True);
    end;
  end;

  if CurUninstallStep = usUninstall then
  begin
    RegDeleteKeyIncludingSubkeys(HKEY_CLASSES_ROOT, 'Directory\shell\UMPConvertDir');
    RegDeleteKeyIncludingSubkeys(HKEY_CLASSES_ROOT, 'UMP.MediaFile');
    RegDeleteKeyIncludingSubkeys(HKEY_LOCAL_MACHINE, 'Software\Universal Media Player');
    RegDeleteKeyIncludingSubkeys(HKEY_CURRENT_USER, 'Software\Universal Media Player');
    RegDeleteKeyIncludingSubkeys(HKEY_CURRENT_USER, 'Software\Classes\Applications\{#MyAppExeName}');
    RegDeleteKeyIncludingSubkeys(HKEY_CLASSES_ROOT, 'Applications\{#MyAppExeName}');
    CleanMuiCache();
    ExtString := GetExtensionList();
    while Length(ExtString) > 0 do
    begin
      P := Pos('|', ExtString);
      if P = 0 then
        break;
      Ext := Copy(ExtString, 1, P - 1);
      Delete(ExtString, 1, P);
      RegDeleteKeyIncludingSubkeys(HKEY_CLASSES_ROOT, 'SystemFileAssociations\' + Ext + '\shell\UMPPlay');
      RegDeleteKeyIncludingSubkeys(HKEY_CLASSES_ROOT, 'SystemFileAssociations\' + Ext + '\shell\UMPConvert');
      RegDeleteValue(HKEY_CLASSES_ROOT, Ext + '\OpenWithProgIds', 'UMP.MediaFile');
      CleanWindowsGeneratedKeys(Ext);
    end;
  end;
end;
