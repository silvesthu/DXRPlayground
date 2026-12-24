#requires -Version 7.4
<#
.SYNOPSIS
Runs the Unreal Engine Sky Atmosphere and Mitsuba ground-truth checks independently.
.EXAMPLE
pwsh -File Misc/CheckReferenceHealth.ps1 -Executable build-cmake/Debug/DXRPlayground.exe
.NOTES
The legacy Mitsuba check uses FFmpeg to decode the bundled linear EXR. Pass -FFmpeg,
set DXR_FFMPEG to its path, or make ffmpeg available on PATH.
The one-sample check compares the renderer dumps to pinned native hashes.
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
# Frame is official mi.render RGB (F0441A252BE8CE825BEC498A6D704F38AA0B9BA8DBBC3BB9E5FBDBE99478C88F)
# interleaved with constant 1.0 alpha as in first.rgba32f.
function Test-MitsubaOneSample([string]$Capture) {
    $expected = [ordered]@{
        Rng              = 'A34FF9E35AAB104A2E6C01BA0CA52F42C947BA4F46776328C4B491DF73B394AF'
        Jitter           = '8E3035664D425135DC4030479DE60F776F1DE29443D2879432EAF0CFC12C6D9C'
        RayOrigin        = '12C43991ED5E3249532FEC0069ADB38468656E1536FCCD1DC6282E48AB3E8366'
        RayDirection     = 'C42F8A09B82CABFBF6F980963F13463AD59651FEBBBB594E107822521C00F283'
        HitPosition      = '83851FF736007B8159694ECE49DFEF2A808565B78C983A68E308350E0429FEA8'
        Normal           = '3A73C16CA04CB0D1C91A1203926C83471B70F027210A8F9A922C039FCA33F713'
        Tangent          = '9FBDD3EBB8C406D0EA76FB532783A5E13233AF65D777310885C695C3D5CB292A'
        Throughput       = '9D9DF642369817B238CF251979864CC8C41C47AC01D6198328F2A84DFDCE34AF'
        LightSample      = '15B3778A077E1BD95282B2C6003B9F5C6811AB8D8F57B3BE48712BF0C56FCCF7'
        LightDirection   = '1182BD82E01A977A29EAE17076AD03BD8A4F1BB97EFF9B01860894C086803D6A'
        LightPdfs        = 'FC2D42C2931905EFCB03D60E1ACAD655A28F8E110A95A3CFED53F5B4C5BBD758'
        Direct           = '5B255D245AF30DBC6FB1AF10598585F2ACB829145818B78958E64CE19880F966'
        BSDFSample       = '01BD92002B08F89F82AEF6933E46486730B7D584EC8C5B7C3831541DBF17CF4B'
        BSDFDirection    = '001090F6C92CF79155718CD826FA22F8A894B3F99B165382B7A9B644251F261B'
        BSDFWeight       = '1DE170FC7E19829BB73EDDCB76D238DDC42ACFE081D157D032FC0100C3509C25'
        RussianRoulette  = 'BA28C343C74A7B3F1D725F4FE36689CFE840B5747BE05C15EDE4F013B51C7C80'
        Frame            = 'C4C487BF970234BE48E8E19CEC068C38F4B7FA68CA19A1CA18F16CF5E847CAFD'
    }
    # Git can check out the same tracked Cornell XML with LF or CRLF line endings.
    $sceneHashes = @(
        'DAB058B8A40BCE2163AD4DE10A7D2BEAEF93CBB6023AEF14FB719576086641D9'
        'E820C28A4A4B5E7A8B34038F5E5BA02BC63D94B74CCEA2C31C4E998688B3D1D6'
    )
    $manifest = Get-Content -LiteralPath (Join-Path $Capture 'manifest.json') -Raw | ConvertFrom-Json
    $m = $manifest.mitsuba
    $first = $manifest.captures.first
    if ($manifest.status -ne 'complete' -or $manifest.scene.preset -ne 'CornellBox' -or $manifest.scene.dummyFallback -or
        $m.sha256.sceneXml -notin $sceneHashes -or
        $manifest.width -ne 128 -or $manifest.height -ne 72 -or $m.sampler -ne 'independent' -or $m.filter -ne 'box' -or
        $m.integrator -ne 'path' -or $m.maxDepth -ne 65 -or $m.rrDepth -ne 5 -or $m.inspection -ne 'None' -or
        $m.sampleCount -ne 1 -or $m.seed -ne 19 -or $m.effectiveSeed -ne 19 -or $m.inspectionDepth -ne 0 -or
        $first.frameIndex -ne 0 -or $first.accumulatedFrames -ne 1 -or $first.frameWeight -ne 1 -or $first.nonFiniteValues -ne 0) {
        throw "Expected CornellBox 128x72 independent box, one sample at seed 19 and depth zero. See $Capture\manifest.json"
    }
    foreach ($name in $expected.Keys) {
        $filename = if ($name -eq 'Frame') { 'first.rgba32f' } else { "mitsuba-$name.rgba32f" }
        $file = Join-Path $Capture $filename
        if (($name -ne 'Frame' -and $name -notin $m.inspectionLayers) -or (Get-Item -LiteralPath $file).Length -ne 128 * 72 * 16) {
            throw "Missing or invalid 1 spp inspection layer $file"
        }
        $hash = (Get-FileHash -LiteralPath $file -Algorithm SHA256).Hash
        if ($hash -ne $expected[$name]) { throw "$name mismatch in $file. Expected $($expected[$name]), got $hash" }
        "$name matches native Mitsuba SHA-256 $hash"
    }
}

$checks = @(
    @{ name = 'Unreal Engine Sky Atmosphere'; key = 'sky'; script = 'TestUnrealSkyAtmosphere.ps1' },
    @{ name = 'Mitsuba Cornell Box'; key = 'cornell'; script = 'TestMitsubaCornell.ps1' },
    @{ name = 'Mitsuba 1 spp stages and linear RGB'; key = 'camera' }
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
                if (!$process.WaitForExit(600000)) {
                    $process.Kill()
                    throw 'Mitsuba 1 spp check timed out'
                }
                if ($process.ExitCode) { throw "Mitsuba capture exited $($process.ExitCode). See $directory\error.txt" }
            } finally {
                $process.Dispose()
            }
            Test-MitsubaOneSample $directory > $log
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
