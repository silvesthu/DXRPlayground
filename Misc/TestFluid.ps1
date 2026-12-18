#requires -Version 7.4
<#
.SYNOPSIS
Checks the native Cornell back-wall fluid simulation, projection, and rendered surface.

.EXAMPLE
pwsh -File Misc/TestFluid.ps1 -Executable build-cmake/Debug/DXRPlayground.exe
#>
[CmdletBinding(DefaultParameterSetName='Capture')]
param(
    [Parameter(Mandatory, ParameterSetName='Capture')][string]$Executable,
    [Parameter(ParameterSetName='Capture')][string]$WorkingDirectory,
    [Parameter(ParameterSetName='Capture')][string]$BaselineExecutable,
    [Parameter(ParameterSetName='Analyze')][string]$BaselineDirectory,
    [Parameter(Mandatory, ParameterSetName='Analyze')][string]$CaptureDirectory,
    [string]$OutputDirectory,
    [ValidateRange(1,1800)][int]$TimeoutSeconds = 180
)

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'FluidValidationMetrics.ps1')
. (Join-Path $PSScriptRoot 'ShaderSourceProvenance.ps1')
Add-Type -AssemblyName System.Drawing
$width = 320
$height = 180
$depth = 4
$frames = 32
$dt = 1.0 / 60
$instanceName = 'BackWall'
$cases = [ordered]@{ disabled=$null; seed=0; one=1; sixteen=16; repeat=16 }

# Absolute budgets cover float32 arithmetic at a 1/64 grid spacing. Separate
# lower bounds check that the selected fixture exercises each operation.
$limits = [ordered]@{
    seedMaxError=5e-6; divergenceMaxError=2e-5; projectionIdentityMaxError=5e-5
    minimumPreProjectionRms=1e-3; maximumProjectionRatio=0.15
    dyeDepartureMaxError=2e-5; minimumDyeChangeRms=1e-4; dyeRangeOvershoot=2e-6
    displayMaxError=2e-6; minimumRenderMean=1e-3; minimumWallNrmse=0.005
}
$fieldChannels = [ordered]@{ velocity=2; dye=4; pressure=1; divergence=2; display=4 }

function Require([bool]$Condition, [string]$Message) {
    if (!$Condition) { throw $Message }
}

function Save-Json([object]$Content, [string]$Path) {
    $Content | ConvertTo-Json -Depth 12 | Set-Content -LiteralPath $Path -Encoding utf8
}

function Invoke-FluidCapture([string]$Directory, $Ticks, [string]$ToolExecutable = $Executable, [string]$RuntimeDirectory = $WorkingDirectory) {
    $info = [Diagnostics.ProcessStartInfo]::new()
    $info.FileName = $ToolExecutable
    $info.WorkingDirectory = $RuntimeDirectory
    $info.UseShellExecute = $false
    $info.CreateNoWindow = $true
    $info.RedirectStandardOutput = $true
    $info.RedirectStandardError = $true
    $argsToPass = @('-headless','--validate','--output',$Directory,'--scene','CornellBox',
        '--width',"$width",'--height',"$height",'--settled-frames',"$frames",'--max-depth',"$depth",
        '--restir-enabled','0','--sample-mode','MIS')
    if ($null -ne $Ticks) { $argsToPass += @('--fluid-instance',$instanceName,'--fluid-ticks',"$Ticks") }
    foreach ($argument in $argsToPass) { $info.ArgumentList.Add($argument) }
    $process = [Diagnostics.Process]::new()
    $process.StartInfo = $info
    try {
        Require ($process.Start()) 'Could not start DXRPlayground.'
        $stdout = $process.StandardOutput.ReadToEndAsync()
        $stderr = $process.StandardError.ReadToEndAsync()
        $finished = $process.WaitForExit($TimeoutSeconds * 1000)
        if (!$finished) { $process.Kill(); $process.WaitForExit() }
        [IO.File]::WriteAllText("$Directory.stdout.txt", $stdout.GetAwaiter().GetResult())
        [IO.File]::WriteAllText("$Directory.stderr.txt", $stderr.GetAwaiter().GetResult())
        Require $finished "Fluid capture timed out after $TimeoutSeconds seconds. See $Directory.stderr.txt."
        Require ($process.ExitCode -eq 0) "Fluid capture exited $($process.ExitCode). See $Directory.stderr.txt and $Directory/error.json."
    } finally {
        $process.Dispose()
    }
}

