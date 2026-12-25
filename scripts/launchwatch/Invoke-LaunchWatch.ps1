<#
.SYNOPSIS
  Launches a program and watches it, so an unattended test never sits behind a dialog nobody can see.
.DESCRIPTION
  Detects: a dialog/error window (title, text and a screenshot are saved), a hung process (not responding), an error marker in
  the log or output, and a nonzero exit. Kills only the processes it started. See README.md.
  Exit codes: 0 OK, 10 DIALOG, 11 HUNG, 12 MARKER, 13 EXIT_NONZERO, 14 TIMEOUT, 15 LAUNCH_FAILED, 16 STALLED.
  No environment variables are read: everything is a parameter.
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory)] [string] $Exe,
    [string[]] $Arguments = @(),
    [string] $WorkingDirectory,
    # Extra log files to watch for markers (stdout and stderr are always captured and watched).
    [string[]] $LogFile = @(),
    # Regex for log lines that mean failure.
    [string] $ErrorPattern = '\[FATAL-UNATTENDED\]|\[ERROR-UNATTENDED\]',
    # Success mode 1 (default): the program must exit 0 within -TimeoutSec.
    # Success mode 2: -RunSeconds N: it must still be running, healthy, after N seconds; it is then stopped and the result is OK.
    [int] $RunSeconds = 0,
    [int] $TimeoutSec = 120,
    # Not responding for this many consecutive seconds = hung.
    [int] $HangSec = 15,
    # If > 0: none of the watched logs grew for this many seconds = stalled.
    [int] $LogStallSec = 0,
    # Any visible window of the process counts as a failure (for runs that must be headless).
    [switch] $ExpectNoWindows,
    # Title regex for windows that are expected (the game window, the editor main window) and never count as dialogs.
    [string] $ExpectedWindowTitle = '',
    # Title regex that marks an error dialog.
    [string] $ErrorTitlePattern = '(?i)error|could not|cannot|can''t|failed|fatal|corrupt|missing|exception|crash|not responding|unable',
    [string] $OutDir,
    [switch] $AllowDialogs,
    [int] $PollMs = 500
)
$ErrorActionPreference = 'Stop'
if (-not $OutDir) { $OutDir = Join-Path (Get-Location) ('launchwatch-' + (Get-Date -Format 'yyyyMMdd-HHmmss')) }
New-Item -ItemType Directory -Force $OutDir | Out-Null

Add-Type -ReferencedAssemblies System.Drawing -TypeDefinition @'
using System; using System.Collections.Generic; using System.Drawing; using System.Drawing.Imaging; using System.Runtime.InteropServices; using System.Text;
public static class LwWin {
  delegate bool EnumProc(IntPtr h, IntPtr l);
  [DllImport("user32.dll")] static extern bool EnumWindows(EnumProc p, IntPtr l);
  [DllImport("user32.dll")] static extern bool EnumChildWindows(IntPtr h, EnumProc p, IntPtr l);
  [DllImport("user32.dll")] static extern bool IsWindowVisible(IntPtr h);
  [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] static extern int GetWindowText(IntPtr h, StringBuilder s, int n);
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] static extern int GetClassName(IntPtr h, StringBuilder s, int n);
  [DllImport("user32.dll")] static extern bool GetWindowRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] static extern int GetWindowLong(IntPtr h, int i);
  [DllImport("user32.dll")] static extern bool PrintWindow(IntPtr h, IntPtr dc, uint flags);
  [StructLayout(LayoutKind.Sequential)] struct RECT { public int L,T,R,B; }
  public class Info { public long Handle; public uint Pid; public string Title, Class; public int W, H; public long Style; public string ChildText; }
  static string Text(IntPtr h) { var s = new StringBuilder(1024); GetWindowText(h, s, 1024); return s.ToString(); }
  public static List<Info> Windows(HashSet<uint> pids) {
    var list = new List<Info>();
    EnumWindows((h, l) => {
      uint pid; GetWindowThreadProcessId(h, out pid);
      if (!pids.Contains(pid) || !IsWindowVisible(h)) return true;
      var c = new StringBuilder(256); GetClassName(h, c, 256);
      RECT r; GetWindowRect(h, out r);
      var i = new Info { Handle = h.ToInt64(), Pid = pid, Title = Text(h), Class = c.ToString(), W = r.R - r.L, H = r.B - r.T, Style = GetWindowLong(h, -16) };
      var parts = new List<string>();
      EnumChildWindows(h, (ch, l2) => { var t = Text(ch); if (t.Length > 0) parts.Add(t); return true; }, IntPtr.Zero);
      i.ChildText = string.Join(" | ", parts);
      list.Add(i); return true;
    }, IntPtr.Zero);
    return list;
  }
  public static bool Screenshot(long handle, string path) {
    try {
      RECT r; var h = new IntPtr(handle); if (!GetWindowRect(h, out r)) return false;
      int w = Math.Max(1, r.R - r.L), ht = Math.Max(1, r.B - r.T);
      using (var bmp = new Bitmap(w, ht)) {
        using (var g = Graphics.FromImage(bmp)) { IntPtr dc = g.GetHdc(); bool ok = PrintWindow(h, dc, 2); g.ReleaseHdc(dc); if (!ok) g.CopyFromScreen(r.L, r.T, 0, 0, new Size(w, ht)); }
        bmp.Save(path, ImageFormat.Png);
      }
      return true;
    } catch { return false; }
  }
}
'@

