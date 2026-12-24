[CmdletBinding(DefaultParameterSetName='Fixed')]
param(
    [Parameter(Mandatory)][string]$Executable,
    [Parameter(Mandatory)][string]$OutputDirectory,
    [ValidateRange(8, 4096)][int]$Width = 128,
    [ValidateRange(8, 4096)][int]$Height = 72,
    [Parameter(ParameterSetName='Fixed')][ValidateRange(0.0, 0.9999999)][double]$CameraX = 0.375,
    [Parameter(ParameterSetName='Fixed')][ValidateRange(0.0, 0.9999999)][double]$CameraY = 0.4375,
    [Parameter(ParameterSetName='Fixed')][ValidateRange(0.0, 0.9999999)][double]$EmitterU = 0.3125,
    [Parameter(ParameterSetName='Fixed')][ValidateRange(0.0, 0.9999999)][double]$EmitterV = 0.6875,
    [Parameter(ParameterSetName='Fixed')]
    [ValidateSet('ray','position','emission','direct','combined','estimated','shadowed','direction','pdf','mask','normal','visibility')][string[]]$Layer,
    [Parameter(Mandatory,ParameterSetName='Stratified')][switch]$CameraStratified16x16,
    [ValidateRange(5, 600)][int]$TimeoutSeconds = 240,
    [switch]$PrepareOnly
)

$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$Executable = (Resolve-Path -LiteralPath $Executable).Path
$OutputDirectory = [IO.Path]::GetFullPath($OutputDirectory)
if (Test-Path -LiteralPath $OutputDirectory) { throw "Choose a new output directory: $OutputDirectory" }

function Replace-Once([string]$source, [string]$before, [string]$after) {
    if ($source.Split(@($before), [StringSplitOptions]::None).Length -ne 2) {
        throw "Expected the probe insertion point exactly once: $before"
    }
    return $source.Replace($before, $after)
}

function Float-Literal([double]$value) {
    return $value.ToString('F9', [Globalization.CultureInfo]::InvariantCulture)
}

function Invoke-CornellCapture([string]$capture, [int]$height, [int]$frames, [int]$depth, [string]$sampleMode, [int]$seed) {
    $start = [Diagnostics.ProcessStartInfo]::new($Executable)
    $start.WorkingDirectory = $shadow
    $start.UseShellExecute = $false
    $start.CreateNoWindow = $true
    $start.RedirectStandardOutput = $true
    $start.RedirectStandardError = $true
    foreach ($argument in @('-headless','--validate','--scene','CornellBox','--output',$capture,
        '--width',"$Width",'--height',"$height",'--max-depth',"$depth",'--settled-frames',"$frames",
        '--sample-mode',$sampleMode,'--restir-enabled','0','--seed-index',"$seed")) {
        $start.ArgumentList.Add($argument)
    }

    $process = [Diagnostics.Process]::Start($start)
    try {
        $stdout = $process.StandardOutput.ReadToEndAsync()
        $stderr = $process.StandardError.ReadToEndAsync()
        if (!$process.WaitForExit($TimeoutSeconds * 1000)) {
            $process.Kill()
            throw 'Cornell sample capture timed out'
        }
        $stdout.GetAwaiter().GetResult() | Set-Content -LiteralPath "$capture.stdout.txt" -Encoding utf8
        $stderr.GetAwaiter().GetResult() | Set-Content -LiteralPath "$capture.stderr.txt" -Encoding utf8
        if ($process.ExitCode) {
            $errorLog = Join-Path $capture 'error.txt'
            $detail = if (Test-Path -LiteralPath $errorLog) { Get-Content -LiteralPath $errorLog -Raw } else { "See $capture.stderr.txt." }
            throw "Cornell sample capture exited $($process.ExitCode). $detail"
        }
    } finally {
        $process.Dispose()
    }

    $manifest = Get-Content -LiteralPath (Join-Path $capture 'manifest.json') -Raw | ConvertFrom-Json
    if ($manifest.status -ne 'complete' -or $manifest.scene.dummyFallback -or $manifest.scene.lightCount -ne 1 -or
        $manifest.width -ne $Width -or $manifest.height -ne $height -or
        $manifest.effectiveConfig.seedIndex -ne $seed -or $manifest.effectiveConfig.sampleMode -ne $sampleMode -or
        $manifest.effectiveConfig.recursionDepthMax -ne $depth -or $manifest.effectiveConfig.restirEnabled -or
        $manifest.captures.settled.accumulatedFrames -ne $frames -or $manifest.captures.settled.nonFiniteValues -ne 0) {
        throw 'The Cornell capture did not match the requested scene, sampling settings, or frame count.'
    }
}

