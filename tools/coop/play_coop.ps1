# Two-player split-screen co-op from a dev build of this checkout: prepares two run folders and starts both games.
#
# Adapted from play-coop.ps1 of m90403's XCX co-op split-screen 0.1.3-alpha (MIT, THIRD_PARTY_NOTICES.md): the settings
# each game gets, the Begin window and the log watch are theirs. What is ours: the run folders are set up here from a
# `tools/dev_build.py --coop` build instead of by their installer, and the co-op saves are copied from a profile once.
#
#   powershell -ExecutionPolicy Bypass -File tools\coop\play_coop.ps1 -Game <game folder> [-Exe <xcx.exe>]
#       [-CoopDir <folder>] [-SaveFrom <profile folder>] [-HostPad <device>] [-GuestPad <device>] [-PrepareOnly]
#       [-SplitScreen] [-NoControllerCheck] [-AutoBegin] [-Online host|guest [-Peer <address>] [-Password <text>] [-Port <n>] [-Link dtls|cng]]
#       [-TestEnv <file>]
#
# -Game          the game folder the installer made (exefs, romfs and the shader caches are read from it; nothing in it
#                is written)
# -Exe           the co-op xcx.exe; default: the newest build\dev\*-coop-*\build\xcx.exe of this checkout
# -CoopDir       where the run folders, saves and logs go; default: "<game folder>-coop-dev" beside the game folder
# -SaveFrom      the profile folder (it holds a folder named save) both co-op saves are copied from when they don't
#                exist yet; default: the game folder's own profile, which is only read
# -PrepareOnly   set up the run folders and settings, start nothing
# -SplitScreen  borderless halves filling the primary display, host on top, guest below (default: two ordinary
#                windows side by side, host left, guest right, each a little under half the display wide)
# -HostPad, -GuestPad  the controller of each game, as the device path the launcher lists at start (pad_device in
#                xcx.ini); default: an Xbox controller for the host if one is connected, the next controller for the guest
# -NoControllerCheck  start although fewer than two controllers answer
# -Online        online co-op: only this computer's game starts, as the host or the guest, and it talks to the other
#                computer's game over UDP (Tailscale, a LAN, or a forwarded port). Both players use the same -Password.
# -Peer          optional, the guest's way to the host: the host's address (a Tailscale IP or name, a LAN address),
#                optionally with :port. Without it the guest types the address its host's game shows into Play in
#                Private Squad (runtime/coop_squad_screen.c). The host gives none.
# -Resolution    online only: the window and game resolution, such as 2560x1440 (default 1280x720).
# -FpsLimit      the frame rate limit (default 30, the co-op mod's own; 60 held through an online session with the guest at its own setting).
# -Password      the password both players agreed on; asked for (not shown) when not given. The game's key and the
#                session number both come from it, so the two computers need nothing else in common. The key reaches
#                the game through its environment only and is never written to a file.
# -Port          the host's UDP port (default 27880); the host's firewall must let it in
# -Link          dtls (default: DTLS 1.2 with EC J-PAKE through Mbed TLS; nobody can test password guesses offline,
#                not even someone answering in the host's place) or cng (the mod's first link, for a build without
#                Mbed TLS). Both computers must use the same.
# -AutoBegin     unattended test: each game confirms its title screen by itself and co-op begins as soon as both
#                players stand in the world
# -TestEnv       test runs: a file of NAME=value lines (# starts a comment) set in the environment of the games this
#                call starts, after the shell's own XCX_* variables were dropped. For the test keys the game reads from
#                its environment only (docs/testing.md: XCX_FAKE_PAD, XCX_MENU_TEST_CAL, XCX_MENU_TEST_DIR) and for
#                settings such as XCX_INPUT_LIVE_SCRIPT and XCX_TEST_TRAVEL_FILE. Only names starting with XCX_ are
#                taken; XCX_NATIVE_NET_KEY and XCX_OPENING_CONNECT_FILE are the launcher's own and are refused.
#
# Layout of -CoopDir:
#   host\, guest\        xcx.exe, its DLLs, romfs-index.bin, the shader caches (copied once) and xcx.ini (rewritten
#                        at every start); the game reads xcx.ini beside its exe
#   saves\host, saves\guest   each game's profile: a copy of -SaveFrom made once and never overwritten here
#   logs\                the newest ten sessions' logs
#
# The host plays in the left window (top half with -SplitScreen), the guest in the right one (bottom half); any two controllers SDL knows work (Xbox, DualSense,
# Switch Pro and so on). Both games start single-player; when
# both players stand in the world, "Begin Split-Screen Co-op" in the small window connects them.
param([Parameter(Mandatory=$true)][string]$Game,[string]$Exe='',[string]$CoopDir='',[string]$SaveFrom='',[string]$HostPad='',[string]$GuestPad='',
      [switch]$PrepareOnly,[switch]$SplitScreen,[switch]$NoControllerCheck,[switch]$AutoBegin,
      [ValidateSet('host','guest')][string]$Online='',[string]$Peer='',[string]$Password='',[ValidateRange(1,65535)][int]$Port=27880,[ValidateSet('dtls','cng')][string]$Link='dtls',[string]$TestEnv='',
      [ValidatePattern('^\d{3,4}x\d{3,4}$')][string]$Resolution='',[ValidateRange(30,360)][int]$FpsLimit=30)
