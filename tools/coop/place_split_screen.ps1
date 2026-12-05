# Split-screen placement for a running host/guest pair. From m90403's XCX co-op split-screen 0.1.3-alpha (MIT,
# THIRD_PARTY_NOTICES.md), place-split-screen.ps1; ours adds -Windowed. tools/coop/play_coop.ps1 starts it.
#
# Finds the two game windows by the folder each xcx.exe runs from (host and guest, or ...-host and ...-guest), removes the window border
# and puts the host on the top half and the guest on the bottom half of the primary display, in real pixels
# (the script makes itself DPI aware first). The game keeps its own picture shape inside the window (the presenter
# centres a 16:9 picture, XCX_PICTURE_FIT), so nothing is stretched. No game setting and no game file is changed;
# closing the games ends it. With -Windowed the windows keep their border and size and are only moved: the host to
# the left, the guest to the right, side by side at the top of the primary display.
#
#   powershell -ExecutionPolicy Bypass -File tools\coop\place_split_screen.ps1 [-WaitSeconds 180] [-HoldSeconds 20]
#       [-NoTopmost] [-Windowed] [-Capture <png path>]
#
# -WaitSeconds   how long to wait for both windows to exist
# -HoldSeconds   how long to keep re-applying the placement (a game sizes its own window once more while it starts)
# -NoTopmost     leave the windows below the taskbar and other topmost windows (default: topmost, so the taskbar is covered)
# -Windowed     move ordinary windows side by side instead (implies -NoTopmost)
# -Capture       save one picture of the whole primary display after placing (used to check the result)
param([int]$WaitSeconds=180,[int]$HoldSeconds=20,[switch]$NoTopmost,[switch]$Windowed,[string]$Capture='')
if ($Windowed) { $NoTopmost=$true }
$ErrorActionPreference='Stop'
Add-Type -Namespace XcxSplit -Name Native -MemberDefinition @'
[DllImport("user32.dll")] public static extern bool SetProcessDpiAwarenessContext(IntPtr value);
[DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
[DllImport("user32.dll")] public static extern int GetSystemMetrics(int index);
[DllImport("user32.dll", EntryPoint="GetWindowLongPtrW")] public static extern IntPtr GetWindowLongPtr(IntPtr window, int index);
[DllImport("user32.dll", EntryPoint="SetWindowLongPtrW")] public static extern IntPtr SetWindowLongPtr(IntPtr window, int index, IntPtr value);
[DllImport("user32.dll")] public static extern bool SetWindowPos(IntPtr window, IntPtr after, int x, int y, int width, int height, uint flags);
[DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr window, out RECT rect);
[DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr window);
[DllImport("user32.dll")] public static extern bool EnumWindows(EnumProc callback, IntPtr parameter);
[DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr window, out uint process);
[DllImport("user32.dll")] public static extern IntPtr GetWindow(IntPtr window, uint command);
public delegate bool EnumProc(IntPtr window, IntPtr parameter);
[StructLayout(LayoutKind.Sequential)] public struct RECT { public int Left, Top, Right, Bottom; }
public static IntPtr MainWindow(uint wanted) {
    IntPtr found = IntPtr.Zero; long best = 0;
    EnumWindows(delegate(IntPtr window, IntPtr unused) {
        uint process; GetWindowThreadProcessId(window, out process);
        if (process != wanted || !IsWindowVisible(window) || GetWindow(window, 4) != IntPtr.Zero) return true;   // 4 = GW_OWNER
        RECT r; if (!GetWindowRect(window, out r)) return true;
        long area = (long)(r.Right - r.Left) * (r.Bottom - r.Top);
        if (area > best) { best = area; found = window; }
        return true;
    }, IntPtr.Zero);
    return found;
}
'@
# Per-monitor DPI awareness (v2), else the older system-wide call: sizes and positions below are real pixels.
if (-not [XcxSplit.Native]::SetProcessDpiAwarenessContext([IntPtr](-4))) { [void][XcxSplit.Native]::SetProcessDPIAware() }
$width=[XcxSplit.Native]::GetSystemMetrics(0); $height=[XcxSplit.Native]::GetSystemMetrics(1)   # primary display, whole area
if ($width -lt 640 -or $height -lt 480) { throw "Primary display size not readable ($width x $height)." }
$top=[int][Math]::Floor($height/2); $bottom=$height-$top
if ($Windowed) {
    $left=[int][Math]::Floor($width/2)
    $wanted=@{ host=@(0,0,0,0); guest=@($left,0,0,0) }   # positions only; each window keeps its own size
    Write-Output "Primary display ${width} x ${height}: host window at 0,0; guest window at $left,0"
} else {
    $wanted=@{ host=@(0,0,$width,$top); guest=@(0,$top,$width,$bottom) }
    Write-Output "Primary display ${width} x ${height}: host 0,0 ${width}x$top; guest 0,$top ${width}x$bottom"
}

function Find-Games {
    $found=@{}
    foreach ($p in Get-Process -Name xcx -ErrorAction SilentlyContinue) {
        $path=$null; try { $path=$p.MainModule.FileName } catch { continue }
        $folder=Split-Path (Split-Path $path -Parent) -Leaf
        foreach ($role in 'host','guest') { if ($folder -match "(^|-)$role(-r\d+)?$") { $found[$role]=$p } }
    }
    $found
}
function Set-Placement($process,[int[]]$rect) {
    $window=[XcxSplit.Native]::MainWindow([uint32]$process.Id)
    if ($window -eq [IntPtr]::Zero) { return $false }
    if ($Windowed) {
        [void][XcxSplit.Native]::SetWindowPos($window,[IntPtr]::Zero,$rect[0],$rect[1],0,0,[uint32](0x0001 -bor 0x0004 -bor 0x0010))   # no size, no z-order, no activate
        $r=New-Object XcxSplit.Native+RECT; [void][XcxSplit.Native]::GetWindowRect($window,[ref]$r)
        return ($r.Left -eq $rect[0] -and $r.Top -eq $rect[1])
    }
    $style=[XcxSplit.Native]::GetWindowLongPtr($window,-16).ToInt64()
    # without caption, sizing frame, system menu and minimise/maximise boxes; a plain popup window
    $borderless=($style -band (-bnot 0x00CF0000L)) -bor 0x80000000L
    if ($style -ne $borderless) { [void][XcxSplit.Native]::SetWindowLongPtr($window,-16,[IntPtr]$borderless) }
    $after=if ($NoTopmost) { [IntPtr]::Zero } else { [IntPtr](-1) }
    $flags=0x0020 -bor 0x0040 -bor $(if ($NoTopmost) { 0x0004 } else { 0 })   # frame changed, show, (no z-order change)
    [void][XcxSplit.Native]::SetWindowPos($window,$after,$rect[0],$rect[1],$rect[2],$rect[3],[uint32]$flags)
    $r=New-Object XcxSplit.Native+RECT; [void][XcxSplit.Native]::GetWindowRect($window,[ref]$r)
    return ($r.Left -eq $rect[0] -and $r.Top -eq $rect[1] -and ($r.Right-$r.Left) -eq $rect[2] -and ($r.Bottom-$r.Top) -eq $rect[3])
}

$deadline=(Get-Date).AddSeconds($WaitSeconds); $games=@{}
while ((Get-Date) -lt $deadline) {
    $games=Find-Games
    if ($games.ContainsKey('host') -and $games.ContainsKey('guest') -and
        [XcxSplit.Native]::MainWindow([uint32]$games.host.Id) -ne [IntPtr]::Zero -and
        [XcxSplit.Native]::MainWindow([uint32]$games.guest.Id) -ne [IntPtr]::Zero) { break }
    Start-Sleep -Milliseconds 500
}
if (-not ($games.ContainsKey('host') -and $games.ContainsKey('guest'))) { throw 'The host and guest game windows did not both appear.' }
$hold=(Get-Date).AddSeconds($HoldSeconds); $ok=@{host=$false;guest=$false}
do {
    $games=Find-Games
    foreach ($role in 'host','guest') { if ($games.ContainsKey($role)) { $ok[$role]=Set-Placement $games[$role] $wanted[$role] } }
    Start-Sleep -Milliseconds 1000
} while ((Get-Date) -lt $hold)
Write-Output "Placed: host $($ok.host), guest $($ok.guest)"
if ($Capture) {
    Add-Type -AssemblyName System.Drawing
    $bitmap=New-Object Drawing.Bitmap $width,$height
    $graphics=[Drawing.Graphics]::FromImage($bitmap)
    try { $graphics.CopyFromScreen(0,0,0,0,(New-Object Drawing.Size $width,$height)); $bitmap.Save($Capture,[Drawing.Imaging.ImageFormat]::Png) }
    finally { $graphics.Dispose(); $bitmap.Dispose() }
    Write-Output "Captured $Capture"
}
if (-not ($ok.host -and $ok.guest)) { exit 2 }
