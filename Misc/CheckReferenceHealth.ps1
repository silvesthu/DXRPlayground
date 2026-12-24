#requires -Version 7.4
<#
.SYNOPSIS
Runs the Unreal Engine Sky Atmosphere and Mitsuba ground-truth checks independently.
.EXAMPLE
pwsh -File Misc/CheckReferenceHealth.ps1 -Executable build-cmake/Debug/DXRPlayground.exe
.NOTES
The Mitsuba check uses FFmpeg to decode the bundled linear EXR. Pass -FFmpeg,
set DXR_FFMPEG to its path, or make ffmpeg available on PATH.
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Executable,
    [string]$OutputDirectory,
    [string]$FFmpeg
)

$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $false
$Executable = (Resolve-Path -LiteralPath $Executable).Path
if (!$FFmpeg) { $FFmpeg = $env:DXR_FFMPEG }
if (!$OutputDirectory) {
    $runId = [datetime]::UtcNow.ToString('yyyyMMddTHHmmssfffZ')
    $OutputDirectory = Join-Path (Split-Path $PSScriptRoot -Parent) ".validation\references\$runId"
}
$OutputDirectory = [IO.Path]::GetFullPath($OutputDirectory, (Get-Location).Path)
if (Test-Path -LiteralPath $OutputDirectory) { throw "Output directory already exists: $OutputDirectory" }
[void][IO.Directory]::CreateDirectory($OutputDirectory)

# Reproduce with Misc/MitsubaOneSample.py --scene CornellBox --seed 19 --output <new>
# Native Mitsuba 3.8.0 llvm_ad_rgb / Dr.Jit 1.3.1, Windows, default 128 x 72.
# nativeLayerSha256 uses little-endian RGBA32F, top row first, including all lanes.
function Test-MitsubaCameraSamples([string]$Capture) {
    $expected = [ordered]@{
        Rng    = 'A34FF9E35AAB104A2E6C01BA0CA52F42C947BA4F46776328C4B491DF73B394AF'
        Jitter = '8E3035664D425135DC4030479DE60F776F1DE29443D2879432EAF0CFC12C6D9C'
    }
    $manifest = Get-Content -LiteralPath (Join-Path $Capture 'manifest.json') -Raw | ConvertFrom-Json
    $m = $manifest.mitsuba
    $first = $manifest.captures.first
    if ($manifest.status -ne 'complete' -or $manifest.scene.preset -ne 'CornellBox' -or $manifest.scene.dummyFallback -or
        $m.sha256.sceneXml -ne 'E820C28A4A4B5E7A8B34038F5E5BA02BC63D94B74CCEA2C31C4E998688B3D1D6' -or
        $manifest.width -ne 128 -or $manifest.height -ne 72 -or $m.sampler -ne 'independent' -or $m.filter -ne 'box' -or
        $m.sampleCount -ne 1 -or $m.seed -ne 19 -or $m.effectiveSeed -ne 19 -or $m.inspectionDepth -ne 0 -or
        $first.frameIndex -ne 0 -or $first.accumulatedFrames -ne 1 -or $first.frameWeight -ne 1 -or $first.nonFiniteValues -ne 0) {
        throw "Expected CornellBox 128x72 independent box, one sample at seed 19 and depth zero. See $Capture\manifest.json"
    }
    foreach ($name in $expected.Keys) {
        $file = Join-Path $Capture "mitsuba-$name.rgba32f"
        if ($name -notin $m.inspectionLayers -or (Get-Item -LiteralPath $file).Length -ne 128 * 72 * 16) {
            throw "Missing or invalid camera inspection layer $file"
        }
        $hash = (Get-FileHash -LiteralPath $file -Algorithm SHA256).Hash
        if ($hash -ne $expected[$name]) { throw "$name mismatch in $file. Expected $($expected[$name]), got $hash" }
        "$name matches native Mitsuba SHA-256 $hash"
    }
}