$source = Join-Path $repo 'Shader/Renderer/RayQuery.hpp'
$sourceText = [IO.File]::ReadAllText($source)
$shader = $sourceText.Replace("`r`n", "`n")
$jitter = 'case OffsetMode::Random:' + "`t" + 'screen_coords' + "`t" + '+= float2(RandomFloat01(random_state), RandomFloat01(random_state)); break;'
$settings = [ordered]@{}

if ($CameraStratified16x16) {
    if (!$PSBoundParameters.ContainsKey('Width')) { $Width = 480 }
    if (!$PSBoundParameters.ContainsKey('Height')) { $Height = 270 }
    # The Wang hash mutates only the local pixel index. The path still advances its RNG twice here.
    $stratifiedJitter = @'
	case OffsetMode::Random:
	{
		float2 jitter = float2(RandomFloat01(random_state), RandomFloat01(random_state));
		uint pixel_index = ioPixelContext.mPixelIndex.x + ioPixelContext.mPixelIndex.y * ioPixelContext.mPixelTotal.x;
		uint stratum = (mConstants.mCurrentFrameIndex + (wang_hash(pixel_index) >> 24)) & 255u;
		screen_coords += (float2(stratum & 15u, stratum >> 4) + jitter) * (1.0 / 16.0);
		break;
	}
'@
    $shader = Replace-Once $shader ("`t" + $jitter) $stratifiedJitter.Replace("`r`n", "`n")
    if ($sourceText.Contains("`r`n")) { $shader = $shader.Replace("`n", "`r`n") }
    $settings = [ordered]@{
        cameraSampling = 'Stratified16x16'; samplesPerPixel = 256; seeds = @(0, 1)
        initialPixelIndex = 'x + y * filmWidth'
        phase = 'wang_hash(initialPixelIndex) >> 24'
        stratumIndex = '(frameIndex + phase) & 255'
        subpixelOffset = '((stratumIndex & 15, stratumIndex >> 4) + two existing Wang jitter draws) / 16'
    }
} else {
    $layers = [ordered]@{
        ray = 0; position = 1; emission = 2; direct = 3; combined = 4; estimated = 5
        shadowed = 6; direction = 7; pdf = 8; mask = 9; normal = 10; visibility = 11
    }
    if (!$Layer) { $Layer = @($layers.Keys) }
    if (@($Layer | Select-Object -Unique).Count -ne $Layer.Count) { throw 'Probe layers must be unique.' }
    $packedHeight = $Height * $Layer.Count
    if ($packedHeight -gt 4096) { throw 'The packed film exceeds 4096 rows. Request fewer layers per capture.' }

    $include = '#include "Validation/DirectLightingReference.h"'
    $defines = @(
        '#define CORNELL_CAMERA_X ' + (Float-Literal $CameraX)
        '#define CORNELL_CAMERA_Y ' + (Float-Literal $CameraY)
        '#define CORNELL_EMITTER_U ' + (Float-Literal $EmitterU)
        '#define CORNELL_EMITTER_V ' + (Float-Literal $EmitterV)
        "#define CORNELL_FILM_HEIGHT $Height"
        "#define CORNELL_LAYER_COUNT $($Layer.Count)"
        '#define CORNELL_LAYERS ' + (($Layer | ForEach-Object { $layers[$_] }) -join ', ')
        '#include "Validation/CornellSamples.h"'
    )
    $shader = Replace-Once $shader $include ($include + "`n" + ($defines -join "`n"))
    $fixedJitter = @'
	case OffsetMode::Random:
		// The horizontal FOV is fixed, so the centered rows of the taller film
		// see the same rays as the requested film.
		screen_coords.y = float(ioPixelContext.mPixelIndex.y % kCornellFilmHeight) + 0.5 * (screen_size.y - kCornellFilmHeight);
		screen_coords += kCornellCameraSample;
		break;
'@
    $shader = Replace-Once $shader $jitter $fixedJitter.Replace("`r`n", "`n")
    $trace = "`t`tTraceVisualRay(query, ray);"
    $traceProbe = @'
		if (ioPixelContext.mReservoirUse)
		{
			uint layer = ioPixelContext.mPixelIndex.y / kCornellFilmHeight;
			if (layer < CORNELL_LAYER_COUNT && ioPixelContext.mPixelIndex.x < ioPixelContext.mPixelTotal.x)
				ScreenColorUAV[ioPixelContext.mPixelIndex.xy] = CornellSample(ray, query, path_context, kCornellLayers[layer]);
			return;
		}
'@
    $shader = Replace-Once $shader $trace ($trace + "`n" + $traceProbe.Replace("`r`n", "`n"))
    $settings = [ordered]@{
        cameraSampling = 'Fixed'; packedHeight = $packedHeight; cameraOffset = @($CameraX, $CameraY); emitterUv = @($EmitterU, $EmitterV)
        layers = @($Layer); maskChannels = @('hit','emitter','visible')
        pdfChannels = @('lightSolidAngle','bsdf','lightArea','signedCosine')
        visibilityChannels = @('stock','closest','segment','hitT')
        probeSha256 = (Get-FileHash -LiteralPath (Join-Path $repo 'Shader/Validation/CornellSamples.h')).Hash
    }
}

