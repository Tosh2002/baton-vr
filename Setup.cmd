<# : Baton VR developer setup. Double-click this file.
@echo off
setlocal
set "XK_SELF=%~f0"
powershell -NoProfile -ExecutionPolicy Bypass -Command "iex ([IO.File]::ReadAllText($env:XK_SELF))"
echo.
pause
exit /b
#>

# -----------------------------------------------------------------------------
# Developer tool for Baton VR.
#
#   1  Build and install on this PC
#   2  Build the installer (for a release)
#   3  Uninstall
#
# Build (options 1 and 2):
#   1. Installs missing tools with winget: Visual Studio 2022 Build Tools (C++), CMake,
#      .NET 8 SDK, and for option 2 Inno Setup.
#   2. Downloads into deps\ (once): OpenVR SDK and SDL2. HidHide's official installer is
#      downloaded only when it is needed: for option 2, or for option 1 when HidHide
#      is not installed on this PC.
#   3. src\ is compiled in obj\cmake (CMake's work folder).
#   4. build\package is assembled, laid out exactly as installed:
#        the app is published straight into package\ui (with the engine, SDL2 and
#        openvr_api.dll), the driver DLL is copied to package\bin\win64.
# Option 1 then installs build\package on this PC: C:\Program Files\Baton VR,
#   HidHide if missing, SteamVR registration, Start menu, Settings > Apps.
# Option 2 compiles build\package into build\installer\Baton-VR-Setup-<ver>.exe.
#
# build\ holds only package\ and installer\. obj\ holds intermediate files.
# -----------------------------------------------------------------------------

