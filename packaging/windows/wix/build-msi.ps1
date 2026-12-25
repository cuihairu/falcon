<#
.SYNOPSIS
    Build the Falcon Desktop WiX v5 MSI installer (falcon-desktop-<AppVersion>-x64.msi).
.PARAMETER AppVersion
    Display version string (e.g. "nightly" or "0.2.0").
.PARAMETER MsiVersion
    Strict numeric MSI version major.minor.build (e.g. "0.1.42").
.PARAMETER StageDir
    Path to the staged runtime directory containing falcon-desktop.exe.
.PARAMETER OutDir
    Output directory for the generated .msi file.
#>
[CmdletBinding()]
param(
    [string]$AppVersion = "nightly",
    [string]$MsiVersion = "0.1.0",
    [Parameter(Mandatory = $true)]
    [string]$StageDir,
    [Parameter(Mandatory = $true)]
    [string]$OutDir
)

$ErrorActionPreference = "Stop"

# Validate numeric MSI version (major.minor.build)
if ($MsiVersion -notmatch '^\d+\.\d+\.\d+(\.\d+)?$') {
    throw "Invalid MsiVersion '$MsiVersion': must be numeric major.minor.build (e.g. 0.1.123)"
}

$resolvedStage = (Resolve-Path $StageDir).Path
if (-not (Test-Path (Join-Path $resolvedStage "falcon-desktop.exe"))) {
    throw "StageDir missing falcon-desktop.exe: $resolvedStage"
}

New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
$resolvedOut = (Resolve-Path $OutDir).Path

# Ensure WiX v5 CLI is installed
$wixCmd = Get-Command wix -ErrorAction SilentlyContinue
if (-not $wixCmd) {
    $toolDir = Join-Path $env:USERPROFILE ".dotnet\tools"
    if (Test-Path (Join-Path $toolDir "wix.exe")) {
        $env:PATH = "$toolDir;$env:PATH"
        $wixCmd = Get-Command wix -ErrorAction SilentlyContinue
    }
}
if (-not $wixCmd) {
    Write-Host ">>> Installing WiX Toolset CLI (v5)..."
    dotnet tool install --global wix --version "5.*"
    $toolDir = Join-Path $env:USERPROFILE ".dotnet\tools"
    $env:PATH = "$toolDir;$env:PATH"
}

# Ensure required WiX extensions are installed (UI + Util for WixShellExec)
$installedExts = (wix extension list -g 2>$null) -join "`n"
if ($installedExts -notmatch 'WixToolset\.UI\.wixext') {
    Write-Host ">>> Installing WixToolset.UI.wixext..."
    wix extension add -g WixToolset.UI.wixext/5.0.2 | Out-Host
}
if ($installedExts -notmatch 'WixToolset\.Util\.wixext') {
    Write-Host ">>> Installing WixToolset.Util.wixext..."
    wix extension add -g WixToolset.Util.wixext/5.0.2 | Out-Host
}

$scriptDir = $PSScriptRoot
$wxsPath = Join-Path $scriptDir "falcon.wxs"
$wxlPath = Join-Path $scriptDir "zh-CN.wxl"
$msiName = "falcon-desktop-$AppVersion-x64.msi"
$msiOut = Join-Path $resolvedOut $msiName

Write-Host ">>> Building MSI: $msiOut (AppVersion=$AppVersion, MsiVersion=$MsiVersion)"
wix build $wxsPath `
    -arch x64 `
    -b $scriptDir `
    -ext WixToolset.UI.wixext `
    -ext WixToolset.Util.wixext `
    -culture zh-CN `
    -loc $wxlPath `
    -d "AppVersion=$AppVersion" `
    -d "MsiVersion=$MsiVersion" `
    -d "StageDir=$resolvedStage" `
    -o $msiOut

if ($LASTEXITCODE -ne 0) {
    throw "wix build failed with exit code $LASTEXITCODE"
}

# Post-build high-DPI & CJK typography pass on the MSI database:
# WixToolset.UI.wixext hardcodes Tahoma + 15-DLU banner labels that clip
# Chinese text on high-DPI displays; switch to Microsoft YaHei UI and give
# banner labels comfortable vertical room within the 44-DLU header.
Write-Host ">>> Applying CJK high-DPI typography adjustments to MSI UI tables..."
$wi = New-Object -ComObject WindowsInstaller.Installer
$db = $wi.OpenDatabase($msiOut, 1) # msiOpenDatabaseModeTransact = 1
$updates = @(
    'UPDATE `TextStyle` SET `FaceName` = ''Microsoft YaHei UI'', `Size` = 8 WHERE `TextStyle` = ''WixUI_Font_Normal''',
    'UPDATE `TextStyle` SET `FaceName` = ''Microsoft YaHei UI'', `Size` = 11, `StyleBits` = 1 WHERE `TextStyle` = ''WixUI_Font_Bigger''',
    'UPDATE `TextStyle` SET `FaceName` = ''Microsoft YaHei UI'', `Size` = 9, `StyleBits` = 1 WHERE `TextStyle` = ''WixUI_Font_Title''',
    'UPDATE `Control` SET `Y` = 5, `Width` = 290, `Height` = 17 WHERE `Control` = ''Title'' AND `Height` = 15 AND `Width` <= 290',
    'UPDATE `Control` SET `Y` = 21, `Height` = 21 WHERE `Control` = ''Description'' AND `Y` = 23 AND `Height` = 15'
)
foreach ($sql in $updates) {
    $view = $db.OpenView($sql)
    $view.Execute()
    $view.Close()
}
$db.Commit()
[void][System.Runtime.InteropServices.Marshal]::ReleaseComObject($db)
[void][System.Runtime.InteropServices.Marshal]::ReleaseComObject($wi)

Get-Item $msiOut | Select-Object Name, Length, FullName
