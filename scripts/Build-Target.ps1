[CmdletBinding()]
param(
    [Parameter(Mandatory)] [string] $Target,
    [ValidateSet('Debug', 'Release')] [string] $Configuration = 'Debug'
)

# Builds ONE target on a single core at below-normal priority, so the machine stays usable, and prints only the error lines
# (the full log goes to build/logs). Never build "all": name the target. See docs/BUILD.md.
$ErrorActionPreference = 'Stop'
$logDir = Join-Path $PSScriptRoot '..\build\logs'
New-Item -ItemType Directory -Force $logDir | Out-Null
$log = Join-Path $logDir "$Target.log"
$arguments = "--build build --config $Configuration --target $Target --parallel 1"
$process = Start-Process -FilePath cmake -ArgumentList $arguments -NoNewWindow -PassThru -RedirectStandardOutput $log -RedirectStandardError "$log.err"
$null = $process.Handle  # keep the handle so ExitCode is readable
$process.PriorityClass = 'BelowNormal'
$process.WaitForExit()
Get-Content $log, "$log.err" -ErrorAction SilentlyContinue | Where-Object { $_ -match '\berror\b|FAILED' } | Select-Object -First 30
if ($process.ExitCode -ne 0) { throw "Build of $Target failed with exit code $($process.ExitCode). Log: $log" }
Write-Host "Built $Target ($Configuration)."