function Get-Tree([int] $rootPid) {
    $all = @{}
    foreach ($p in Get-CimInstance Win32_Process -Property ProcessId, ParentProcessId) { $all[[int]$p.ProcessId] = [int]$p.ParentProcessId }
    $set = New-Object 'System.Collections.Generic.HashSet[uint32]'
    [void]$set.Add([uint32]$rootPid)
    do { $grew = $false
        foreach ($k in @($all.Keys)) { if ($set.Contains([uint32]$all[$k]) -and $set.Add([uint32]$k)) { $grew = $true } }
    } while ($grew)
    return $set
}
function Get-UiaText([long] $handle) {
    try {
        Add-Type -AssemblyName UIAutomationClient, UIAutomationTypes -ErrorAction Stop
        $el = [System.Windows.Automation.AutomationElement]::FromHandle([IntPtr]$handle)
        $names = foreach ($d in $el.FindAll([System.Windows.Automation.TreeScope]::Descendants, [System.Windows.Automation.Condition]::TrueCondition)) {
            $n = $d.Current.Name; if ($n) { $n }
        }
        return (($names | Select-Object -Unique) -join ' | ')
    } catch { return '' }
}

# Djehuti apps always run with --unattended so a startup error is a log line and an exit code, never a dialog on someone's screen.
# -AllowDialogs turns that off (only for deliberately testing the dialog itself).
if (-not $AllowDialogs -and (Split-Path $Exe -Leaf) -match '^(Djehuti|CreationEngine)' -and $Arguments -notcontains '--unattended') { $Arguments = @('--unattended') + $Arguments }
$stdout = Join-Path $OutDir 'stdout.log'; $stderr = Join-Path $OutDir 'stderr.log'
$startArgs = @{ FilePath = $Exe; PassThru = $true; RedirectStandardOutput = $stdout; RedirectStandardError = $stderr }
if ($Arguments.Count) { $startArgs.ArgumentList = $Arguments }
if ($WorkingDirectory) { $startArgs.WorkingDirectory = $WorkingDirectory }
$result = [ordered]@{ result = ''; code = 0; exe = $Exe; arguments = $Arguments; pid = 0; seconds = 0; detail = ''; window = $null; screenshot = ''; logLine = ''; outDir = $OutDir }
$started = [System.Diagnostics.Stopwatch]::StartNew()
try { $proc = Start-Process @startArgs } catch {
    $result.result = 'LAUNCH_FAILED'; $result.code = 15; $result.detail = $_.Exception.Message
    $result | ConvertTo-Json -Depth 4 | Set-Content (Join-Path $OutDir 'result.json') -Encoding UTF8
    Write-Output ("LAUNCHWATCH LAUNCH_FAILED: " + $result.detail); exit 15
}
$null = $proc.Handle
$result.pid = $proc.Id
$watched = @($stdout, $stderr) + $LogFile
$offsets = @{}; foreach ($f in $watched) { $offsets[$f] = 0L }
$sizes = @{}; $lastGrowth = [System.Diagnostics.Stopwatch]::StartNew()
$unresponsive = $null
$shots = 0

function Stop-Own {
    # Only the process this script started and the descendants of it.
    $tree = Get-Tree $proc.Id
    foreach ($id in $tree) { try { Stop-Process -Id $id -Force -ErrorAction SilentlyContinue } catch {} }
}
function Finish([string] $name, [int] $code, [string] $detail) {
    $result.result = $name; $result.code = $code; $result.detail = $detail; $result.seconds = [math]::Round($started.Elapsed.TotalSeconds, 1)
    Stop-Own
    $result | ConvertTo-Json -Depth 4 | Set-Content (Join-Path $OutDir 'result.json') -Encoding UTF8
    Write-Output ("LAUNCHWATCH {0} (code {1}) after {2}s: {3}" -f $name, $code, $result.seconds, $detail)
    if ($result.screenshot) { Write-Output ("  screenshot: " + $result.screenshot) }
    Write-Output ("  details: " + (Join-Path $OutDir 'result.json'))
    exit $code
}

