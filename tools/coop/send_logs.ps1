# Packs the co-op logs of this computer into one zip on the Desktop and shows it in Explorer, ready to drag into a
# chat. "Send Co-op Logs.cmd" in the folder's top level starts it.
#
# The logs are in "<game folder>-coop-dev\logs" (tools/coop/play_coop.ps1, -CoopDir). The game folder is the one
# tools/coop/play_online.ps1 remembered (%APPDATA%\XCX Recomp\coop-online.json), else the one XCX-Setup installed last
# (setup.json "dest"), else asked for. The zip holds the game logs of the two newest starts (the one that went wrong
# and the one before, in case the game was started again), their launcher output, and crash.txt when there is one.
# Logs hold file paths and the game's own messages, never the co-op password or key.
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Windows.Forms
$data = Join-Path $env:APPDATA 'XCX Recomp'

function Fail($text) { Write-Host ''; Write-Host $text -ForegroundColor Red; exit 1 }
function Read-Json($file) { if (Test-Path -LiteralPath $file) { try { return Get-Content -LiteralPath $file -Raw | ConvertFrom-Json } catch {} } }

$game = (Read-Json (Join-Path $data 'coop-online.json')).game
if (-not $game) { $game = (Read-Json (Join-Path $data 'setup.json')).dest }
$logs = if ($game) { Join-Path "$game-coop-dev" 'logs' }
if (-not $logs -or -not (Test-Path -LiteralPath $logs)) {
    $dialog = New-Object System.Windows.Forms.FolderBrowserDialog
    $dialog.Description = 'Choose the co-op logs folder (the "logs" folder in "<game folder>-coop-dev")'
    if ($dialog.ShowDialog() -ne [System.Windows.Forms.DialogResult]::OK) { Fail 'No folder chosen; nothing was packed.' }
    $logs = $dialog.SelectedPath
}

# A start writes "<yyyyMMdd-HHmmss>-<role>.log" and "<...>-stdout.log"; the two newest starts are packed.
$starts = Get-ChildItem -LiteralPath $logs -File | Where-Object { $_.Name -match '^(\d{8}-\d{6})-(host|guest)\.log$' } |
    Sort-Object Name -Descending | Select-Object -First 2
if (-not $starts) { Fail "No game logs in $logs." }
$files = foreach ($start in $starts) {
    $start
    $stdout = Join-Path $logs ($start.BaseName + '-stdout.log')
    if (Test-Path -LiteralPath $stdout) { Get-Item -LiteralPath $stdout }
}
$crash = Join-Path $logs 'crash.txt'
if (Test-Path -LiteralPath $crash) { $files = @($files) + (Get-Item -LiteralPath $crash) }

# Copied first with sharing on, so a log the game still writes can be packed while it runs.
$stage = Join-Path ([IO.Path]::GetTempPath()) ("xcx-coop-logs-" + [Guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $stage | Out-Null
try {
    foreach ($file in $files) {
        $from = [IO.File]::Open($file.FullName, 'Open', 'Read', 'ReadWrite')
        try { $to = [IO.File]::Create((Join-Path $stage $file.Name)); try { $from.CopyTo($to) } finally { $to.Dispose() } }
        finally { $from.Dispose() }
    }
    $desktop = [Environment]::GetFolderPath('Desktop')
    $zip = Join-Path $desktop ("xcx-coop-logs-" + (Get-Date -Format 'yyyyMMdd-HHmmss') + '.zip')
    Compress-Archive -Path (Join-Path $stage '*') -DestinationPath $zip -CompressionLevel Optimal
} finally { Remove-Item -LiteralPath $stage -Recurse -Force -ErrorAction SilentlyContinue }

$size = (Get-Item -LiteralPath $zip).Length / 1MB
Write-Host 'Packed:'
foreach ($file in $files) { Write-Host ("  {0}  ({1:N1} MB, {2})" -f $file.Name, ($file.Length / 1MB), $file.LastWriteTime) }
Write-Host ''
Write-Host ("{0}  ({1:N1} MB)" -f $zip, $size) -ForegroundColor Green
if ($size -gt 10) { Write-Host 'Over 10 MB: some chats refuse files this big; a cloud drive link works instead.' -ForegroundColor Yellow }
Write-Host 'Explorer shows it now: drag it into your chat with the host.'
Start-Process explorer.exe -ArgumentList "/select,`"$zip`""
