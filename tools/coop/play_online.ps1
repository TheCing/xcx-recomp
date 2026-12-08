# Online co-op for a player who installed with XCX-Setup and unpacked this branch from GitHub's Download ZIP: nothing
# to type but the host's address and the password. "Play Co-op Online.cmd" in the folder's top level starts it.
#
# 1. Finds the game folder (the one XCX-Setup last installed, %APPDATA%\XCX Recomp\setup.json "dest") and the
#    XCX-Setup folder (searched in the usual places), and asks with a folder window for whichever it cannot find.
# 2. Builds the co-op game from that install (tools/dev_build.py --setup --game --coop, as docs/coop.md describes).
#    The build goes into build\dev of this folder; the game folder and its saves are not changed. After the first
#    time the build only checks that nothing changed.
# 3. Asks whether this computer hosts or joins, and for the host's address, and starts tools/coop/play_coop.ps1,
#    which asks for the password. The answers but the password are kept in %APPDATA%\XCX Recomp\coop-online.json.
$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$data = Join-Path $env:APPDATA 'XCX Recomp'
$remember = Join-Path $data 'coop-online.json'
Add-Type -AssemblyName System.Windows.Forms

function Fail($text) { Write-Host ''; Write-Host $text -ForegroundColor Red; exit 1 }

function Test-Game($dir) { $dir -and (Test-Path -LiteralPath (Join-Path $dir 'exefs\main')) }
function Test-Setup($dir) { $dir -and (Test-Path -LiteralPath (Join-Path $dir 'python\python.exe')) -and (Test-Path -LiteralPath (Join-Path $dir 'XCX-Setup.exe')) }

function Pick-Folder($what) {
    $dialog = New-Object System.Windows.Forms.FolderBrowserDialog
    $dialog.Description = $what
    $dialog.ShowNewFolderButton = $false
    if ($dialog.ShowDialog() -ne [System.Windows.Forms.DialogResult]::OK) { Fail 'No folder chosen; nothing was started.' }
    $dialog.SelectedPath
}

$saved = @{}
if (Test-Path -LiteralPath $remember) {
    try { (Get-Content -LiteralPath $remember -Raw | ConvertFrom-Json).PSObject.Properties | ForEach-Object { $saved[$_.Name] = $_.Value } } catch {}
}

# The game folder: the one remembered, else the one XCX-Setup installed last, else ask.
$game = $saved['game']
if (-not (Test-Game $game)) {
    $game = $null
    $recent = Join-Path $data 'setup.json'
    if (Test-Path -LiteralPath $recent) { try { $game = (Get-Content -LiteralPath $recent -Raw | ConvertFrom-Json).dest } catch {} }
}
while (-not (Test-Game $game)) {
    if ($game) { Write-Host "$game is not a game folder XCX-Setup made (it has no exefs\main)." -ForegroundColor Yellow }
    $game = Pick-Folder 'Choose your XCX Recomp game folder (the one XCX-Setup installed the game into)'
}

# The XCX-Setup folder: remembered, else looked for beside the game and in Downloads, Desktop and Documents.
$setup = $saved['setup']
if (-not (Test-Setup $setup)) {
    $setup = $null
    $places = @((Split-Path -Parent $game), (Join-Path $HOME 'Downloads'), (Join-Path $HOME 'Desktop'), (Join-Path $HOME 'Documents')) |
        Where-Object { $_ -and (Test-Path -LiteralPath $_) }
    foreach ($place in $places) {
        $found = Get-ChildItem -LiteralPath $place -Filter 'XCX-Setup.exe' -File -Recurse -Depth 3 -ErrorAction SilentlyContinue |
            Where-Object { Test-Setup $_.DirectoryName } | Sort-Object LastWriteTime -Descending | Select-Object -First 1
        if ($found) { $setup = $found.DirectoryName; break }
    }
}
while (-not (Test-Setup $setup)) {
    if ($setup) { Write-Host "$setup is not an unpacked XCX-Setup folder (it needs XCX-Setup.exe and python\python.exe)." -ForegroundColor Yellow }
    $setup = Pick-Folder 'Choose the XCX-Setup folder you installed the game with (the one with XCX-Setup.exe)'
}

Write-Host "Game folder:     $game"
Write-Host "XCX-Setup:       $setup"
Write-Host ''
Write-Host 'Building the co-op game. The first time this takes a while; afterwards it only checks for changes.'
Write-Host ''
$python = Join-Path $setup 'python\python.exe'
Push-Location $repo
try { & $python 'tools\dev_build.py' '--setup' $setup '--game' $game '--coop' } finally { Pop-Location }
if ($LASTEXITCODE -ne 0) {
    Fail "The co-op build failed. Send the newest files of the logs folder under $(Join-Path $repo 'build\dev') to whoever gave you this."
}

# Host or join, and the host's address.
Write-Host ''
$roleDefault = if ($saved['role']) { $saved['role'] } else { 'guest' }
$answer = Read-Host "Join a friend's game (J) or host (H)? [$(if ($roleDefault -eq 'host') {'H'} else {'J'})]"
$role = switch -Regex ($answer) { '^[hH]' { 'host' } '^[jJ]' { 'guest' } default { $roleDefault } }
$peer = $saved['peer']
if ($role -eq 'guest') {
    $prompt = if ($peer) { "Host's address (their Tailscale IP, 100.x.x.x) [$peer]" } else { "Host's address (their Tailscale IP, 100.x.x.x)" }
    $typed = "$(Read-Host $prompt)".Trim()
    if ($typed) { $peer = $typed }
    if (-not $peer) { Fail 'No host address given; nothing was started.' }
}

New-Item -ItemType Directory -Force -Path $data | Out-Null
[ordered]@{ game = $game; setup = $setup; role = $role; peer = $peer } | ConvertTo-Json | Set-Content -LiteralPath $remember -Encoding UTF8

$launch = @{ Game = $game; Online = $role }
if ($role -eq 'guest') { $launch['Peer'] = $peer }
& (Join-Path $PSScriptRoot 'play_coop.ps1') @launch