while ($true) {
    Start-Sleep -Milliseconds $PollMs
    $exited = $proc.HasExited

    # 1. Error marker in any watched output (read what is new, share-friendly).
    foreach ($f in $watched) {
        if (-not (Test-Path $f)) { continue }
        $len = (Get-Item $f).Length
        if (-not $sizes.ContainsKey($f) -or $sizes[$f] -ne $len) { $sizes[$f] = $len; $lastGrowth.Restart() }
        if ($len -gt $offsets[$f]) {
            try {
                $fs = [System.IO.File]::Open($f, 'Open', 'Read', 'ReadWrite'); [void]$fs.Seek($offsets[$f], 'Begin')
                $text = (New-Object System.IO.StreamReader($fs, [System.Text.Encoding]::UTF8)).ReadToEnd(); $offsets[$f] = $fs.Position; $fs.Close()
                foreach ($line in ($text -split "`r?`n")) {
                    if ($line -match $ErrorPattern) { $result.logLine = $line; Finish 'MARKER' 12 ("error marker in " + (Split-Path $f -Leaf) + ": " + $line) }
                }
            } catch {}
        }
    }

    # 2. Windows owned by the process tree: dialogs.
    if (-not $exited) {
        $pids = Get-Tree $proc.Id
        foreach ($w in [LwWin]::Windows($pids)) {
            $expected = $ExpectedWindowTitle -and ($w.Title -match $ExpectedWindowTitle)
            $caption = ($w.Style -band 0x00C00000) -eq 0x00C00000
            $noMinMax = ($w.Style -band 0x00030000) -eq 0
            $isDialog = $w.Class -eq '#32770' -or $w.Title -match $ErrorTitlePattern -or ($caption -and $noMinMax -and $w.W -lt 900 -and $w.H -lt 600)
            if ($w.Class -match '^(IME|MSCTFIME|tooltips_class32|CiceroUIWndFrame|GDI\+)' ) { continue }
            if ($expected -and -not ($w.Class -eq '#32770')) { continue }
            if ($isDialog -or $ExpectNoWindows) {
                $text = $w.ChildText; $uia = Get-UiaText $w.Handle
                if ($uia) { $text = ($text, $uia | Where-Object { $_ }) -join ' | ' }
                $shot = Join-Path $OutDir 'dialog.png'
                if ([LwWin]::Screenshot($w.Handle, $shot)) { $result.screenshot = $shot }
                $result.window = [ordered]@{ title = $w.Title; text = $text; class = $w.Class; width = $w.W; height = $w.H; pid = $w.Pid }
                Finish 'DIALOG' 10 ("window '" + $w.Title + "': " + $text)
            }
        }
        # 3. Hung.
        $proc.Refresh()
        if (-not $proc.Responding) {
            if (-not $unresponsive) { $unresponsive = [System.Diagnostics.Stopwatch]::StartNew() }
            elseif ($unresponsive.Elapsed.TotalSeconds -ge $HangSec) {
                $win = [LwWin]::Windows((Get-Tree $proc.Id)) | Select-Object -First 1
                if ($win -and [LwWin]::Screenshot($win.Handle, (Join-Path $OutDir 'hung.png'))) { $result.screenshot = Join-Path $OutDir 'hung.png' }
                Finish 'HUNG' 11 ("not responding for " + $HangSec + "s")
            }
        } else { $unresponsive = $null }
        if ($LogStallSec -gt 0 -and $lastGrowth.Elapsed.TotalSeconds -ge $LogStallSec) { Finish 'STALLED' 16 ("no log output for " + $LogStallSec + "s") }
    }

    # 4. Exit / success / timeout.
    if ($exited) {
        $proc.WaitForExit()
        if ($proc.ExitCode -ne 0) { Finish 'EXIT_NONZERO' 13 ("exited with code " + $proc.ExitCode) }
        if ($RunSeconds -gt 0) { Finish 'EXITED_EARLY' 13 ("exited (0) before " + $RunSeconds + "s of expected run time") }
        Finish 'OK' 0 'exited with code 0'
    }
    if ($RunSeconds -gt 0 -and $started.Elapsed.TotalSeconds -ge $RunSeconds) { Finish 'OK' 0 ("still running and healthy after " + $RunSeconds + "s; stopped") }
    if ($started.Elapsed.TotalSeconds -ge $TimeoutSec) { Finish 'TIMEOUT' 14 ("did not exit within " + $TimeoutSec + "s") }
}
