<#
.SYNOPSIS
  Self-test for Invoke-LaunchWatch.ps1. Builds a small stub program and checks that each failure class is detected.
.DESCRIPTION
  The "dialog" case reproduces the real failure: a packaged game client that cannot find DjehutiGamePlayer.exe next to itself
  and opens a modal "Could not start game" box. A short-lived window appears on screen during that case and the next (hung).
  Optionally pass -RealPlayer <path to CreationEnginePlayer.exe> to also run the real player in a folder with no package
  (a missing-dependency style failure) with and without --unattended.
#>
[CmdletBinding()]
param([string] $WorkDir = (Join-Path (Get-Location) 'launchwatch-selftest'), [string] $RealPlayer = '', [switch] $ShowWindows)
$ErrorActionPreference = 'Stop'
$watch = Join-Path $PSScriptRoot 'Invoke-LaunchWatch.ps1'
New-Item -ItemType Directory -Force $WorkDir | Out-Null
$stub = Join-Path $WorkDir 'StubGame.exe'
if (-not (Test-Path $stub)) {
    Add-Type -OutputAssembly $stub -OutputType WindowsApplication -ReferencedAssemblies System.Windows.Forms, System.Drawing -TypeDefinition @'
using System; using System.IO; using System.Threading; using System.Windows.Forms;
public static class StubGame {
  [STAThread] public static int Main(string[] a) {
    string mode = a.Length > 0 ? a[0] : "ok";
    if (mode == "ok") return 0;
    if (mode == "dialog") {
      string dir = Path.GetDirectoryName(typeof(StubGame).Assembly.Location);
      if (!File.Exists(Path.Combine(dir, "DjehutiGamePlayer.exe"))) {
        MessageBox.Show("Missing or corrupt runtime dependency DjehutiGamePlayer.exe.", "Could not start game");
        return 2;
      }
      return 0;
    }
    if (mode == "marker") { Console.Error.WriteLine("[FATAL-UNATTENDED] Could not start game: Missing or corrupt runtime dependency DjehutiGamePlayer.exe."); Thread.Sleep(60000); return 2; }
    if (mode == "exit3") { return 3; }
    var f = new Form { Text = "Stub Game" };
    f.Shown += (s, e) => { if (mode == "hang") { Thread.Sleep(120000); } };
    Application.Run(f);
    return 0;
  }
}
'@
}
$cases = @(
  @{ name = 'ok';       args = @('ok');     extra = @{};                         expect = 0 },
  @{ name = 'exit3';    args = @('exit3');  extra = @{};                         expect = 13 },
  @{ name = 'dialog';   args = @('dialog'); extra = @{};                         expect = 10 },
  @{ name = 'marker';   args = @('marker'); extra = @{};                         expect = 12 },
  @{ name = 'hung';     args = @('hang');   extra = @{ HangSec = 5 };            expect = 11 },
  @{ name = 'healthy';  args = @('window'); extra = @{ RunSeconds = 4; ExpectedWindowTitle = 'Stub Game' }; expect = 0 },
  @{ name = 'timeout';  args = @('window'); extra = @{ TimeoutSec = 4; ExpectedWindowTitle = 'Stub Game' }; expect = 14 }
)
if ($RealPlayer) {
  # Run in place (the exe needs its DLLs). With no package manifest beside it the player cannot start.
  $cases += @{ name = 'real-dialog';     exe = $RealPlayer; args = @();               extra = @{ TimeoutSec = 40 }; expect = 10; allow = $true }
  $cases += @{ name = 'real-unattended'; exe = $RealPlayer; args = @('--unattended'); extra = @{ TimeoutSec = 40 }; expect = 12 }
}
# Window-producing cases flash real windows on the screen, so they run only with -ShowWindows.
if (-not $ShowWindows) { $cases = @($cases | Where-Object { $_.name -in 'ok','exit3','marker','real-unattended' }) }
$failed = 0
foreach ($c in $cases) {
  $out = Join-Path $WorkDir $c.name
  if (Test-Path $out) { Remove-Item $out -Recurse -Force }
  $exe = if ($c.exe) { $c.exe } else { $stub }
  $extra = $c.extra
  $cmd = "& '$watch' -Exe '$exe' -OutDir '$out'"
  if ($c.args.Count) { $cmd += " -Arguments " + (($c.args | ForEach-Object { "'$_'" }) -join ',') }
  if ($c.allow) { $cmd += ' -AllowDialogs' }
  foreach ($k in $extra.Keys) { $cmd += " -$k '" + $extra[$k] + "'" }
  $cmd += '; exit $LASTEXITCODE'
  $log = & powershell -NoProfile -Command $cmd 2>&1 | Out-String
  $code = $LASTEXITCODE
  $ok = $code -eq $c.expect
  if ($c.name -eq 'dialog') {
    $r = Get-Content (Join-Path $out 'result.json') -Raw | ConvertFrom-Json
    $ok = $ok -and $r.window.title -eq 'Could not start game' -and $r.window.text -like '*DjehutiGamePlayer.exe*' -and (Test-Path (Join-Path $out 'dialog.png'))
  }
  $stray = @(Get-Process StubGame -ErrorAction SilentlyContinue | Where-Object { $_.Path -eq $stub }).Count
  if ($stray -gt 0) { $ok = $false; Write-Output "  stray StubGame processes left: $stray" }
  Write-Output ("{0,-16} expected {1,2} got {2,2}  {3}" -f $c.name, $c.expect, $code, $(if ($ok) { 'PASS' } else { 'FAIL' }))
  if (-not $ok) { $failed++; Write-Output ($log -split "`n" | Select-Object -First 4) }
}
if ($failed) { Write-Output "SELFTEST FAILED ($failed)"; exit 1 }
Write-Output 'SELFTEST PASSED'; exit 0