function Read-FluidCapture([string]$Directory, $Ticks) {
    $manifest = Get-Content -LiteralPath (Join-Path $Directory 'manifest.json') -Raw | ConvertFrom-Json
    $output = $manifest.output
    $settled = $manifest.captures.settled
    Require ($manifest.status -eq 'complete' -and $manifest.scene.preset -eq 'CornellBox' -and
        !$manifest.scene.dummyFallback -and $manifest.scene.lightCount -eq 1) "Native Cornell scene missing or fell back in $Directory."
    Require ($manifest.width -eq $width -and $manifest.height -eq $height -and
        $manifest.settledFrames -eq $frames -and $settled.accumulatedFrames -eq $frames -and
        [Math]::Abs($settled.frameWeight * $frames - 1.0) -lt 0.0001 -and $settled.nonFiniteValues -eq 0) "Invalid image dimensions or accumulation in $Directory."
    Require ($manifest.effectiveConfig.sampleMode -eq 'MIS' -and $manifest.effectiveConfig.restirEnabled -eq $false -and
        $manifest.effectiveConfig.recursionDepthMax -eq $depth -and $manifest.effectiveConfig.seedIndex -eq 0 -and
        $output.format -eq 'rgba32f' -and $output.linear -eq $true -and $output.endianness -eq 'little' -and
        $output.rowOrder -eq 'top-left-first' -and $settled.file -eq 'settled.rgba32f') "Unexpected render settings or float layout in $Directory."

    $framePath = Join-Path $Directory $settled.file
    $image = [FluidFieldChecks]::ReadPacked($framePath, $width*$height, 4)
    $hashes = [ordered]@{ settled=(Get-FileHash -LiteralPath $framePath).Hash }
    $fluidPath = Join-Path $Directory 'fluid.json'
    if ($null -eq $Ticks) {
        Require (!(Test-Path -LiteralPath $fluidPath)) 'Disabled capture emitted fluid sidecar data.'
        return @{ image=$image; hashes=$hashes; manifest=$manifest }
    }
    $fluid = Get-Content -LiteralPath $fluidPath -Raw | ConvertFrom-Json
    Require ($fluid.instance -eq $instanceName -and $fluid.ticks -eq $Ticks -and
        $fluid.width -eq 64 -and $fluid.height -eq 64 -and
        [Math]::Abs([double]$fluid.dt - $dt) -lt 1e-8) "Fluid did not report the requested instance, tick count or grid in $Directory."
    $fields = [FluidFieldChecks+Fields]::new()
    foreach ($name in $fieldChannels.Keys) {
        $spec = $fluid.fields.$name
        $expected = $fieldChannels[$name]
        $validChannels = if ($expected -eq 2) { @(2,4) } else { @($expected) }
        Require ($spec.file -eq "fluid-$name.f32" -and $spec.channels -in $validChannels) "Unexpected packed field layout for '$name' in $Directory."
        $fieldPath = Join-Path $Directory $spec.file
        $fields.$name = if ($expected -eq 2) { [FluidFieldChecks]::ReadPair($fieldPath, $spec.channels) }
            else { [FluidFieldChecks]::ReadPacked($fieldPath, 64*64, $expected) }
        $hashes[$name] = (Get-FileHash -LiteralPath $fieldPath).Hash
    }
    return @{ image=$image; fields=$fields; hashes=$hashes; manifest=$manifest; fluid=$fluid }
}

function Test-FluidStep($Metrics, [bool]$OneStep) {
    @(
        if ($Metrics.PreProjectionDivergenceRms -lt $limits.minimumPreProjectionRms) { 'Projection input was too close to divergence-free to exercise correction.' }
        if ($Metrics.DivergenceRmsRatio -gt $limits.maximumProjectionRatio) { 'Projection did not reduce velocity divergence enough.' }
        if ($Metrics.VelocityDivergenceMaxError -gt $limits.divergenceMaxError) { 'Exported post-projection divergence differs from the periodic stencil on velocity.' }
        if ($Metrics.ProjectionIdentityMaxError -gt $limits.projectionIdentityMaxError) { 'Divergence before projection minus the pressure Laplacian does not match the projected field.' }
        if ($OneStep -and $Metrics.DyeDepartureMaxError -gt $limits.dyeDepartureMaxError) { 'Dye differs from the independent one-step periodic departure interpolation.' }
        if ($Metrics.DyeChangeRms -lt $limits.minimumDyeChangeRms) { 'Dye stayed at the seed field.' }
        if ($Metrics.DyeRangeOvershoot -gt $limits.dyeRangeOvershoot) { 'Dye exceeded the range of the seed and injection source values.' }
        if ($Metrics.DisplayMaxError -gt $limits.displayMaxError) { 'Display texture does not match the dye color mapping.' }
    )
}

