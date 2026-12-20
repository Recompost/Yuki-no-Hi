# Run the game, collect "unresolved indirect call to 0x..." targets, add them
# to config/extra_functions.txt, regenerate + rebuild, repeat until none are new.
# Usage (VS environment already imported): tools\chase_unresolved.ps1 [-Seconds 40] [-Rounds 8]
param([int]$Seconds = 40, [int]$Rounds = 8, [string]$Build = "build", [string]$Gen = "build-gen")
$ErrorActionPreference = "Stop"
$log = Join-Path $env:TEMP "ill_chase.txt"
for ($round = 1; $round -le $Rounds; $round++) {
    $env:ILLBLEED_FAST = "1"; $env:ILLBLEED_AUDIO = "0"; $env:ILLBLEED_WINDOW = "0"
    $p = Start-Process -FilePath "$Build\illbleed.exe" -ArgumentList "extracted\files\1ST_READ.BIN" `
        -RedirectStandardError $log -PassThru -NoNewWindow
    if (-not $p.WaitForExit($Seconds * 1000)) { $p.Kill(); $p.WaitForExit() }
    Remove-Item env:ILLBLEED_FAST, env:ILLBLEED_AUDIO, env:ILLBLEED_WINDOW
    $known = @{}
    Get-Content config\extra_functions.txt | ForEach-Object {
        if ($_ -match '^\s*(0x[0-9A-Fa-f]+)') { $known[[Convert]::ToUInt32($matches[1], 16)] = 1 }
    }
    $new = @{}
    Select-String $log -Pattern 'unresolved indirect call to (0x[0-9A-F]+) \(#\d+, pr=(0x[0-9A-F]+)\)' | ForEach-Object {
        $a = [Convert]::ToUInt32($_.Matches[0].Groups[1].Value, 16)
        if (-not $known[$a] -and -not $new[$a]) { $new[$a] = $_.Matches[0].Groups[2].Value }
    }
    if ($new.Count -eq 0) { "round $round`: no new unresolved targets"; break }
    $new.GetEnumerator() | Sort-Object Name | ForEach-Object {
        $line = "0x{0:X8}  # via pointer (pr {1})" -f $_.Name, $_.Value
        Add-Content config\extra_functions.txt $line
        "round $round`: + $line"
    }
    python -I recomp\recomp.py extracted\files\1ST_READ.BIN $Gen | Select-Object -First 1
    cmake --build $Build 2>&1 | Select-String -Pattern "error|FAILED" | Select-Object -First 5
}
