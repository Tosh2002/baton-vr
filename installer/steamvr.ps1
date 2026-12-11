# Baton VR: SteamVR registration helper, run by the installer and uninstaller.
#
#   steamvr.ps1 register   -AppDir <folder>   as the logged-in user: register the driver
#   steamvr.ps1 unregister -AppDir <folder>   remove that registration
#   steamvr.ps1 clean      -AppDir <folder>   as administrator: move old copies of this
#                                             driver out of SteamVR\drivers and remove the
#                                             obsolete OpenXR look layer
#
# SteamVR keeps its list of external drivers per Windows user, in
# %LOCALAPPDATA%\openvr\openvrpaths.vrpath, so register / unregister must run as the
# user who uses SteamVR. Exit codes: 0 done, 2 SteamVR not found, 1 other error.
param(
    [Parameter(Mandatory = $true, Position = 0)][ValidateSet('register', 'unregister', 'clean')][string]$Action,
    [Parameter(Mandatory = $true)][string]$AppDir
)
$ErrorActionPreference = 'Stop'
$AppDir = $AppDir.TrimEnd('\')
$VrPaths = Join-Path $env:LOCALAPPDATA 'openvr\openvrpaths.vrpath'

function Find-SteamVR {
    if (Test-Path $VrPaths) {
        try {
            foreach ($r in (Get-Content $VrPaths -Raw | ConvertFrom-Json).runtime) {
                if (Test-Path (Join-Path $r 'bin\win64\vrserver.exe')) { return $r }
            }
        } catch { }
    }
    $steam = (Get-ItemProperty 'HKCU:\Software\Valve\Steam' -ErrorAction SilentlyContinue).SteamPath
    if (-not $steam) { $steam = (Get-ItemProperty 'HKLM:\SOFTWARE\WOW6432Node\Valve\Steam' -ErrorAction SilentlyContinue).InstallPath }
    if ($steam) {
        $libs = @($steam -replace '/', '\')
        $vdf = Join-Path $libs[0] 'steamapps\libraryfolders.vdf'
        if (Test-Path $vdf) {
            foreach ($m in [regex]::Matches((Get-Content $vdf -Raw), '"path"\s+"([^"]+)"')) {
                $libs += ($m.Groups[1].Value -replace '\\\\', '\')
            }
        }
        foreach ($l in $libs) {
            $c = Join-Path $l 'steamapps\common\SteamVR'
            if (Test-Path (Join-Path $c 'bin\win64\vrserver.exe')) { return $c }
        }
    }
    return $null
}

# Other registrations of this driver (older installs, other folders) in openvrpaths.vrpath.
function Edit-ExternalDrivers([bool]$keepOurs) {
    if (-not (Test-Path $VrPaths)) { return }
    $j = Get-Content $VrPaths -Raw | ConvertFrom-Json
    $before = @($j.external_drivers | Where-Object { $_ })
    $after = @($before | Where-Object {
        $p = $_.TrimEnd('\')
        $ours = $p -ieq $AppDir
        if ($ours) { $keepOurs } else { -not ($p -match '(?i)xbox.?(to.?)?knuckles|baton.?vr') }
    })
    if ($keepOurs -and -not ($after | Where-Object { $_.TrimEnd('\') -ieq $AppDir })) { $after += $AppDir }
    if ($after.Count -ne $before.Count -or ($after -join '|') -ne ($before -join '|')) {
        if ($j.PSObject.Properties.Name -contains 'external_drivers') { $j.external_drivers = $after }
        else { $j | Add-Member -NotePropertyName external_drivers -NotePropertyValue $after }
        $j | ConvertTo-Json -Depth 10 | Set-Content $VrPaths -Encoding UTF8
    }
}

try {
    switch ($Action) {
        'register' {
            $vr = Find-SteamVR
            if (-not $vr -or -not (Test-Path $VrPaths)) { exit 2 }
            # Settings and saved poses from Xbox to Knuckles (this app's name before Baton VR).
            if ((Test-Path 'HKCU:\Software\XboxKnuckles') -and -not (Test-Path 'HKCU:\Software\BatonVR')) {
                Copy-Item 'HKCU:\Software\XboxKnuckles' 'HKCU:\Software\BatonVR' -Recurse
            }
            & (Join-Path $vr 'bin\win64\vrpathreg.exe') adddriver $AppDir | Out-Null
            Edit-ExternalDrivers $true        # checks the result, removes old registrations
            exit 0
        }
        'unregister' {
            $vr = Find-SteamVR
            if ($vr) { & (Join-Path $vr 'bin\win64\vrpathreg.exe') removedriver $AppDir | Out-Null }
            Edit-ExternalDrivers $false
            exit 0
        }
        'clean' {
            # Obsolete OpenXR look layer from older versions.
            foreach ($key in 'HKLM:\SOFTWARE\Khronos\OpenXR\1\ApiLayers\Implicit',
                             'HKCU:\SOFTWARE\Khronos\OpenXR\1\ApiLayers\Implicit') {
                $item = Get-Item $key -ErrorAction SilentlyContinue
                if (-not $item) { continue }
                foreach ($name in $item.GetValueNames()) {
                    if ($name -match '(?i)xbox.?knuckles') { Remove-ItemProperty -Path $key -Name $name }
                }
            }
            # Copies of this driver inside SteamVR\drivers would load next to the installed
            # one. Links are removed; real folders are moved to "baton_vr backups" next
            # to the SteamVR folder, never deleted.
            $vr = Find-SteamVR
            if (-not $vr) { exit 0 }
            $backups = Join-Path (Split-Path $vr -Parent) 'baton_vr backups'
            foreach ($d in Get-ChildItem (Join-Path $vr 'drivers') -Directory -Force -ErrorAction SilentlyContinue) {
                $isCopy = ($d.Name -match '(?i)^(xbox.?(to.?)?knuckles|baton.?vr)') -or
                          (Test-Path (Join-Path $d.FullName 'bin\win64\driver_baton_vr.dll')) -or
                          (Test-Path (Join-Path $d.FullName 'bin\win64\driver_xbox_knuckles.dll'))
                if (-not $isCopy) { continue }
                if ($d.Attributes -band [IO.FileAttributes]::ReparsePoint) {
                    [IO.Directory]::Delete($d.FullName, $false)
                } else {
                    New-Item -ItemType Directory -Force $backups | Out-Null
                    [IO.Directory]::Move($d.FullName, (Join-Path $backups ($d.Name + ' ' + (Get-Date -Format 'yyyyMMdd-HHmmss'))))
                }
            }
            exit 0
        }
    }
} catch {
    Write-Error $_
    exit 1
}