function Get-DisplayByte([double]$Linear) {
    $v = [Math]::Clamp($Linear, 0.0, 1.0)
    [int][Math]::Round(255 * $(if ($v -le 0.0031308) { 12.92*$v } else { 1.055*[Math]::Pow($v,1/2.4)-0.055 }))
}

function Save-FluidPreview($Disabled, $Seed, $Advanced, [string]$Path) {
    $cropWidth = 156
    $cropHeight = 160
    $bitmap = [Drawing.Bitmap]::new($cropWidth*4, $cropHeight)
    $values = [int[]]::new(3)
    try {
        for ($panel=0; $panel -lt 4; $panel++) {
            for ($y=0; $y -lt $cropHeight; $y++) {
                for ($x=0; $x -lt $cropWidth; $x++) {
                    $pixel = (($y+10)*$width + $x+82)*4
                    for ($c=0; $c -lt 3; $c++) {
                        $idx = $pixel+$c
                        $linear = switch ($panel) {
                            0 { $Disabled[$idx] }
                            1 { $Seed[$idx] }
                            2 { $Advanced[$idx] }
                            3 { 8 * [Math]::Abs($Advanced[$idx]-$Seed[$idx]) }
                        }
                        $values[$c] = Get-DisplayByte $linear
                    }
                    $bitmap.SetPixel($panel*$cropWidth+$x, $y, [Drawing.Color]::FromArgb($values[0],$values[1],$values[2]))
                }
            }
        }
        $bitmap.Save($Path,[Drawing.Imaging.ImageFormat]::Png)
    } finally { $bitmap.Dispose() }
}

