# Installs (or removes) em2coop on Windows, the way PlayForward does: checks
# the game is the supported build, keeps the game's binkw32.dll as
# binkw32_real.dll, copies the proxy and em2coop.ini in, and patches
# InputMappings.xml and packfiles\UIhud.pak, checking each one's SHA-256
# before and after. The stock copies are kept in em2coop_originals\.
#
#   .\install.ps1 [-GameDir <folder>]              install / update
#   .\install.ps1 -Uninstall [-GameDir <folder>]   put every game file back
#
# Or double-click install.cmd / uninstall.cmd. Without -GameDir it
# looks for "Disney Epic Mickey 2" in your Steam libraries. Run it from the
# extracted ZIP, not from inside the game folder.
param(
    [string] $GameDir,
    [switch] $Uninstall
)
$ErrorActionPreference = 'Stop'

$here = $PSScriptRoot
$backupDir = 'em2coop_originals'
$manifestPath = Join-Path $here 'playforward-mod.json'
if (-not (Test-Path -LiteralPath $manifestPath)) { throw 'playforward-mod.json is missing next to this script' }
$manifest = Get-Content -LiteralPath $manifestPath -Raw | ConvertFrom-Json

function Find-Game {
    $roots = @()
    foreach ($key in 'HKCU:\Software\Valve\Steam', 'HKLM:\SOFTWARE\WOW6432Node\Valve\Steam') {
        $p = Get-ItemProperty -Path $key -ErrorAction SilentlyContinue
        if ($p.SteamPath) { $roots += $p.SteamPath }
        if ($p.InstallPath) { $roots += $p.InstallPath }
    }
    $libs = @()
    foreach ($root in $roots) {
        $libs += $root
        $vdf = Join-Path $root 'steamapps\libraryfolders.vdf'
        if (Test-Path -LiteralPath $vdf) {
            foreach ($m in [regex]::Matches((Get-Content -LiteralPath $vdf -Raw), '"path"\s+"([^"]+)"')) {
                $libs += $m.Groups[1].Value -replace '\\\\', '\'
            }
        }
    }
    foreach ($lib in $libs) {
        $dir = Join-Path $lib 'steamapps\common\Disney Epic Mickey 2'
        if (Test-Path -LiteralPath (Join-Path $dir 'DEM2.exe')) { return $dir }
    }
    return $null
}

function Sha([string] $path) {
    if (-not (Test-Path -LiteralPath $path -PathType Leaf)) { return 'none' }
    (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash.ToLowerInvariant()
}

if (-not $GameDir) {
    $GameDir = Find-Game
    if (-not $GameDir) { throw 'Could not find the game. Pass its folder: .\install.ps1 -GameDir "C:\...\Disney Epic Mickey 2"' }
}
$game = (Resolve-Path -LiteralPath $GameDir).Path
if (-not (Test-Path -LiteralPath (Join-Path $game 'DEM2.exe'))) { throw "$game has no DEM2.exe" }
if ($game.TrimEnd('\') -eq $here.TrimEnd('\')) { throw 'Extract the ZIP to its own folder, not into the game folder.' }
"game folder: $game"

$keptAs = @{}
foreach ($k in @($manifest.keep_originals)) { if ($k) { $keptAs[$k.file] = $k.as } }

function Original-Of([string] $file) {
    if ($keptAs.ContainsKey($file) -and (Test-Path -LiteralPath (Join-Path $game $keptAs[$file]))) {
        return Join-Path $game $keptAs[$file]
    }
    Join-Path $game $file
}

function Saved-Path($patch) { Join-Path (Join-Path $game $backupDir) (Split-Path $patch.file -Leaf) }

if ($Uninstall) {
    foreach ($p in @($manifest.patch_files)) {
        $target = Join-Path $game $p.file
        $saved = Saved-Path $p
        if ((Sha $target) -eq $p.from_sha256) { "  $($p.file): already the game's own" }
        elseif ((Sha $saved) -eq $p.from_sha256) { Copy-Item -LiteralPath $saved -Destination $target -Force; "  $($p.file): restored" }
        else { Write-Warning "$($p.file): no stock copy to restore; use Steam's 'Verify integrity of game files'" }
    }
    foreach ($file in $keptAs.Keys) {
        $kept = Join-Path $game $keptAs[$file]
        if (Test-Path -LiteralPath $kept) { Move-Item -LiteralPath $kept -Destination (Join-Path $game $file) -Force; "  ${file}: restored" }
    }
    Remove-Item -LiteralPath (Join-Path $game 'em2coop.ini') -ErrorAction SilentlyContinue
    Remove-Item -LiteralPath (Join-Path $game $backupDir) -Recurse -ErrorAction SilentlyContinue
    'em2coop removed.'
    return
}

# Check everything before writing anything.
$problems = @()
foreach ($r in @($manifest.requires)) {
    $have = Sha (Original-Of $r.file)
    if ($have -ne $r.sha256) { $problems += "$($r.file) is not the supported Steam build ($have)" }
}
foreach ($p in @($manifest.patch_files)) {
    $cur = Sha (Join-Path $game $p.file)
    if ($cur -ne $p.from_sha256 -and $cur -ne $p.to_sha256 -and (Sha (Saved-Path $p)) -ne $p.from_sha256) {
        $problems += "$($p.file) has been changed by something else; verify the game files in Steam first"
    }
    if (-not (Test-Path -LiteralPath (Join-Path $here $p.delta))) { $problems += "$($p.delta) is missing" }
}
if ($problems) { $problems | ForEach-Object { Write-Warning $_ }; throw 'Nothing was changed.' }

foreach ($file in $keptAs.Keys) {
    $kept = Join-Path $game $keptAs[$file]
    if (-not (Test-Path -LiteralPath $kept)) {
        Copy-Item -LiteralPath (Join-Path $game $file) -Destination $kept
        "  kept the game's $file as $($keptAs[$file])"
    }
}
Copy-Item -LiteralPath (Join-Path $here 'binkw32.dll') -Destination (Join-Path $game 'binkw32.dll') -Force
'  binkw32.dll: em2coop proxy installed'
$ini = Join-Path $game 'em2coop.ini'
if (Test-Path -LiteralPath $ini) { '  em2coop.ini: kept your settings' }
else { Copy-Item -LiteralPath (Join-Path $here 'em2coop.ini') -Destination $ini; '  em2coop.ini: defaults installed' }

New-Item -ItemType Directory -Path (Join-Path $game $backupDir) -Force | Out-Null
$applier = Join-Path $here 'tools\apply_vcdiff.ps1'
foreach ($p in @($manifest.patch_files)) {
    $target = Join-Path $game $p.file
    $saved = Saved-Path $p
    if ((Sha $saved) -ne $p.from_sha256) {
        if ((Sha $target) -ne $p.from_sha256) {
            # Patched by an earlier install that kept no stock copy.
            "  $($p.file): already patched"
            continue
        }
        Copy-Item -LiteralPath $target -Destination $saved -Force
    }
    $tmp = "$target.em2coop-tmp"
    & $applier -Source $saved -Delta (Join-Path $here $p.delta) -Output $tmp | Out-Null
    if ((Sha $tmp) -ne $p.to_sha256) {
        Remove-Item -LiteralPath $tmp -ErrorAction SilentlyContinue
        throw "$($p.file): patched file has the wrong SHA-256"
    }
    Move-Item -LiteralPath $tmp -Destination $target -Force
    "  $($p.file): patched"
}
'em2coop installed. Player 2: press Start on the second controller once Oswald is in the level.'