$ErrorActionPreference = 'Stop'
$ProgressPreference    = 'SilentlyContinue'
[Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12

$AppVersion     = '1.0'
$OpenVrVersion  = '2.15.6'
$Sdl2Version    = '2.32.10'
$HidHideVersion = '1.5.230'

$Root       = Split-Path -Parent $env:XK_SELF
$Deps       = Join-Path $Root 'deps'
$Build      = Join-Path $Root 'build'
$Package    = Join-Path $Build 'package'
$OutDir     = Join-Path $Build 'installer'
$Obj        = Join-Path $Root 'obj'
$CMakeDir   = Join-Path $Obj 'cmake'
$InstallDir = Join-Path $env:ProgramFiles 'Baton VR'
$AppId      = '{E211FB79-237C-422B-9D79-74CEA69F538E}'   # must match installer.iss
$InnoKey    = "HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\${AppId}_is1"
$DevKey     = 'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\BatonVR'
$Shortcut   = Join-Path $env:ProgramData 'Microsoft\Windows\Start Menu\Programs\Baton VR.lnk'

function Step($text) { Write-Host ''; Write-Host "== $text" -ForegroundColor Cyan }
function Fail($text) { Write-Host ''; Write-Host "Setup stopped: $text" -ForegroundColor Red; exit 1 }
function Ask($text)  { (Read-Host "$text [Y/n]") -notmatch '^(n|no)$' }

if (-not (Test-Path (Join-Path $Root 'CMakeLists.txt'))) { Fail 'keep Setup.cmd in the source folder, next to CMakeLists.txt.' }

# -- Helpers ------------------------------------------------------------------
function Refresh-Path {
    $env:Path = [Environment]::GetEnvironmentVariable('Path', 'Machine') + ';' +
                [Environment]::GetEnvironmentVariable('Path', 'User')
}

function Winget-Install($id, $extra) {
    if (-not (Get-Command winget -ErrorAction SilentlyContinue)) {
        Fail "winget is missing. Install 'App Installer' from the Microsoft Store, then run setup again."
    }
    Write-Host "Installing $id ..."
    $wingetArgs = @('install', '--id', $id, '-e', '--accept-package-agreements', '--accept-source-agreements', '--silent') + $extra
    & winget @wingetArgs
    Refresh-Path
}

function Find-VsWithCpp {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (-not (Test-Path $vswhere)) { return $null }
    $path = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    if ($path) { return $path } else { return $null }
}

function Find-Iscc {
    foreach ($base in ${env:ProgramFiles(x86)}, $env:ProgramFiles, (Join-Path $env:LOCALAPPDATA 'Programs')) {
        if (-not $base) { continue }
        $hit = Get-ChildItem -Path $base -Filter 'Inno Setup*' -Directory -ErrorAction SilentlyContinue |
               Sort-Object Name -Descending |
               ForEach-Object { Join-Path $_.FullName 'ISCC.exe' } |
               Where-Object { Test-Path $_ } | Select-Object -First 1
        if ($hit) { return $hit }
    }
    return $null
}

function Download-Zip($url, $dest) {
    if (Test-Path $dest) { return }
    Write-Host "Downloading $url"
    New-Item -ItemType Directory -Force $Deps | Out-Null
    $zip = Join-Path $Deps 'download.zip'
    Invoke-WebRequest -Uri $url -OutFile $zip -UseBasicParsing
    Expand-Archive -Path $zip -DestinationPath $Deps -Force
    Remove-Item $zip
    if (-not (Test-Path $dest)) { Fail "unexpected archive layout in $url." }
}

function Download-File($url, $dest) {
    if (Test-Path $dest) { return }
    Write-Host "Downloading $url"
    New-Item -ItemType Directory -Force $Deps | Out-Null
    Invoke-WebRequest -Uri $url -OutFile $dest -UseBasicParsing
}

# Runs a script block's text as administrator (one approval prompt) and waits.
function Run-Elevated($script) {
    $encoded = [Convert]::ToBase64String([Text.Encoding]::Unicode.GetBytes($script))
    $p = Start-Process powershell -Verb RunAs -Wait -PassThru -WindowStyle Hidden `
                       -ArgumentList "-NoProfile -ExecutionPolicy Bypass -EncodedCommand $encoded"
    return $p.ExitCode
}

function Close-SteamVR {
    $names = 'vrserver', 'vrmonitor', 'vrcompositor', 'vrdashboard', 'vrstartup', 'vrwebhelper', 'BatonVR'
    $running = @(Get-Process -Name $names -ErrorAction SilentlyContinue)
    if (-not $running.Count) { return }
    if (-not (Ask 'SteamVR or Baton VR is running. Close it now?')) { Fail 'close SteamVR and run setup again.' }
    $running | Stop-Process -Force -ErrorAction SilentlyContinue
    Start-Sleep -Seconds 2
}

function SteamVR-Helper($action, $script) {
    # Runs as you (not as administrator): SteamVR's driver list belongs to your account.
    & powershell -NoProfile -ExecutionPolicy Bypass -File $script $action -AppDir $InstallDir
    return $LASTEXITCODE
}

function Uninstall-Dev {
    # Removes an install made by option 1.
    if (-not (Test-Path $DevKey)) { return }
    $helper = Join-Path $InstallDir 'tools\steamvr.ps1'
    if (Test-Path $helper) { SteamVR-Helper 'unregister' $helper | Out-Null }
    $code = Run-Elevated @"
Remove-Item -LiteralPath '$InstallDir' -Recurse -Force -ErrorAction SilentlyContinue
Remove-Item -LiteralPath '$Shortcut' -Force -ErrorAction SilentlyContinue
Remove-Item -LiteralPath '$DevKey' -Recurse -Force -ErrorAction SilentlyContinue
"@
    if (Test-Path $DevKey) { Fail 'the uninstall was not approved or did not finish.' }
    Write-Host 'Removed the Baton VR installed by Setup.cmd.'
}

function Uninstall-Installer {
    # Removes an install made by the installer (Setup.exe).
    $u = Get-ItemProperty $InnoKey -ErrorAction SilentlyContinue
    if (-not ($u -and $u.UninstallString)) { return }
    Start-Process -FilePath ($u.UninstallString -replace '"', '') -ArgumentList '/SILENT' -Wait
    Write-Host 'Removed the Baton VR installed by the installer.'
}

# -- Menu ---------------------------------------------------------------------
Write-Host ''
Write-Host 'Baton VR developer setup' -ForegroundColor White
Write-Host '  1  Build and install on this PC'
Write-Host '  2  Build the installer'
Write-Host '  3  Uninstall'
$choice = Read-Host 'Choose 1, 2 or 3'

if ($choice -eq '3') {
    Close-SteamVR
    Step 'Uninstalling'
    if (-not (Test-Path $InnoKey) -and -not (Test-Path $DevKey)) { Write-Host 'Baton VR is not installed.'; exit 0 }
    Uninstall-Installer
    Uninstall-Dev
    if ((Read-Host 'Also delete your settings and saved poses? [y/N]') -match '^(y|yes)$') {
        Remove-Item 'HKCU:\Software\BatonVR' -Recurse -Force -ErrorAction SilentlyContinue
        Remove-Item (Join-Path $env:LOCALAPPDATA 'BatonVR') -Recurse -Force -ErrorAction SilentlyContinue
        Write-Host 'Settings deleted.' -ForegroundColor Green
    } else {
        Write-Host 'Your settings and saved poses are kept.' -ForegroundColor Green
    }
    exit 0
}
if ($choice -ne '1' -and $choice -ne '2') { Fail 'nothing chosen.' }

# -- 1. Tools -----------------------------------------------------------------
Step 'Checking build tools'
if (-not (Find-VsWithCpp)) {
    Write-Host 'Visual Studio C++ build tools are missing. This download is a few GB and takes a while.'
    Winget-Install 'Microsoft.VisualStudio.2022.BuildTools' @('--override', '--wait --passive --norestart --add Microsoft.VisualStudio.Workload.VCTools --includeRecommended')
    if (-not (Find-VsWithCpp)) { Fail 'the C++ build tools did not install. Restart Windows and run setup again.' }
}
Write-Host 'C++ build tools: OK'

if (-not (Get-Command cmake -ErrorAction SilentlyContinue)) {
    $env:Path += ';' + (Join-Path $env:ProgramFiles 'CMake\bin')
    if (-not (Get-Command cmake -ErrorAction SilentlyContinue)) {
        Winget-Install 'Kitware.CMake' @()
        $env:Path += ';' + (Join-Path $env:ProgramFiles 'CMake\bin')
    }
    if (-not (Get-Command cmake -ErrorAction SilentlyContinue)) { Fail 'CMake did not install.' }
}
Write-Host 'CMake: OK'

$hasDotnet8 = $false
if (Get-Command dotnet -ErrorAction SilentlyContinue) { $hasDotnet8 = [bool]((& dotnet --list-sdks) -match '^8\.') }
if (-not $hasDotnet8) {
    Winget-Install 'Microsoft.DotNet.SDK.8' @()
    $env:Path += ';' + (Join-Path $env:ProgramFiles 'dotnet')
    if (-not ((& dotnet --list-sdks) -match '^8\.')) { Fail '.NET 8 SDK did not install.' }
}
Write-Host '.NET 8 SDK: OK'

if ($choice -eq '2') {
    $Iscc = Find-Iscc
    if (-not $Iscc) {
        Winget-Install 'JRSoftware.InnoSetup' @()
        $Iscc = Find-Iscc
        if (-not $Iscc) { Fail 'Inno Setup did not install.' }
    }
    Write-Host 'Inno Setup: OK'
}

# -- 2. Downloads -------------------------------------------------------------
Step 'Getting the OpenVR SDK and SDL2'
$OpenVr  = Join-Path $Deps "openvr-$OpenVrVersion"
$Sdl2    = Join-Path $Deps "SDL2-$Sdl2Version"
$HidHide = Join-Path $Deps "HidHide_${HidHideVersion}_x64.exe"
$HidHideUrl = "https://github.com/nefarius/HidHide/releases/download/v$HidHideVersion.0/HidHide_${HidHideVersion}_x64.exe"
Download-Zip  "https://github.com/ValveSoftware/openvr/archive/refs/tags/v$OpenVrVersion.zip" $OpenVr
Download-Zip  "https://github.com/libsdl-org/SDL/releases/download/release-$Sdl2Version/SDL2-devel-$Sdl2Version-VC.zip" $Sdl2
Write-Host "OpenVR SDK: $OpenVr"
Write-Host "SDL2:       $Sdl2"

# -- 3. Compile src\ ----------------------------------------------------------
Step 'Compiling the driver and the input engine'
& cmake -S $Root -B $CMakeDir -A x64 "-DOPENVR_SDK_PATH=$OpenVr" "-DSDL2_PATH=$Sdl2"
if ($LASTEXITCODE) { Fail 'CMake configuration failed (see above).' }
& cmake --build $CMakeDir --config Release
if ($LASTEXITCODE) { Fail 'the C++ build failed (see above).' }
$Dll = Join-Path $CMakeDir 'Release\driver_baton_vr.dll'
if (-not (Test-Path $Dll)) { Fail "$Dll was not built." }

# -- 4. build\package ---------------------------------------------------------
Step 'Building build\package'
# Earlier versions left other things in build\, ui\bin and ui\obj: clear them.
Get-ChildItem $Build -Force -ErrorAction SilentlyContinue |
    Where-Object { $_.Name -notin 'package', 'installer' } | Remove-Item -Recurse -Force -ErrorAction SilentlyContinue
foreach ($d in 'ui\bin', 'ui\obj') {
    $p = Join-Path $Root $d
    if (Test-Path $p) { Remove-Item $p -Recurse -Force -ErrorAction SilentlyContinue }
}
if (Test-Path $Package) { Remove-Item $Package -Recurse -Force }

# The app, published straight into package\ui. The project file adds the input engine
# and SDL2.dll from obj\cmake\Release.
& dotnet publish (Join-Path $Root 'ui\BatonVR.csproj') -c Release -r win-x64 --self-contained true `
    -o (Join-Path $Package 'ui') --artifacts-path (Join-Path $Obj 'dotnet')
if ($LASTEXITCODE) { Fail 'the app build failed (see above).' }
Copy-Item (Join-Path $OpenVr 'bin\win64\openvr_api.dll') (Join-Path $Package 'ui')

New-Item -ItemType Directory -Force (Join-Path $Package 'bin\win64'), (Join-Path $Package 'tools') | Out-Null
Copy-Item $Dll (Join-Path $Package 'bin\win64')
Copy-Item (Join-Path $Root 'resources') (Join-Path $Package 'resources') -Recurse
foreach ($f in 'driver.vrdrivermanifest', 'app.vrmanifest', 'icon.ico', 'baton.png', 'LICENSE', 'THIRD_PARTY_NOTICES.txt') {
    Copy-Item (Join-Path $Root $f) $Package
}
Copy-Item (Join-Path $Root 'installer\steamvr.ps1') (Join-Path $Package 'tools')

foreach ($f in 'ui\BatonVR.exe', 'ui\BatonVRInput.dll', 'ui\SDL2.dll', 'ui\openvr_api.dll', 'bin\win64\driver_baton_vr.dll') {
    if (-not (Test-Path (Join-Path $Package $f))) { Fail "build\package\$f is missing." }
}
Write-Host "Package: $Package" -ForegroundColor Green

# -- Option 2: the installer --------------------------------------------------
if ($choice -eq '2') {
    Step 'Compiling the installer'
    Download-File $HidHideUrl $HidHide     # bundled inside the installer
    if (Test-Path $OutDir) { Remove-Item $OutDir -Recurse -Force }
    & $Iscc /Q "/DAppVersion=$AppVersion" "/DPackageDir=$Package" "/DHidHideExe=$HidHide" "/DOutputDir=$OutDir" (Join-Path $Root 'installer\installer.iss')
    if ($LASTEXITCODE) { Fail 'the installer did not compile (see above).' }
    $Setup = Join-Path $OutDir "Baton-VR-Setup-$AppVersion.exe"
    if (-not (Test-Path $Setup)) { Fail "$Setup was not created." }
    Write-Host "Installer: $Setup" -ForegroundColor Green
    Write-Host 'Upload this file to GitHub Releases.'
    exit 0
}

# -- Option 1: install build\package on this PC -------------------------------
Step 'Installing'
Close-SteamVR
Uninstall-Installer          # an installer-made install is replaced by this one

# HidHide is required, as with the installer.
if (-not (Get-Service -Name HidHide -ErrorAction SilentlyContinue)) {
    Write-Host 'Installing HidHide by Nefarius (required: it hides the controller from games while it drives VR)...'
    Download-File $HidHideUrl $HidHide
    $p = Start-Process -FilePath $HidHide -ArgumentList '/exenoui /qn /norestart' -Verb RunAs -Wait -PassThru
    if (-not (Get-Service -Name HidHide -ErrorAction SilentlyContinue)) {
        Fail "HidHide did not install (exit code $($p.ExitCode)). Nothing else was changed."
    }
    $hidHideNew = $true
}

# As administrator, in one approval: files, old copies in SteamVR\drivers, Start menu,
# Settings > Apps.
$exe = Join-Path $InstallDir 'ui\BatonVR.exe'
$code = Run-Elevated @"
`$ErrorActionPreference = 'Stop'
try {
    foreach (`$d in 'bin', 'ui', 'resources', 'tools', 'Uninstall.cmd') {
        `$p = Join-Path '$InstallDir' `$d
        if (Test-Path `$p) { Remove-Item `$p -Recurse -Force }
    }
    New-Item -ItemType Directory -Force '$InstallDir' | Out-Null
    Copy-Item -Path '$Package\*' -Destination '$InstallDir' -Recurse -Force
    & powershell -NoProfile -ExecutionPolicy Bypass -File '$InstallDir\tools\steamvr.ps1' clean -AppDir '$InstallDir'
    `$lnk = (New-Object -ComObject WScript.Shell).CreateShortcut('$Shortcut')
    `$lnk.TargetPath = '$exe'; `$lnk.WorkingDirectory = '$InstallDir\ui'; `$lnk.IconLocation = '$exe'; `$lnk.Save()
    New-Item '$DevKey' -Force | Out-Null
    Set-ItemProperty '$DevKey' -Name DisplayName -Value 'Baton VR (developer build)'
    Set-ItemProperty '$DevKey' -Name DisplayVersion -Value '$AppVersion'
    Set-ItemProperty '$DevKey' -Name Publisher -Value 'Baton'
    Set-ItemProperty '$DevKey' -Name DisplayIcon -Value '$exe'
    Set-ItemProperty '$DevKey' -Name InstallLocation -Value '$InstallDir'
    Set-ItemProperty '$DevKey' -Name UninstallString -Value 'cmd.exe /c "$($env:XK_SELF)"'
    Set-ItemProperty '$DevKey' -Name NoModify -Value 1 -Type DWord
    Set-ItemProperty '$DevKey' -Name NoRepair -Value 1 -Type DWord
    exit 0
} catch { exit 1 }
"@
if ($code -ne 0 -or -not (Test-Path $exe)) { Fail 'copying to Program Files was not approved or failed.' }

# As you: register with SteamVR.
$reg = SteamVR-Helper 'register' (Join-Path $InstallDir 'tools\steamvr.ps1')
if ($reg -eq 2) { Fail 'SteamVR was not found, or has never been started on this account. Start SteamVR once, close it, and run setup again.' }
if ($reg -ne 0) { Fail "registering with SteamVR failed (code $reg)." }

Write-Host ''
Write-Host "Baton VR is installed in $InstallDir" -ForegroundColor Green
if ($hidHideNew) { Write-Host 'Restart Windows before using it: HidHide was just installed.' -ForegroundColor Yellow }
elseif (Ask 'Start SteamVR now?') { Start-Process 'steam://rungameid/250820' }