function Save-FluidHtml($Summary, [string]$Path) {
    $status = $Summary.status
    $step = $Summary.one
    $final = $Summary.sixteen
    $e = { param($n) '{0:E3}' -f $n }
    $p = { param($n) '{0:P2}' -f $n }
    $parity = if ($Summary.disabledParity) { "<p>Frozen pre-fluid comparison exact match $($Summary.disabledParity.exact).</p>" }
    $failures = ($Summary.failures | ForEach-Object { '<li>' + [Net.WebUtility]::HtmlEncode($_) + '</li>' }) -join ''
    @"
<!doctype html>
<html lang="en">
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>Fluid validation</title>
<style>
body{font:16px system-ui,sans-serif;max-width:760px;margin:32px auto;padding:0 16px}
figure{max-width:624px;margin:24px 0}img{width:100%;height:auto}
figcaption{display:grid;grid-template-columns:repeat(4,1fr);text-align:center;margin-bottom:8px}
table{border-collapse:collapse}th,td{padding:8px;text-align:left;border-bottom:1px solid #bbb}
</style>
<h1>Fluid validation</h1>
<p><strong>$status</strong> · Cornell back wall · Periodic 64 × 64 MAC grid</p>
<ul>$failures</ul>
<figure>
<figcaption><span>Fluid disabled</span><span>Seed</span><span>Tick 16</span><span>Absolute difference ×8</span></figcaption>
<img src="comparison.png" width="624" height="160" alt="Cornell box with disabled, seed, and evolved fluid material, then absolute difference between seed and tick 16">
</figure>
<table>
<thead><tr><th>Tick</th><th>Pre-projection divergence RMS</th><th>Post-projection divergence RMS</th><th>Remaining divergence</th><th>Dye change RMS</th></tr></thead>
<tbody>
<tr><th scope="row">1</th><td>$(& $e $step.PreProjectionDivergenceRms)</td><td>$(& $e $step.PostProjectionDivergenceRms)</td><td>$(& $p $step.DivergenceRmsRatio)</td><td>$(& $e $step.DyeChangeRms)</td></tr>
<tr><th scope="row">16</th><td>$(& $e $final.PreProjectionDivergenceRms)</td><td>$(& $e $final.PostProjectionDivergenceRms)</td><td>$(& $p $final.DivergenceRmsRatio)</td><td>$(& $e $final.DyeChangeRms)</td></tr>
</tbody>
</table>
<p>Tick 1 dye departure maximum absolute error $(& $e $step.DyeDepartureMaxError).</p>
<p>Rendered back-wall change from seed to tick 16 $(& $p $Summary.visible.evolved.WallNrmse) NRMSE.</p>
$parity
<p><a href="report.json">Numeric report, thresholds and fault controls (JSON)</a></p>
</html>
"@ | Set-Content -LiteralPath $Path -Encoding utf8
}

if (!$OutputDirectory) {
    $OutputDirectory = Join-Path (Split-Path $PSScriptRoot -Parent) ".validation/fluid-check/$([Guid]::NewGuid().ToString('N'))"
}
$OutputDirectory = [IO.Path]::GetFullPath($OutputDirectory)
Require (!(Test-Path -LiteralPath $OutputDirectory)) "Output directory already exists: $OutputDirectory"
[void][IO.Directory]::CreateDirectory($OutputDirectory)
$report = [ordered]@{
    schemaVersion=1; status='FAIL'; failures=@(); thresholds=$limits
    fixture=[ordered]@{ scene='CornellBox'; instance=$instanceName; cases=$cases; grid=@(64,64); dt=$dt
        captureSize=@($width,$height); captureFrames=$frames; captureMaxDepth=$depth; wallRectangle=@(140,60,40,20) }
}
try {
    if ($PSCmdlet.ParameterSetName -eq 'Capture') {
        $Executable = (Resolve-Path -LiteralPath $Executable).Path
        if (!$WorkingDirectory) { $WorkingDirectory = Split-Path $Executable -Parent }
        $WorkingDirectory = (Resolve-Path -LiteralPath $WorkingDirectory).Path
        $report['runtime'] = [ordered]@{ executableSha256=(Get-FileHash -LiteralPath $Executable).Hash
            shaderSourceSha256=(Get-DxrShaderSourceHashes $WorkingDirectory) }
        $CaptureDirectory = $OutputDirectory
        if ($BaselineExecutable) {
            $BaselineExecutable = (Resolve-Path -LiteralPath $BaselineExecutable).Path
            $baselineRuntime = Split-Path $BaselineExecutable -Parent
            $BaselineDirectory = Join-Path $OutputDirectory 'baseline-disabled'
            $report['baselineRuntime'] = [ordered]@{ executableSha256=(Get-FileHash -LiteralPath $BaselineExecutable).Hash
                shaderSourceSha256=(Get-DxrShaderSourceHashes $baselineRuntime) }
            Invoke-FluidCapture $BaselineDirectory $null $BaselineExecutable $baselineRuntime
        }
    }

    $captures = [ordered]@{}
    $report['captures'] = [ordered]@{}
    foreach ($name in $cases.Keys) {
        $caseDirectory = Join-Path $CaptureDirectory $name
        if ($PSCmdlet.ParameterSetName -eq 'Capture') { Invoke-FluidCapture $caseDirectory $cases[$name] }
        $capture = Read-FluidCapture $caseDirectory $cases[$name]
        $captures[$name] = $capture
        $report.captures[$name] = [ordered]@{ manifest=$capture.manifest; fluid=$capture.fluid; artifactSha256=$capture.hashes }
        $brightness = [FluidFieldChecks]::CompareImages($capture.image,$capture.image,$width,$height).CandidateMean
        if ($brightness -lt $limits.minimumRenderMean) { $report.failures += "$name render was black or unexpectedly dim (mean $brightness)." }
    }
    if ($BaselineDirectory) {
        $baseline = Read-FluidCapture $BaselineDirectory $null
        $same = $baseline.hashes.settled -eq $captures.disabled.hashes.settled
        $report['disabledParity'] = [ordered]@{ exact=$same; baselineArtifactSha256=$baseline.hashes.settled
            baselineManifest=$baseline.manifest
            metrics=[FluidFieldChecks]::CompareImages($baseline.image,$captures.disabled.image,$width,$height) }
        if (!$same) { $report.failures += 'Fluid-disabled frame differs from the frozen pre-fluid native capture.' }
    }
    $seed = $captures.seed.fields
    $one = $captures.one.fields
    $advanced = $captures.sixteen.fields
    $report['seed'] = [FluidFieldChecks]::CheckSeed($seed)
    if ($report.seed.SeedVelocityMaxError -gt $limits.seedMaxError) { $report.failures += 'Seed velocity differs from the analytic sinusoid.' }
    if ($report.seed.SeedDyeMaxError -gt $limits.seedMaxError) { $report.failures += 'Seed dye differs from the analytic pair of jets.' }
    if ($report.seed.SeedPressureMaxMagnitude -ne 0 -or $report.seed.SeedDivergenceMaxMagnitude -ne 0) { $report.failures += 'Seed pressure and divergence are not zero.' }
    if ($report.seed.DisplayMaxError -gt $limits.displayMaxError) { $report.failures += 'Seed display texture does not match the dye mapping.' }

    $report['one'] = [FluidFieldChecks]::CheckStep($seed, $one, $dt, $true)
    $report['sixteen'] = [FluidFieldChecks]::CheckStep($seed, $advanced, $dt, $false)
    $report.failures += @(Test-FluidStep $report.one $true | ForEach-Object { "Tick 1. $_" })
    $report.failures += @(Test-FluidStep $report.sixteen $false | ForEach-Object { "Tick 16. $_" })
    $different = @($captures.sixteen.hashes.Keys | Where-Object { $captures.sixteen.hashes[$_] -ne $captures.repeat.hashes[$_] })
    $report['repeatMismatches'] = $different
    if ($different.Count) { $report.failures += "Identical 16-tick runs differed in $($different -join ', ')." }

    $report['visible'] = [ordered]@{
        enabled = [FluidFieldChecks]::CompareImages($captures.disabled.image, $captures.seed.image, $width, $height)
        evolved = [FluidFieldChecks]::CompareImages($captures.seed.image, $captures.sixteen.image, $width, $height)
    }
    if ($report.visible.enabled.WallNrmse -lt $limits.minimumWallNrmse) { $report.failures += 'Enabling fluid did not change the visible Cornell back wall.' }
    if ($report.visible.evolved.WallNrmse -lt $limits.minimumWallNrmse) { $report.failures += 'Advancing fluid did not change the visible Cornell back wall.' }

    $bypass = [FluidFieldChecks]::BypassProjection($one)
    $bypassMetrics = [FluidFieldChecks]::CheckStep($seed, $bypass, $dt, $true)
    $frozen = [FluidFieldChecks+Fields]::new()
    $frozen.Velocity = $one.Velocity
    $frozen.Pressure = $one.Pressure
    $frozen.Divergence = $one.Divergence
    $frozen.Dye = $seed.Dye
    $frozen.Display = $seed.Display
    $frozenDyeMetrics = [FluidFieldChecks]::CheckStep($seed, $frozen, $dt, $true)
    $frozenFrame = [FluidFieldChecks]::CompareImages($captures.seed.image, $captures.seed.image, $width, $height)
    $report['faultControls'] = [ordered]@{
        projectionBypassed=$bypassMetrics; dyeFrozen=$frozenDyeMetrics; renderFrozen=$frozenFrame
        detectedProjectionBypass=($bypassMetrics.DivergenceRmsRatio -gt $limits.maximumProjectionRatio)
        detectedFrozenDye=($frozenDyeMetrics.DyeDepartureMaxError -gt $limits.dyeDepartureMaxError)
        detectedFrozenRender=($frozenFrame.WallNrmse -lt $limits.minimumWallNrmse)
    }
    if (!$report.faultControls.detectedProjectionBypass -or !$report.faultControls.detectedFrozenDye -or
        !$report.faultControls.detectedFrozenRender) { $report.failures += 'A fault control escaped its expected threshold.' }

    Save-FluidPreview $captures.disabled.image $captures.seed.image $captures.sixteen.image (Join-Path $OutputDirectory 'comparison.png')
    if (!$report.failures.Count) { $report.status = 'PASS' }
    Save-FluidHtml $report (Join-Path $OutputDirectory 'report.html')
} catch {
    $report.status = 'FAIL'
    $report.failures += $_.Exception.Message
    throw
} finally {
    $reportPath = Join-Path $OutputDirectory 'report.json'
    Save-Json $report $reportPath
    Write-Host "Fluid $($report.status). Report at $reportPath"
}
if ($report.failures.Count) { throw ($report.failures -join [Environment]::NewLine) }