$ErrorActionPreference='Stop'
$repo=(Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$Game=(Resolve-Path -LiteralPath $Game).Path
foreach ($need in 'exefs','romfs') {
    if (!(Test-Path -LiteralPath (Join-Path $Game $need) -PathType Container)) { throw "'$Game' has no '$need' folder: not a game folder the installer made." }
}
if (!$Exe) {
    $Exe=Get-ChildItem -Path (Join-Path $repo 'build\dev') -Directory -Filter '*-coop-*' -ErrorAction SilentlyContinue |
        ForEach-Object { Get-Item -LiteralPath (Join-Path $_.FullName 'build\xcx.exe') -ErrorAction SilentlyContinue } |
        Sort-Object LastWriteTime -Descending | Select-Object -First 1 -ExpandProperty FullName
    if (!$Exe) { throw "No co-op build found. Build one: python tools\dev_build.py --game `"$Game`" --coop" }
}
$Exe=(Resolve-Path -LiteralPath $Exe).Path
$built=Split-Path $Exe -Parent
if (!$CoopDir) { $CoopDir="$Game-coop-dev" }
if (!$SaveFrom) { $SaveFrom=Join-Path $Game 'profile' }
New-Item -ItemType Directory -Path $CoopDir -Force | Out-Null
$CoopDir=(Resolve-Path -LiteralPath $CoopDir).Path
if ($CoopDir -eq $Game -or $CoopDir.StartsWith("$Game\")) { throw '-CoopDir must be outside the game folder.' }
$logs=Join-Path $CoopDir 'logs'
New-Item -ItemType Directory -Path $logs -Force | Out-Null
$here=if ($Online) { @($Online) } else { @('host','guest') }   # the roles whose games start on this computer
if ($Online -eq 'host' -and $Peer) { throw '-Peer is for the guest; the host waits for the guest to call.' }
# Split-screen: no other game may run (two games already need most of the memory). Online: only a game of this
# role from this folder is in the way, so both roles can be tried on one computer.
$open=@(Get-Process -Name xcx -ErrorAction SilentlyContinue | Where-Object {
    if (!$Online) { return $true }
    $path=$null; try { $path=$_.MainModule.FileName } catch {}
    $path -and $path.StartsWith((Join-Path $CoopDir $Online)+'\',[StringComparison]::OrdinalIgnoreCase) })
if ($open.Count) { throw 'A game is already open. Close it before starting co-op.' }

# ---- the run folders: the exe and what lies beside it, from the build; the caches, once, from the game folder
foreach ($role in $here) {
    $run=Join-Path $CoopDir $role
    New-Item -ItemType Directory -Path (Join-Path $run 'build-cache') -Force | Out-Null
    Copy-Item -LiteralPath $Exe -Destination $run -Force
    Get-ChildItem -LiteralPath $built -Filter '*.dll' | Copy-Item -Destination $run -Force   # the DLLs it was linked with
    Copy-Item -LiteralPath (Join-Path $built 'romfs-index.bin') -Destination $run -Force
    $status=Join-Path $built 'build-cache\cheats.status'
    if (Test-Path -LiteralPath $status) { Copy-Item -LiteralPath $status -Destination (Join-Path $run 'build-cache') -Force }
    foreach ($file in 'xcx_xlate.exe','xcx_xlate.id','nvngx_dlss.dll') {
        $from=Join-Path $Game $file
        if (Test-Path -LiteralPath $from) { Copy-Item -LiteralPath $from -Destination $run -Force }
        elseif ($file -ne 'nvngx_dlss.dll') { throw "The game folder has no $file." }
    }
    # Shader and pipeline caches: a copy per game, so the two never write one file, and the first start doesn't
    # translate every shader again. Only copied when missing; each game keeps its own afterwards.
    foreach ($cache in 'shader-cache','pipeline-cache.bin','pipeline-keys.bin','shader-answers.bin','shader-programs.bin') {
        $from=Join-Path $Game $cache; $to=Join-Path $run $cache
        if ((Test-Path -LiteralPath $from) -and !(Test-Path -LiteralPath $to)) { Copy-Item -LiteralPath $from -Destination $to -Recurse }
    }
}

# ---- the saves: copied once from -SaveFrom, never overwritten
$saves=Join-Path $CoopDir 'saves'
New-Item -ItemType Directory -Path $saves -Force | Out-Null
foreach ($role in $here) {
    $target=Join-Path $saves $role
    if (Test-Path -LiteralPath $target) { continue }
    if (!(Test-Path -LiteralPath (Join-Path $SaveFrom 'save') -PathType Container)) { throw "'$SaveFrom' has no 'save' folder." }
    New-Item -ItemType Directory -Path $target | Out-Null
    # the profile without its scratch folders
    Get-ChildItem -LiteralPath $SaveFrom | Where-Object { $_.Name -notin 'cache','temp' } |
        Copy-Item -Destination $target -Recurse
    Write-Host "saves\${role}: copied from $SaveFrom"
}

# ---- the picture size: half of the primary display in real pixels, or a plain window
Add-Type -Namespace XcxCoop -Name Native -MemberDefinition @'
[DllImport("user32.dll")] public static extern bool SetProcessDpiAwarenessContext(System.IntPtr value);
[DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
[DllImport("user32.dll")] public static extern int GetSystemMetrics(int index);
[DllImport("user32.dll")] private static extern bool SetWindowPos(System.IntPtr window, System.IntPtr after, int x, int y, int width, int height, uint flags);
public static bool RaiseWithoutFocus(System.IntPtr window) { return SetWindowPos(window, new System.IntPtr(-1), 0, 0, 0, 0, 0x13); }
'@
if (-not [XcxCoop.Native]::SetProcessDpiAwarenessContext([IntPtr](-4))) { [void][XcxCoop.Native]::SetProcessDPIAware() }
$displayWidth=[XcxCoop.Native]::GetSystemMetrics(0); $displayHeight=[XcxCoop.Native]::GetSystemMetrics(1)
if ($Online) { $size=if ($Resolution) {$Resolution} else {'1280x720'} }
elseif (-not $SplitScreen) {
    # 16:9, narrow enough that two windows with their borders fit side by side
    $windowWidth=([int][Math]::Floor($displayWidth/2)-32) -band (-bnot 15); $windowHeight=[int]($windowWidth*9/16) -band (-bnot 1)
    if ($windowWidth -lt 640) { $windowWidth=640; $windowHeight=360 }
    $size="${windowWidth}x${windowHeight}"
} else {
    $halfWidth=$displayWidth -band (-bnot 1); $halfHeight=[int][Math]::Floor($displayHeight/2) -band (-bnot 1)
    if ($halfWidth -lt 640 -or $halfHeight -lt 360) { throw "The primary display ($displayWidth x $displayHeight) is too small for split-screen." }
    $size="${halfWidth}x${halfHeight}"
}

# ---- the controllers: the game opens the one whose SDL device path is its pad_device, so list them with the same
# SDL3.dll. XInput pads are named XInput#<slot>; others (DualSense, Switch Pro) by their HID path.
Add-Type -TypeDefinition @"
using System; using System.Runtime.InteropServices; using System.Text;
public static class XcxCoopSdl {
    const string Dll = @"$(Join-Path $built 'SDL3.dll')";
    [DllImport(Dll, CallingConvention=CallingConvention.Cdecl)] static extern bool SDL_Init(uint flags);
    [DllImport(Dll, CallingConvention=CallingConvention.Cdecl)] static extern void SDL_Quit();
    [DllImport(Dll, CallingConvention=CallingConvention.Cdecl)] static extern IntPtr SDL_GetGamepads(out int count);
    [DllImport(Dll, CallingConvention=CallingConvention.Cdecl)] static extern IntPtr SDL_GetGamepadPathForID(uint id);
    [DllImport(Dll, CallingConvention=CallingConvention.Cdecl)] static extern IntPtr SDL_GetGamepadNameForID(uint id);
    [DllImport(Dll, CallingConvention=CallingConvention.Cdecl)] static extern void SDL_free(IntPtr memory);
    static string Utf8(IntPtr text) {
        if (text == IntPtr.Zero) return "";
        int length = 0; while (Marshal.ReadByte(text, length) != 0) length++;
        byte[] bytes = new byte[length]; Marshal.Copy(text, bytes, 0, length);
        return Encoding.UTF8.GetString(bytes);
    }
    // One "name<TAB>path" line per gamepad, in SDL's order.
    public static string[] List() {
        if (!SDL_Init(0x2000)) return new string[0];   // SDL_INIT_GAMEPAD
        try {
            int count; IntPtr ids = SDL_GetGamepads(out count);
            string[] pads = new string[ids == IntPtr.Zero ? 0 : count];
            for (int i = 0; i < pads.Length; i++) {
                uint id = (uint)Marshal.ReadInt32(ids, 4 * i);
                pads[i] = Utf8(SDL_GetGamepadNameForID(id)) + "\t" + Utf8(SDL_GetGamepadPathForID(id));
            }
            SDL_free(ids);
            return pads;
        } finally { SDL_Quit(); }
    }
}
"@
$pads=@([XcxCoopSdl]::List() | ForEach-Object { $parts=$_.Split("`t"); [pscustomobject]@{name=$parts[0];path=$parts[1]} })
Write-Host 'Controllers:'
foreach ($pad in $pads) { Write-Host "  $($pad.name)  ($($pad.path))" }
foreach ($given in $HostPad,$GuestPad) {
    if ($given -and -not ($pads | Where-Object { $_.path -eq $given })) { throw "No connected controller has the device path '$given'." }
}
if ($Online) {
    # One game here: its controller is the one given for its role, else an Xbox pad, else the first one.
    $mine=if ($Online -eq 'host') {$HostPad} else {$GuestPad}
    if (!$mine) { $mine=@(@($pads | Where-Object { $_.path -like 'XInput#*' }) + $pads)[0].path }
    if (!$mine) {
        # Online there is one game on this computer, so its keyboard and mouse (runtime/input_win.c) are enough to
        # play; a controller connected later is taken up by pad_device = auto.
        Write-Host 'No controller connected: play with keyboard and mouse, or connect one (the game takes it up).' -ForegroundColor Yellow
        $mine='auto'
    }
    if ($Online -eq 'host') { $HostPad=$mine } else { $GuestPad=$mine }
    Write-Host "${Online}: $mine"
}
elseif (!$HostPad) {
    $first=@($pads | Where-Object { $_.path -ne $GuestPad -and $_.path -like 'XInput#*' }) + @($pads | Where-Object { $_.path -ne $GuestPad })
    if ($first.Count) { $HostPad=$first[0].path }
}
if (!$Online -and !$GuestPad) {
    $other=@($pads | Where-Object { $_.path -ne $HostPad })
    if ($other.Count) { $GuestPad=$other[0].path }
}
if (!$Online -and $HostPad -and $HostPad -eq $GuestPad) { throw 'The host and the guest need two different controllers.' }
if (!$Online -and (!$HostPad -or !$GuestPad)) {
    if (!$NoControllerCheck -and !$PrepareOnly) { throw "Connect two controllers before starting ($($pads.Count) connected), or pass -NoControllerCheck." }
    if (!$HostPad) { $HostPad='XInput#0' }
    if (!$GuestPad) { $GuestPad=if ($HostPad -eq 'XInput#1') {'XInput#0'} else {'XInput#1'} }
}
if (!$Online) { Write-Host "host: $HostPad"; Write-Host "guest: $GuestPad" }
# ---- the settings of each game; the two find each other by a session number made new for every start
$netKey=''
if ($Online -and !$PrepareOnly) {
    # Online: the session number and the link's key both come from the password, so the two computers agree without
    # exchanging anything else. PBKDF2-SHA256 with many rounds makes each guess of the password slow to test.
    if (!$Password) {
        $secure=Read-Host -AsSecureString 'Co-op password (the same on both computers)'
        $Password=[Runtime.InteropServices.Marshal]::PtrToStringUni([Runtime.InteropServices.Marshal]::SecureStringToGlobalAllocUnicode($secure))
    }
    if ($Password.Length -lt 8) { throw 'Use a password of at least 8 characters.' }
    $salt=[Text.Encoding]::UTF8.GetBytes('xcx-recomp co-op online v1')
    $derive=New-Object Security.Cryptography.Rfc2898DeriveBytes($Password,$salt,600000,[Security.Cryptography.HashAlgorithmName]::SHA256)
    try { $derived=$derive.GetBytes(40) } finally { $derive.Dispose() }
    $Password=''
    $netKey=-join ($derived[0..31] | ForEach-Object { $_.ToString('x2') })
    $tokenBytes=$derived[32..39]
    [Array]::Clear($derived,0,$derived.Length)
} else {
    $tokenBytes=New-Object byte[] 8; $rng=[Security.Cryptography.RandomNumberGenerator]::Create()
    try { $rng.GetBytes($tokenBytes) } finally { $rng.Dispose() }
}
$token=([BitConverter]::ToUInt64([byte[]]$tokenBytes,0)).ToString('x16'); if ($token -eq '0000000000000000') { $token='0000000000000001' }
# Online: the guest calls the host's address; a name (Tailscale's MagicDNS, a LAN name) is looked up here, as the
# game reads digits only.
$peerEndpoint=''
if ($Online -eq 'guest' -and $Peer) {
    $peerHost=$Peer; $peerPort=$Port
    if ($Peer -match '^(.+):(\d{1,5})$') { $peerHost=$Matches[1]; $peerPort=[int]$Matches[2] }
    $address=[Net.IPAddress]::None
    if (![Net.IPAddress]::TryParse($peerHost,[ref]$address) -or $address.AddressFamily -ne 'InterNetwork') {
        $address=[Net.Dns]::GetHostAddresses($peerHost) | Where-Object { $_.AddressFamily -eq 'InterNetwork' } | Select-Object -First 1
        if (!$address) { throw "No IPv4 address found for '$peerHost'." }
    }
    $peerEndpoint="$($address):$peerPort"
    Write-Host "The host is called at $peerEndpoint"
}
# Online: the host's own address, which its game shows on the details screen of Create Private Squad for the guest to
# type: Tailscale's (100.64.0.0/10), else a LAN address. Dots become hyphens there, as the game's passcode field takes
# letters, digits and hyphens only; the port follows when it is not the default.
$hostAddress=''
if ($Online -eq 'host') {
    $found=''
    $tailscale=@((Get-Command tailscale -ErrorAction SilentlyContinue).Source, (Join-Path $env:ProgramFiles 'Tailscale\tailscale.exe')) |
        Where-Object { $_ -and (Test-Path -LiteralPath $_) } | Select-Object -First 1
    if ($tailscale) { $found="$(& $tailscale ip -4 2>$null | Select-Object -First 1)".Trim() }
    if ($found -notmatch '^\d+\.\d+\.\d+\.\d+$') {
        $own=@(Get-NetIPAddress -AddressFamily IPv4 -ErrorAction SilentlyContinue | ForEach-Object { $_.IPAddress })
        $found=@($own | Where-Object { $o=[int[]]$_.Split('.'); $o[0] -eq 100 -and $o[1] -ge 64 -and $o[1] -le 127 }) +
               @($own | Where-Object { $_ -match '^(10\.|192\.168\.|172\.(1[6-9]|2\d|3[01])\.)' }) | Select-Object -First 1
    }
    if ($found) {
        $hostAddress=$found.Replace('.','-'); if ($Port -ne 27880) { $hostAddress+="-$Port" }
    } else { Write-Host 'No Tailscale or LAN address found: tell the guest your address yourself.' -ForegroundColor Yellow }
}
$stamp=Get-Date -Format 'yyyyMMdd-HHmmss'
$tag=if ($Online) { "$stamp-$Online" } else { $stamp }
$connect=Join-Path $logs "$tag-connect.txt"   # the games stay single-player until this file exists
$control=Join-Path $logs "$tag-control.txt"   # online: "disconnect=1" here ends the session
$roles=@()
foreach ($role in $here) {
    $run=Join-Path $CoopDir $role
    $netLines=''
    if ($Online) {
        # Online mode Co-op: the game's Online menu begins and ends the session too (runtime/coop_squad_screen.c).
        $netLines="native_net = online`r`nnative_net_link = $Link`r`nnative_net_control = $control`r`nonline_mode = coop"
        if ($role -eq 'host') { $netLines+="`r`nnative_net_bind = 0.0.0.0:$Port"; if ($hostAddress) { $netLines+="`r`nnative_net_address = $hostAddress" } }
        elseif ($peerEndpoint) { $netLines+="`r`nnative_net_peer = $peerEndpoint" }
    }
    $device=if ($role -eq 'host') {$HostPad} else {$GuestPad}
    # An Xbox pad keeps the mod's fixed Xbox layout; any other pad takes its layout from its own button labels.
    $layout=if ($device -like 'XInput#*') {'xbox'} else {'auto'}
    $enemies=if ($role -eq 'host') {'spawn'} else {'receive'}
    $bootLine=''
    if ($AutoBegin) {
        $bootInput=Join-Path $logs "$role-boot-input.txt"
        '900 A 10' | Set-Content -LiteralPath $bootInput
        $bootLine="input_script = $bootInput"
    }
    @"
# Written by tools\coop\play_coop.ps1 at every start; changes made here are lost.
window_size = $size
fullscreen = 0
output_res = $size
render_scale = 100
fps_limit = $FpsLimit
pause_in_background = 0
pad_device = $device
pad_layout = $layout
$bootLine
coop_mode = off
coop_encounter = 0
coop_encounter_apply = none
coop_enemy_death_observe = 0
native_session = $role
native_players = play
native_remote_slot = last
native_session_id = $token
native_session_close_ms = 0
native_enemies = $enemies
native_combat = living
native_actions = basic
native_enemy_actions = reserved
native_enemy_damage = living
native_status_tombstones = 1
cheats = 0
native_admission = passthrough
native_action_sender = original
native_world_observe = 1
native_world_follow = 1
native_world_spectator = 1
native_natural_enemies = share
native_spawn_observe = 1
native_gimmick_share = original
$netLines
"@ | Set-Content -LiteralPath (Join-Path $run 'xcx.ini')
    $roles+=@{role=$role;run=$run;executable=(Join-Path $run 'xcx.exe');log=(Join-Path $logs "$stamp-$role.log");ready=$false;pending='';done=$false;
        arguments=@('--profile',('"'+(Join-Path $saves $role)+'"'),'--exefs',('"'+(Join-Path $Game 'exefs')+'"'),'--romfs',('"'+(Join-Path $Game 'romfs')+'"'))}
}
if ($PrepareOnly) { Write-Output "Prepared in ${CoopDir}: $size per game, saves\$($here -join ' and saves\'). Nothing started."; exit 0 }

# Each game's settings come from its own xcx.ini; the one variable both read is the Begin file. The XCX_* variables of
# this shell are dropped for the games only.
$keep=@{}; Get-ChildItem Env:XCX_* | ForEach-Object { $keep[$_.Name]=$_.Value; Remove-Item -LiteralPath ('Env:'+$_.Name) }
$testNames=@()
if ($TestEnv) {
    foreach ($line in Get-Content -LiteralPath $TestEnv) {
        if ($line -notmatch '^\s*(XCX_[A-Z0-9_]+)\s*=\s*(.*?)\s*$') { continue }
        if ($Matches[1] -in 'XCX_NATIVE_NET_KEY','XCX_OPENING_CONNECT_FILE') { throw "-TestEnv may not set $($Matches[1])." }
        Set-Item -LiteralPath ('Env:'+$Matches[1]) -Value $Matches[2]; $testNames+=$Matches[1]
    }
    Write-Host "Test environment from ${TestEnv}: $($testNames -join ', ')"
}
$env:XCX_OPENING_CONNECT_FILE=$connect
if ($netKey) { $env:XCX_NATIVE_NET_KEY=$netKey; $netKey='' }
try {
    if (!$Online) {
    $placeArguments=@('-NoProfile','-ExecutionPolicy','Bypass','-File',('"'+(Join-Path $PSScriptRoot 'place_split_screen.ps1')+'"'),'-WaitSeconds','600','-HoldSeconds','40')
    if (-not $SplitScreen) { $placeArguments+='-Windowed' }
    Start-Process -FilePath 'powershell.exe' -WindowStyle Minimized -ArgumentList $placeArguments | Out-Null
    }
    foreach ($r in $roles) {
        $r.process=Start-Process -FilePath $r.executable -ArgumentList $r.arguments -WorkingDirectory $r.run -WindowStyle Normal -PassThru `
            -RedirectStandardError $r.log -RedirectStandardOutput ($r.log -replace '\.log$','-stdout.log')
        $null=$r.process.Handle
        $r.reader=New-Object IO.StreamReader([IO.File]::Open($r.log,'Open','Read','ReadWrite'))
    }
} finally {
    Remove-Item Env:XCX_OPENING_CONNECT_FILE,Env:XCX_NATIVE_NET_KEY -ErrorAction SilentlyContinue
    foreach ($name in $testNames) { Remove-Item -LiteralPath ('Env:'+$name) -ErrorAction SilentlyContinue }
    foreach ($name in $keep.Keys) { Set-Item -LiteralPath ('Env:'+$name) -Value $keep[$name] }
}
if ($Online) {
    # The game's own Online menu begins and ends the session (runtime/coop_squad_screen.c), so online play opens no
    # small window.
    $card=if ($Online -eq 'host') {'Create Private Squad'} elseif ($peerEndpoint) {'Play in Private Squad (type anything in the box)'} else {'Play in Private Squad, and type the address the host''s screen shows'}
    Write-Host "Online co-op as the ${Online}. Load your save; in the world, open the main menu: Online > Connect to Server > $card."
    if ($Online -eq 'host') {
        Write-Host "The guest calls this computer on UDP port $Port. Allow xcx.exe through the firewall if Windows asks."
        if ($hostAddress) { Write-Host "Your address for the guest: $hostAddress (your game shows it and copies it when you create the squad)." }
    }
} else {
    $where=if ($SplitScreen) { @('top half','bottom half') } else { @('left window','right window') }
    Write-Host "HOST ($($where[0])): $HostPad. GUEST ($($where[1])): $GuestPad."
    Write-Host 'Load your save on each. When both players are in the world, press "Begin Split-Screen Co-op".'
}
Write-Host "Each game saves into its own copy ($saves). Your own save is not used."
Write-Host $(if ($Online) {'Close the game window when finished.'} else {'Close BOTH game windows when finished.'})

# Each game reports in its log when its player stands in the world ("opening offline: role N ready 1").
function Test-BothReady {
    foreach ($r in $roles) {
        $lines=($r.pending + $r.reader.ReadToEnd()).Split([char]10)
        $r.pending=$lines[-1]
        for ($line=0;$line -lt $lines.Length-1;$line++) {
            if ($lines[$line] -match 'opening offline: role [12] ready ([01]) ') { $r.ready=$Matches[1] -eq '1' }
            elseif ($lines[$line] -match 'online: (state \w+|contact \w+|no answer)') { $script:linkState=$Matches[1] }
            elseif ($lines[$line] -match 'TWO-PEER INITIALIZATION COMPLETE') { $script:linkState='joined' }
            # A session ends (the player's End, the other game closing, or 30 s of silence); the game rebuilds its
            # own party and world, then starts another session unless the player ended it (coop_native_session.c,
            # after_session).
            elseif ($lines[$line] -match 'native session: closing: (.+)$') { $script:linkState="ended ($($Matches[1].Trim()))" }
            elseif ($lines[$line] -match 'online: offline after the player') { $script:linkState='offline' }
            elseif ($lines[$line] -match 'a new session can start') { $script:linkState='starting again' }
            elseif ($lines[$line] -match 'cannot start another session') { $script:linkState='ended; restart the game to play together again' }
        }
    }
    return @($roles | Where-Object { !$_.ready -or $_.process.HasExited }).Count -eq 0
}
function Start-Coop {
    if (Test-Path -LiteralPath $connect) { return $true }
    try { New-Item -ItemType File -Path $connect -ErrorAction Stop | Out-Null; Write-Host 'Co-op begins.'; return $true }
    catch { Write-Warning $_.Exception.Message; return $false }
}
Add-Type -AssemblyName System.Windows.Forms
Add-Type -AssemblyName System.Drawing
$form=New-Object System.Windows.Forms.Form
$form.Text='XCX Co-op'
$form.ClientSize=New-Object System.Drawing.Size(310,86)
$form.FormBorderStyle='FixedDialog'; $form.ControlBox=$false; $form.TopMost=$true; $form.StartPosition='CenterScreen'
$status=New-Object System.Windows.Forms.Label
$status.SetBounds(12,10,286,22); $status.TextAlign='MiddleCenter'; $status.Text='Waiting for both players to enter the world.'
$begin=New-Object System.Windows.Forms.Button
$begin.Text='Begin Split-Screen Co-op'; $begin.SetBounds(30,38,250,36); $begin.Enabled=$false
$form.Controls.Add($status); $form.Controls.Add($begin)
$begin.Add_Click({
    $begin.Enabled=$false
    if ((Test-BothReady) -and (Start-Coop)) { $form.Hide() }
    else { $status.Text='Not ready yet.' } })
if (-not $AutoBegin -and -not $Online) { $form.Show() }
$begun=$false; $failed=$false; $linkState=''
while (@($roles | Where-Object { !$_.done }).Count) {
    if ($AutoBegin) { if (-not $begun -and (Test-BothReady)) { $begun=Start-Coop } }
    elseif ($form.Visible) {
        $begin.Enabled=Test-BothReady
        $status.Text=if ($begin.Enabled) {'Both players are ready.'} elseif (@($roles | Where-Object { $_.process.HasExited }).Count) {'A game closed before co-op started.'} else {'Waiting for both players to enter the world.'}
        [void][XcxCoop.Native]::RaiseWithoutFocus($form.Handle)
        [System.Windows.Forms.Application]::DoEvents()
    }
    foreach ($r in $roles) {
        if ($r.done) { continue }; $r.process.Refresh()
        if ($r.process.HasExited) { $r.done=$true; Write-Host "$($r.role) closed (exit code $($r.process.ExitCode))"; if ($r.process.ExitCode -ne 0) { $failed=$true } }
    }
    Start-Sleep -Milliseconds 100
}
$form.Dispose()
foreach ($r in $roles) { $r.reader.Dispose() }
# Keep the ten newest sessions' logs.
$starts=@(Get-ChildItem -LiteralPath $logs -File | Where-Object { $_.Name -match '^(\d{8}-\d{6})-' } | ForEach-Object { $Matches[1] } | Sort-Object -Unique -Descending)
# A file another process still holds stays for the next start; tidying never fails the session.
foreach ($old in ($starts | Select-Object -Skip 10)) {
    foreach ($file in Get-ChildItem -LiteralPath $logs -Filter "$old-*") { try { Remove-Item -LiteralPath $file.FullName -Force -Confirm:$false } catch {} }
}
if ($failed) { Write-Host "A game closed with an error. Its log is in $logs"; exit 1 }
