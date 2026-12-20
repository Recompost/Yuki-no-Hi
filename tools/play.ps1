# Launch the game for play.  Which exe: the newest of
#   build-ship\game\illbleed.exe  the player build, installed by the release's
#                                 stillbleed-setup.exe (llvm-mingw, PGO runtime,
#                                 ThinLTO: what players get; see docs/DEVELOPING.md)
#   build-pgo\illbleed.exe        a local PGO build (tools/pgo_build.py; optional)
#   build\illbleed.exe            the plain clang-cl build
# where an installed or PGO build counts only when it is not older than the
# plain build (then it warns and plays the plain build: rebuild or reinstall).
# -Build ship|pgo|plain picks one; -Plain is -Build plain.
# Settings stay in build\illbleed.ini and saves/logs in build\play whichever exe
# runs, so switching builds keeps them.  The installed build is started on its
# own data folder (game\data: its 1ST_READ.BIN and disc_image.txt), the others
# on extracted\files\1ST_READ.BIN.
# Developer mode (the Developer tab in Settings, Shift+F1) is on through
# --dev unless -NoDev; it is not written to the ini.
#   pwsh tools/play.ps1 [-Aspect 16:9] [-Scale 3] [-Build ship|pgo|plain] [-Plain] [-NoDev]
param([string]$Aspect = '16:9', [int]$Scale = 3, [ValidateSet('', 'ship', 'pgo', 'plain')][string]$Build = '',
      [switch]$Plain, [switch]$NoDev)
$root = Split-Path -Parent $PSScriptRoot
$exes = [ordered]@{
    ship  = Join-Path $root 'build-ship\game\illbleed.exe'
    pgo   = Join-Path $root 'build-pgo\illbleed.exe'
    plain = Join-Path $root 'build\illbleed.exe'
}
if ($Plain) { $Build = 'plain' }
if ($Build) {
    if (-not (Test-Path $exes[$Build])) { Write-Error "no $Build build: $($exes[$Build])"; exit 1 }
    $kind = $Build
} else {
    $kind = 'plain'
    $plainTime = if (Test-Path $exes.plain) { (Get-Item $exes.plain).LastWriteTime } else { [datetime]::MinValue }
    $best = $null
    foreach ($k in 'ship', 'pgo') {
        if (-not (Test-Path $exes[$k])) { continue }
        $t = (Get-Item $exes[$k]).LastWriteTime
        if ($t -lt $plainTime) { Write-Warning "$k build is older than build\illbleed.exe: not used (rebuild or reinstall it)"; continue }
        if (-not $best -or $t -gt $best.t) { $best = @{ k = $k; t = $t } }
    }
    if ($best) { $kind = $best.k }
    if (-not (Test-Path $exes[$kind])) { Write-Error "no build found ($($exes.plain))"; exit 1 }
}
$exe = $exes[$kind]
$play = Join-Path $root 'build\play'
New-Item -ItemType Directory -Force $play | Out-Null
$log = Join-Path $play 'log.txt'
if (Test-Path $log) {
    $n = 1; while (Test-Path (Join-Path $play "log_session$n.txt")) { $n++ }
    Move-Item $log (Join-Path $play "log_session$n.txt")
}
$env:ILLBLEED_INI = Join-Path $root 'build\illbleed.ini'
$env:ILLBLEED_VMU = Join-Path $play 'vmu_a1.bin'
$env:ILLBLEED_ASPECT = $Aspect
$env:ILLBLEED_SCALE = "$Scale"
$args_ = @()
if (-not $NoDev) { $args_ += '--dev' }
if ($kind -ne 'ship') { $args_ += "`"$(Join-Path $root 'extracted\files\1ST_READ.BIN')`"" }
$sp = @{ FilePath = $exe; WorkingDirectory = $play; RedirectStandardError = $log
         RedirectStandardOutput = (Join-Path $play 'stdout.txt'); PassThru = $true }
if ($args_.Count) { $sp.ArgumentList = $args_ }
$p = Start-Process @sp
Write-Output "playing $exe ($kind, pid $($p.Id)); log $log"