$shadow = Join-Path $OutputDirectory 'shader-run'
[void][IO.Directory]::CreateDirectory($shadow)
Copy-Item -LiteralPath (Join-Path $repo 'Shader') -Destination (Join-Path $shadow 'Shader') -Recurse
$agility = Join-Path ([IO.Path]::GetDirectoryName($Executable)) 'D3D12'
if (Test-Path -LiteralPath $agility -PathType Container) {
    Copy-Item -LiteralPath $agility -Destination (Join-Path $shadow 'D3D12') -Recurse
}
[void](New-Item -ItemType Junction -Path (Join-Path $shadow 'Asset') -Target (Join-Path $repo 'Asset'))
$shadowSource = Join-Path $shadow 'Shader/Renderer/RayQuery.hpp'
[IO.File]::WriteAllText($shadowSource, $shader, [Text.UTF8Encoding]::new($false))

$fixture = Join-Path $repo 'Asset/Comparison/benedikt-bitterli/cornell-box/scene_v3.xml'
$settings += [ordered]@{
    fixture = $fixture; fixtureSha256 = (Get-FileHash -LiteralPath $fixture).Hash
    executableSha256 = (Get-FileHash -LiteralPath $Executable).Hash
    rayQuerySha256 = (Get-FileHash -LiteralPath $source).Hash
    patchedShaderSha256 = (Get-FileHash -LiteralPath $shadowSource).Hash
    width = $Width; height = $Height
}
$settings | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath (Join-Path $OutputDirectory 'probe.json') -Encoding utf8
if ($PrepareOnly) { return }

if ($CameraStratified16x16) {
    foreach ($seed in 0, 1) {
        $capture = Join-Path $OutputDirectory "stratified-seed-$seed"
        Invoke-CornellCapture $capture $Height 256 65 'MIS' $seed
        [ordered]@{ schemaVersion = 1; cameraSampling = 'Stratified16x16'; seedIndex = $seed; shaderSha256 = $settings.patchedShaderSha256 } |
            ConvertTo-Json | Set-Content -LiteralPath (Join-Path $capture 'camera-sampling.json') -Encoding utf8
    }
    Write-Host "Captured two 256-spp stratified-camera diagnostics to $OutputDirectory"
    return
}

$capture = Join-Path $OutputDirectory 'packed'
Invoke-CornellCapture $capture $packedHeight 2 1 'Light' 0
$firstHash = (Get-FileHash -LiteralPath (Join-Path $capture 'first.rgba32f')).Hash
$settledHash = (Get-FileHash -LiteralPath (Join-Path $capture 'settled.rgba32f')).Hash
if ($firstHash -ne $settledHash) { throw 'Fixed-input sample layers differ across frames.' }

$bytes = [IO.File]::ReadAllBytes((Join-Path $capture 'settled.rgba32f'))
$layerSize = $Width * $Height * 16
if ($bytes.Length -ne $Layer.Count * $layerSize) { throw 'Unexpected packed RGBA32F size.' }
for ($index = 0; $index -lt $Layer.Count; $index++) {
    $layerOutput = Join-Path $OutputDirectory $Layer[$index]
    [void][IO.Directory]::CreateDirectory($layerOutput)
    $layerBytes = [byte[]]::new($layerSize)
    [Buffer]::BlockCopy($bytes, $index * $layerSize, $layerBytes, 0, $layerSize)
    [IO.File]::WriteAllBytes((Join-Path $layerOutput 'settled.rgba32f'), $layerBytes)
}
Write-Host "Captured $($Layer.Count) Cornell layers to $OutputDirectory"
