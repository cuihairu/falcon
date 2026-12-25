; Falcon Windows 安装器（Inno Setup 6）
;
; 产物：falcon-desktop-setup-<version>.exe（nightly 分发名 falcon-desktop-setup-nightly.exe，
;       匹配 release 上传通配 falcon-desktop-*nightly*）
;
; 构建（CI Package (Windows) 步骤已把载荷暂存到 falcon-desktop/ 目录）：
;   ISCC.exe /DAppVersion=nightly /DVersionNumeric=0.1.0.0 /DStageDir=<abs>\falcon-desktop /O<abs> packaging\windows\setup.iss
;
; 资产重生成：python scripts/generate_installer_assets.py
; 注意：本安装包与 WiX MSI 安装包（falcon-desktop-<ver>-x64.msi）面向不同场景，
;       请用户二选一安装（本 .exe 为个人用户默认推荐）。

#ifndef AppVersion
  #define AppVersion "nightly"
#endif
#ifndef VersionNumeric
  #define VersionNumeric "0.1.0.0"
#endif
#ifndef StageDir
  ; 本地默认：仓库根相对路径（源文件路径相对本 iss 所在目录解析）
  #define StageDir "..\..\build-desktop\bin\Release\falcon-desktop"
#endif

[Setup]
; AppId 固定 GUID：每日覆盖安装合并为同一卸载条目（升级安装语义）
AppId={{8F3A5B7C-2E91-4D64-B1A0-9C7E52D84F16}
AppName=Falcon
AppVerName=Falcon {#AppVersion}
AppVersion={#AppVersion}
AppPublisher=Falcon Project
AppPublisherURL=https://github.com/cuihairu/falcon
AppSupportURL=https://github.com/cuihairu/falcon/issues
AppUpdatesURL=https://github.com/cuihairu/falcon/releases
AppCopyright=Copyright (C) 2025-2026 Falcon Project
AppComments=现代多协议资源传输引擎与下载管理器
; 装 Program Files（x64 位模式）——需求硬要求，需要管理员提权
DefaultDirName={autopf}\Falcon
DefaultGroupName=Falcon
DisableWelcomePage=no
DisableProgramGroupPage=yes
LicenseFile=..\..\LICENSE
SetupIconFile=..\..\apps\desktop\resources\windows\falcon.ico
UninstallDisplayIcon={app}\falcon-desktop.exe
UninstallDisplayName=Falcon Desktop
OutputBaseFilename=falcon-desktop-setup-{#AppVersion}
; 可执行文件 PE VERSIONINFO（需纯数字四段）
VersionInfoVersion={#VersionNumeric}
VersionInfoProductVersion={#VersionNumeric}
VersionInfoCompany=Falcon Project
VersionInfoDescription=Falcon Desktop Setup
VersionInfoProductName=Falcon Downloader
VersionInfoCopyright=Copyright (C) 2025-2026 Falcon Project
; 多 DPI 商业化品牌图集（100%/125%/150%/175%/200%/250%，暗紫 #171018 + 橙金渐变）
WizardImageFile=assets\wizard-100.bmp,assets\wizard-125.bmp,assets\wizard-150.bmp,assets\wizard-175.bmp,assets\wizard-200.bmp,assets\wizard-250.bmp
WizardSmallImageFile=assets\wizard-small-100.bmp,assets\wizard-small-125.bmp,assets\wizard-small-150.bmp,assets\wizard-small-175.bmp,assets\wizard-small-200.bmp,assets\wizard-small-250.bmp
WizardImageBackColor=$181017
WizardSmallImageBackColor=$FFFFFF
WizardImageStretch=yes
Compression=lzma2
SolidCompression=yes
WizardStyle=modern
; 120% 保持 164x314 左侧主视觉比例不失真，同时给中文文案预留充足空间
WizardSizePercent=120,120
WizardResizable=yes
PrivilegesRequired=admin
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
; 升级时目标程序在跑则先关（/SILENT 下自动执行，不弹窗）
CloseApplications=yes

[Languages]
; 使用 Inno Setup 内置 Default.isl 搭配下方 [Messages] 全中文覆盖，
; 避免 CI runner 镜像缺少社区版 ChineseSimplified.isl 导致编译失败
Name: "chinesesimplified"; MessagesFile: "compiler:Default.isl"

[LangOptions]
LanguageName=简体中文
LanguageID=$0804
LanguageCodePage=936
DialogFontName=Microsoft YaHei UI
DialogFontSize=9
WelcomeFontName=Microsoft YaHei UI
WelcomeFontSize=12
TitleFontName=Microsoft YaHei UI
TitleFontSize=15
CopyrightFontName=Microsoft YaHei UI
CopyrightFontSize=8

[Messages]
SetupWindowTitle=安装 - %1
ButtonBack=< 上一步(&B)
ButtonNext=下一步(&N) >
ButtonInstall=安装(&I)
ButtonOK=确定
ButtonCancel=取消
ButtonYes=是(&Y)
ButtonNo=否(&N)
ButtonFinish=完成(&F)
WelcomeLabel1=欢迎使用 [name] 安装向导
WelcomeLabel2=这将在您的计算机上安装 [name/ver]。%n%n建议您在继续之前关闭所有其他正在运行的应用程序。%n%n点击“下一步”继续，或点击“取消”退出安装。
WizardLicense=许可协议
LicenseLabel=在继续之前，请阅读以下重要信息。
LicenseLabel3=请仔细阅读以下许可协议。在继续安装之前，您必须接受此协议的条款。
LicenseAccepted=我接受此协议(&A)
LicenseNotAccepted=我不接受此协议(&D)
WizardSelectDir=选择目标位置
SelectDirDesc=您想将 [name] 安装在什么位置？
SelectDirLabel3=安装程序将把 [name] 安装到以下文件夹中。
SelectDirBrowseLabel=如要继续，请点击“下一步”。如果您想选择其他文件夹，请点击“浏览”。
ButtonBrowse=浏览(&R)...
DiskSpaceGBLabel=至少需要 [gb] GB 的可用磁盘空间。
DiskSpaceMBLabel=至少需要 [mb] MB 的可用磁盘空间。
WizardSelectTasks=选择附加任务
SelectTasksDesc=您想要执行哪些附加任务？
SelectTasksLabel2=请选择在安装 [name] 期间希望执行的附加任务，然后点击“下一步”。
WizardReady=准备安装
ReadyLabel1=安装程序已准备好在您的计算机上安装 [name]。
ReadyLabel2a=点击“安装”继续此安装过程。如果您想查看或更改任何设置，请点击“上一步”。
ReadyMemoDir=目标位置：
ReadyMemoTasks=附加任务：
WizardInstalling=正在安装
InstallingLabel=请稍候，安装程序正在您的计算机上安装 [name]。
FinishedHeadingLabel=[name] 安装向导已完成
FinishedLabelNoIcons=安装程序已在您的计算机上完成 [name] 的安装。
FinishedLabel=安装程序已在您的计算机上完成 [name] 的安装。您可以通过已创建的快捷方式运行此应用程序。
ClickFinish=点击“完成”退出安装向导。
ExitSetupTitle=退出安装
ExitSetupMessage=安装尚未完成。如果您现在退出，程序将不会被安装。%n%n您可以稍后重新运行安装程序以完成安装。%n%n确定要退出安装吗？

[Types]
Name: "full"; Description: "完整安装"

[Components]
Name: "app"; Description: "Falcon 桌面版（含 CLI 与 Daemon）"; Types: full; Flags: fixed

[Tasks]
Name: "desktopicon"; Description: "创建桌面快捷方式(&D)"; Flags: unchecked

[Files]
; 载荷 = Package (Windows) 暂存的完整运行时（exe/DLL/qt.conf/plugins/CRT）
Source: "{#StageDir}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs

[Icons]
Name: "{group}\Falcon Desktop"; Filename: "{app}\falcon-desktop.exe"; WorkingDir: "{app}"
; 卸载入口（开始菜单；控制面板/设置卸载条目由 Inno 注册表键自动生成）
Name: "{group}\卸载 Falcon Desktop"; Filename: "{uninstallexe}"
Name: "{autodesktop}\Falcon Desktop"; Filename: "{app}\falcon-desktop.exe"; WorkingDir: "{app}"; Tasks: desktopicon

[Run]
Filename: "{app}\falcon-desktop.exe"; Description: "立即启动 Falcon(&L)"; Flags: nowait postinstall skipifsilent unchecked

[UninstallDelete]
; 卸载时清理可能的用户运行时残留（日志/缓存；用户数据目录不在 {app} 内）
Type: filesandordirs; Name: "{app}\logs"

[Code]
procedure RelayoutWelcomePage;
begin
  WizardForm.WelcomeLabel1.AutoSize := True;
  WizardForm.WelcomeLabel1.WordWrap := True;
  WizardForm.WelcomeLabel2.AutoSize := True;
  WizardForm.WelcomeLabel2.WordWrap := True;
  WizardForm.WelcomeLabel2.Top :=
    WizardForm.WelcomeLabel1.Top + WizardForm.WelcomeLabel1.Height + ScaleY(12);
end;

procedure RelayoutFinishedPage;
begin
  WizardForm.FinishedHeadingLabel.AutoSize := True;
  WizardForm.FinishedHeadingLabel.WordWrap := True;
  WizardForm.FinishedLabel.AutoSize := True;
  WizardForm.FinishedLabel.WordWrap := True;
  WizardForm.FinishedLabel.Top :=
    WizardForm.FinishedHeadingLabel.Top + WizardForm.FinishedHeadingLabel.Height + ScaleY(12);
  if WizardForm.RunList.Top < WizardForm.FinishedLabel.Top + WizardForm.FinishedLabel.Height + ScaleY(10) then
    WizardForm.RunList.Top :=
      WizardForm.FinishedLabel.Top + WizardForm.FinishedLabel.Height + ScaleY(10);
end;

procedure RelayoutInnerHeader;
begin
  WizardForm.PageNameLabel.AutoSize := True;
  WizardForm.PageNameLabel.WordWrap := True;
  WizardForm.PageDescriptionLabel.AutoSize := True;
  WizardForm.PageDescriptionLabel.WordWrap := True;
  WizardForm.PageDescriptionLabel.Top :=
    WizardForm.PageNameLabel.Top + WizardForm.PageNameLabel.Height + ScaleY(4);
end;

procedure InitializeWizard;
begin
  { 防止 Microsoft YaHei UI 在 125%–250% DPI 下因行高大于英文字体导致截断或压字 }
  RelayoutWelcomePage;
  RelayoutFinishedPage;
  RelayoutInnerHeader;
  WizardForm.SelectDirLabel.AutoSize := True;
  WizardForm.SelectDirLabel.WordWrap := True;
  WizardForm.SelectTasksLabel.AutoSize := True;
  WizardForm.SelectTasksLabel.WordWrap := True;
  WizardForm.ReadyLabel.AutoSize := True;
  WizardForm.ReadyLabel.WordWrap := True;
end;

procedure CurPageChanged(CurPageID: Integer);
begin
  if CurPageID = wpWelcome then
    RelayoutWelcomePage
  else if CurPageID = wpFinished then
    RelayoutFinishedPage
  else
    RelayoutInnerHeader;
end;
