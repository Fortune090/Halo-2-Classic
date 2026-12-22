# One scripted autotest run of a staged H2Classic build.
#   autotest_run.ps1 -Exe H2C_autotest.exe -Out autotest\run_a -Keys "start@f900,a@f1300,a@f1700" -Stop 4000 [-Env @{H2N_VCACHE='0'}]
# Backs up h2classic\settings.ini and restores it afterwards; moves screenshots and the log into -Out.
param(
    [string]$Exe = "H2C_autotest.exe",
    [string]$Out = "autotest\run",
    [string]$Keys = "start@f900,a@f1300,a@f1700",
    [int]$Stop = 4000,
    [int]$ShotEvery = 200,
    [string]$Map = "03b_newmombasa",
    [hashtable]$Env = @{},
    [int]$TimeoutSec = 600
)
$ErrorActionPreference = "Stop"
$launcher = Join-Path $PSScriptRoot "..\launcher" | Resolve-Path
Set-Location $launcher

$running = Get-Process | Where-Object { $_.ProcessName -match '^(H2C|halo2|H2Classic)' }
if ($running) { throw "a game process is already running: $($running.ProcessName -join ', ')" }

$settings = "h2classic\settings.ini"
$backup = "autotest\settings.ini.bak"
New-Item -ItemType Directory -Force autotest | Out-Null
Copy-Item $settings $backup -Force

$vars = [ordered]@{
    H2N_DISPLAY = "windowed"; H2N_WINDOW_SIZE = "1280x720"
    H2N_FIXEDSTEP = "1"; H2N_HZ = "60"; H2N_VSYNC = "on"; H2N_UNLOCK = "1"; H2N_FPSLIMIT = "0"; H2N_FPS = "0"
    H2N_SKIPINTRO = "1"; H2N_SKIPATTRACT = "1"
    H2N_AUTOSTART = $Map; H2N_AUTODIFF = "0"; H2N_AUTOSEED = "1"
    H2N_SECONDS = "900"; H2N_STOPFRAME = "$Stop"; H2N_SHOT_EVERY = "$ShotEvery"
    H2N_TEXSTREAM = "1"; H2N_TEXTHREAD = "0"; H2N_KEYS = $Keys
}
foreach ($k in $Env.Keys) { $vars[$k] = $Env[$k] }
$saved = @{}
foreach ($k in $vars.Keys) { $saved[$k] = [Environment]::GetEnvironmentVariable($k); [Environment]::SetEnvironmentVariable($k, $vars[$k]) }

Remove-Item h2classic_frame_*.bmp -ErrorAction SilentlyContinue
try {
    $p = Start-Process -FilePath (Join-Path $launcher $Exe) -WorkingDirectory $launcher -PassThru
    if (-not $p.WaitForExit($TimeoutSec * 1000)) { Stop-Process -Id $p.Id -Force; Write-Warning "timed out; stopped" }
} finally {
    foreach ($k in $saved.Keys) { [Environment]::SetEnvironmentVariable($k, $saved[$k]) }
    Copy-Item $backup $settings -Force
}
if (Test-Path $Out) { Remove-Item -Recurse -Force $Out }
New-Item -ItemType Directory -Force $Out | Out-Null
Move-Item h2classic_frame_*.bmp $Out -ErrorAction SilentlyContinue
Copy-Item h2classic_log.txt (Join-Path $Out "log.txt")
Write-Output "done: $Out ($((Get-ChildItem $Out -Filter *.bmp).Count) shots)"