$checks = @(
    @{ name = 'Unreal Engine Sky Atmosphere'; key = 'sky'; script = 'TestUnrealSkyAtmosphere.ps1' },
    @{ name = 'Mitsuba Cornell Box'; key = 'cornell'; script = 'TestMitsubaCornell.ps1' },
    @{ name = 'Mitsuba 1 spp RNG and film'; key = 'camera' }
)
$pwsh = (Get-Process -Id $PID).Path
$results = foreach ($check in $checks) {
    $directory = Join-Path $OutputDirectory $check.key
    $log = Join-Path $OutputDirectory "$($check.key).log"
    $exitCode = 1
    $errorMessage = $null
    $status = 'NO REPORT'
    $report = $null
    try {
        if ($check.key -eq 'camera') {
            $start = [Diagnostics.ProcessStartInfo]::new($Executable)
            $start.UseShellExecute = $false
            $start.CreateNoWindow = $true
            $start.WorkingDirectory = Split-Path $PSScriptRoot -Parent
            foreach ($arg in @('-headless','--validate','--scene','CornellBox','--sampling','Mitsuba',
                '--width','128','--height','72','--seed-index','19','--mitsuba-inspect-all','--output',$directory)) {
                $start.ArgumentList.Add($arg)
            }
            $process = [Diagnostics.Process]::Start($start)
            try {
                if (!$process.WaitForExit(240000)) {
                    $process.Kill()
                    throw 'Mitsuba camera check timed out'
                }
                if ($process.ExitCode) { throw "Camera capture exited $($process.ExitCode). See $directory\error.txt" }
            } finally {
                $process.Dispose()
            }
            Test-MitsubaCameraSamples $directory > $log
            $status = 'PASS'
            $exitCode = 0
        } else {
            $parameters = @(
                '-NoProfile', '-NonInteractive', '-File', (Join-Path $PSScriptRoot $check.script),
                '-Executable', $Executable, '-OutputDirectory', $directory
            )
            if ($FFmpeg -and $check.key -eq 'cornell') {
                $parameters += '-FFmpeg', (Resolve-Path -LiteralPath $FFmpeg).Path
            }
            & $pwsh @parameters *> $log
            $exitCode = $LASTEXITCODE
            if (Test-Path -LiteralPath (Join-Path $directory 'report.json')) {
                $report = "$($check.key)/report.json"
                $status = (Get-Content -LiteralPath (Join-Path $OutputDirectory $report) -Raw | ConvertFrom-Json).status
            }
        }
    } catch {
        $errorMessage = $_.Exception.Message
        if ($check.key -eq 'camera') { $status = 'FAIL'; $errorMessage | Add-Content -LiteralPath $log }
    }
    $passed = $exitCode -eq 0 -and $status -eq 'PASS' -and !$errorMessage
    Write-Host "$($check.name) $status (exit $exitCode). Log: $log"
    [pscustomobject]@{
        name = $check.name
        status = $status
        exitCode = $exitCode
        passed = $passed
        report = $report
        log = "$($check.key).log"
        error = $errorMessage
    }
}
$status = if ($results | Where-Object { !$_.passed }) { 'FAIL' } else { 'PASS' }
$summary = [ordered]@{
    status = $status
    executableSha256 = (Get-FileHash -LiteralPath $Executable -Algorithm SHA256).Hash
    checks = $results
}
$summary | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath (Join-Path $OutputDirectory 'report.json') -Encoding utf8

$items = foreach ($result in $results) {
    $name = [Net.WebUtility]::HtmlEncode($result.name)
    $message = [Net.WebUtility]::HtmlEncode($result.status)
    $reportLink = if ($result.report) { '<a href="' + $result.report.Replace('.json', '.html') + '">Report</a> · ' }
    "<li><strong>$name</strong> $message (exit $($result.exitCode)) · $reportLink<a href=""$($result.log)"">Log</a></li>"
}
@"
<!doctype html><html lang="en"><meta charset="utf-8"><title>DXRPlayground external references</title>
<h1>External renderer references</h1><p>Overall $status</p><ul>$($items -join '')</ul></html>
"@ | Set-Content -LiteralPath (Join-Path $OutputDirectory 'report.html') -Encoding utf8

Write-Host "$status external reference comparisons. Report: $(Join-Path $OutputDirectory 'report.json')"
if ($status -ne 'PASS') { exit 1 }
exit 0
