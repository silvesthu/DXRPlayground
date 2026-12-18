<#
.SYNOPSIS
Compares the native DXR path tracer with the bundled Mitsuba 3.2.0 Cornell render.

.EXAMPLE
pwsh -File Misc/TestMitsubaCornell.ps1 -Executable build-cmake/Debug/DXRPlayground.exe

.EXAMPLE
pwsh -File Misc/TestMitsubaCornell.ps1 -CaptureDirectory path/seed-0 -RepeatDirectory path/seed-1
#>
[CmdletBinding(DefaultParameterSetName='Capture')]
param(
    [Parameter(Mandatory, ParameterSetName='Capture')][string]$Executable,
    [Parameter(ParameterSetName='Capture')][string]$WorkingDirectory,
    [Parameter(Mandatory, ParameterSetName='Analyze')][string]$CaptureDirectory,
    [Parameter(Mandatory, ParameterSetName='Analyze')][string]$RepeatDirectory,
    [ValidateRange(256,4096)][int]$SettledFrames = 256,
    [ValidateRange(1,3600)][int]$TimeoutSeconds = 900,
    [string]$FFmpeg,
    [string]$OutputDirectory
)

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'ShaderSourceProvenance.ps1')
$repo = Split-Path $PSScriptRoot -Parent
$scenePath = 'Asset/Comparison/benedikt-bitterli/cornell-box/scene_v3.xml'
$referencePath = [IO.Path]::ChangeExtension((Join-Path $repo $scenePath), '.exr')
$sceneHash = 'E820C28A4A4B5E7A8B34038F5E5BA02BC63D94B74CCEA2C31C4E998688B3D1D6'
$referenceHash = '8C9050631D241B11C233A3A176E614EFBDAAC5FADB25D56FB561C3A7A4FD555A'
$width = 480
$height = 270
$depth = 65
$limits = [ordered]@{ globalRgbBias=0.02; coarseRgbNrmse=0.05; backWallRgbBias=0.03 }

function Require([bool]$Condition, [string]$Message) {
    if (!$Condition) { throw $Message }
}

function Get-Sha256([string]$Path) {
    (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash
}

function Invoke-CornellCapture([string]$Directory, [int]$Seed) {
    $info = [Diagnostics.ProcessStartInfo]::new()
    $info.FileName = $Executable
    $info.WorkingDirectory = $WorkingDirectory
    $info.UseShellExecute = $false
    $info.CreateNoWindow = $true
    $info.RedirectStandardOutput = $true
    $info.RedirectStandardError = $true
    $info.Arguments = "-headless --validate --output ""$Directory"" --scene CornellBox --width $width --height $height --max-depth $depth --settled-frames $SettledFrames --restir-enabled 0 --sample-mode MIS --seed-index $Seed"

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
        Require $finished "Capture seed $Seed timed out after $TimeoutSeconds seconds."
        Require ($process.ExitCode -eq 0) "Capture seed $Seed exited $($process.ExitCode). See $Directory.stderr.txt and $Directory/error.json."
    } finally {
        $process.Dispose()
    }
}

function Read-CornellCapture([string]$Directory, [int]$Seed) {
    $manifest = Get-Content -LiteralPath (Join-Path $Directory 'manifest.json') -Raw | ConvertFrom-Json
    $config = $manifest.effectiveConfig
    $output = $manifest.output
    $settled = $manifest.captures.settled
    Require ($manifest.status -eq 'complete' -and $manifest.scene.preset -eq 'CornellBox' -and
        !$manifest.scene.dummyFallback -and $manifest.scene.lightCount -eq 1) "Capture seed $Seed did not render the expected scene."
    Require ($manifest.width -eq $width -and $manifest.height -eq $height -and
        $manifest.settledFrames -eq $SettledFrames -and $settled.accumulatedFrames -eq $SettledFrames -and
        [Math]::Abs($settled.frameWeight * $SettledFrames - 1.0) -lt 0.0001 -and $settled.nonFiniteValues -eq 0) "Capture seed $Seed has invalid dimensions or accumulation."
    Require ($config.sampleMode -eq 'MIS' -and $config.accumulationMode -eq 'Average' -and
        $config.restirEnabled -eq $false -and $config.directReference -eq $false -and
        $config.recursionDepthMax -eq $depth -and $config.seedIndex -eq $Seed) "Capture seed $Seed used unexpected renderer settings."
    Require ($output.format -eq 'rgba32f' -and $output.linear -eq $true -and
        ($output.channels -join ',') -eq 'R,G,B,A' -and $output.endianness -eq 'little' -and
        $output.rowOrder -eq 'top-left-first' -and $settled.file -eq 'settled.rgba32f') "Capture seed $Seed did not produce linear RGBA32F."
    # For this emissive-only fixture, the preset's 10000 boost cancels the 0.0001 shader pre-exposure.
    Require ([Math]::Abs([double]$config.emissionBoost * [double]$output.preExposure - 1.0) -lt 0.00001) "Capture seed $Seed does not have the reference's unit radiometric gain."
    $manifest
}

function Get-Score($Metrics) {
    $failures = @(
        if ($Metrics.MaxGlobalRgbBias -gt $limits.globalRgbBias) { 'global RGB bias' }
        if ($Metrics.CoarseRgbNrmse -gt $limits.coarseRgbNrmse) { 'coarse RGB NRMSE' }
        if ($Metrics.MaxBackWallRgbBias -gt $limits.backWallRgbBias) { 'diffuse back-wall RGB bias' }
    )
    [ordered]@{ status=if ($failures.Count) { 'FAIL' } else { 'PASS' }; failures=$failures; metrics=$Metrics }
}

function Write-CornellHtml($Summary, [string]$Path) {
    $rows = foreach ($label in @('DXR seed 0','DXR seed 1','Between seeds','Acceptance limit')) {
        $values = switch ($label) {
            'DXR seed 0' { $m = $Summary.seed0.metrics; $m.MaxGlobalRgbBias; $m.CoarseRgbNrmse; $m.MaxBackWallRgbBias }
            'DXR seed 1' { $m = $Summary.seed1.metrics; $m.MaxGlobalRgbBias; $m.CoarseRgbNrmse; $m.MaxBackWallRgbBias }
            'Between seeds' { $m = $Summary.betweenSeeds; $m.MaxGlobalRgbBias; $m.CoarseRgbNrmse; $m.MaxBackWallRgbBias }
            'Acceptance limit' { $limits.Values }
        }
        $cells = ($values | ForEach-Object { '<td>{0:P3}</td>' -f $_ }) -join ''
        "<tr><th scope='row'>$label</th>$cells</tr>"
    }
    @"
<!doctype html>
<html lang="en">
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>Mitsuba Cornell reference comparison</title>
<style>
body{font:16px system-ui,sans-serif;max-width:760px;margin:32px auto;padding:0 16px}
figure{max-width:696px;margin:24px 0}img{display:block;width:100%;height:auto}
figcaption{display:grid;grid-template-columns:repeat(3,1fr);text-align:center;margin-bottom:8px}
table{border-collapse:collapse}th,td{padding:8px;text-align:left;border-bottom:1px solid #bbb}
</style>
<h1>Mitsuba Cornell reference comparison</h1>
<p><strong>$($Summary.status)</strong> · $SettledFrames frames per seed · 480 × 270 linear RGB</p>
<figure>
<figcaption><span>Mitsuba 3.2.0</span><span>DXR seed 0</span><span>Absolute difference ×4</span></figcaption>
<img src="comparison.png" width="696" height="238" alt="Cornell box, candidate, and absolute-error image shown at matched scale, cropped for display">
</figure>
<table>
<thead><tr><th>Comparison</th><th>Maximum RGB bias</th><th>Coarse RGB NRMSE</th><th>Diffuse back-wall bias</th></tr></thead>
<tbody>
$($rows -join [Environment]::NewLine)
</tbody>
</table>
<p><a href="report.json">Numeric report, capture settings and negative controls (JSON)</a></p>
</html>
"@ | Set-Content -LiteralPath $Path -Encoding utf8
}

Add-Type -TypeDefinition @'
using System;
using System.IO;

public static class MitsubaCornellComparison
{
    private const int Width = 480, Height = 270, Scale = 4, TileSize = 30;
    private const int Columns = Width / TileSize, Rows = Height / TileSize;

    public sealed class Tile
    {
        public int X { get; set; }
        public int Y { get; set; }
        public double[] ReferenceRgb { get; set; }
        public double[] SignedRgbError { get; set; }
    }

    public sealed class Metrics
    {
        public double[] ReferenceRgbMean { get; set; }
        public double[] CandidateRgbMean { get; set; }
        public double[] GlobalRgbBias { get; set; }
        public double MaxGlobalRgbBias { get; set; }
        public double CoarseRgbNrmse { get; set; }
        public double[] BackWallRgbBias { get; set; }
        public double MaxBackWallRgbBias { get; set; }
        public Tile[] Tiles { get; set; }
    }

    private static float[] ReadFloats(string path, int count)
    {
        byte[] bytes = File.ReadAllBytes(path);
        if (bytes.Length != count * sizeof(float) || !BitConverter.IsLittleEndian)
            throw new InvalidDataException("Unexpected float layout in " + path);
        var values = new float[count];
        Buffer.BlockCopy(bytes, 0, values, 0, bytes.Length);
        return values;
    }

    public static double[] ReadReference(string path)
    {
        int sourceWidth = Width * Scale, pixels = sourceWidth * Height * Scale;
        float[] data = ReadFloats(path, pixels * 3);
        var rgb = new double[Width * Height * 3];
        for (int y = 0; y < Height; y++)
        for (int x = 0; x < Width; x++)
        for (int c = 0; c < 3; c++)
        {
            // FFmpeg's gbrpf32le layout is planar G, B, R. EXR origin is top left.
            int plane = c == 0 ? 2 : c - 1;
            double sum = 0;
            for (int dy = 0; dy < Scale; dy++)
            for (int dx = 0; dx < Scale; dx++)
                sum += data[plane * pixels + (y * Scale + dy) * sourceWidth + x * Scale + dx];
            rgb[(y * Width + x) * 3 + c] = sum / (Scale * Scale);
        }
        return rgb;
    }

    public static double[] ReadCandidate(string path)
    {
        float[] data = ReadFloats(path, Width * Height * 4);
        var rgb = new double[Width * Height * 3];
        for (int pixel = 0; pixel < Width * Height; pixel++)
        for (int c = 0; c < 3; c++)
            rgb[pixel * 3 + c] = data[pixel * 4 + c];
        return rgb;
    }

    public static Metrics Compare(double[] reference, double[] candidate, double gain, bool mirror)
    {
        var referenceSum = new double[3];
        var candidateSum = new double[3];
        var wallReference = new double[3];
        var wallCandidate = new double[3];
        var tiles = new Tile[Columns * Rows];
        for (int i = 0; i < tiles.Length; i++)
            tiles[i] = new Tile { X = i % Columns * TileSize, Y = i / Columns * TileSize,
                                  ReferenceRgb = new double[3], SignedRgbError = new double[3] };

        for (int y = 0; y < Height; y++)
        for (int x = 0; x < Width; x++)
        {
            Tile tile = tiles[y / TileSize * Columns + x / TileSize];
            // Diffuse-only upper back wall, above both blocks and below the ceiling/light.
            bool wall = x >= 210 && x < 270 && y >= 90 && y < 120;
            int candidateX = mirror ? Width - 1 - x : x;
            for (int c = 0; c < 3; c++)
            {
                double a = reference[(y * Width + x) * 3 + c];
                double b = candidate[(y * Width + candidateX) * 3 + c] * gain;
                if (double.IsNaN(a) || double.IsNaN(b) || double.IsInfinity(a) || double.IsInfinity(b))
                    throw new InvalidDataException("Nonfinite radiance in comparison.");
                referenceSum[c] += a;
                candidateSum[c] += b;
                tile.ReferenceRgb[c] += a;
                tile.SignedRgbError[c] += b - a;
                if (wall) { wallReference[c] += a; wallCandidate[c] += b; }
            }
        }

        double coarseEnergy = 0, coarseError = 0;
        foreach (Tile tile in tiles)
        for (int c = 0; c < 3; c++)
        {
            tile.ReferenceRgb[c] /= TileSize * TileSize;
            tile.SignedRgbError[c] /= TileSize * TileSize;
            coarseEnergy += tile.ReferenceRgb[c] * tile.ReferenceRgb[c];
            coarseError += tile.SignedRgbError[c] * tile.SignedRgbError[c];
        }

        var metrics = new Metrics {
            ReferenceRgbMean = new double[3], CandidateRgbMean = new double[3],
            GlobalRgbBias = new double[3], BackWallRgbBias = new double[3],
            CoarseRgbNrmse = Math.Sqrt(coarseError / coarseEnergy), Tiles = tiles
        };
        for (int c = 0; c < 3; c++)
        {
            if (referenceSum[c] <= 0 || wallReference[c] <= 0)
                throw new InvalidDataException("Reference is dark in the full frame or back-wall region.");
            metrics.ReferenceRgbMean[c] = referenceSum[c] / (Width * Height);
            metrics.CandidateRgbMean[c] = candidateSum[c] / (Width * Height);
            metrics.GlobalRgbBias[c] = candidateSum[c] / referenceSum[c] - 1;
            metrics.BackWallRgbBias[c] = wallCandidate[c] / wallReference[c] - 1;
            metrics.MaxGlobalRgbBias = Math.Max(metrics.MaxGlobalRgbBias, Math.Abs(metrics.GlobalRgbBias[c]));
            metrics.MaxBackWallRgbBias = Math.Max(metrics.MaxBackWallRgbBias, Math.Abs(metrics.BackWallRgbBias[c]));
        }
        return metrics;
    }

    private static byte Display(double linear)
    {
        double bounded = Math.Min(1, Math.Max(0, linear));
        double encoded = bounded <= 0.0031308 ? bounded * 12.92 : 1.055 * Math.Pow(bounded, 1 / 2.4) - 0.055;
        return (byte)Math.Round(encoded * 255);
    }

    public static void WritePreview(string path, double[] reference, double[] candidate)
    {
        using (var file = File.Create(path))
        {
            // Crop the black margins for legibility. The numerical comparison uses the full frame.
            const int cropX = 124, cropY = 16, cropWidth = 232, cropHeight = 238;
            byte[] header = System.Text.Encoding.ASCII.GetBytes("P6\n" + (cropWidth * 3) + " " + cropHeight + "\n255\n");
            file.Write(header, 0, header.Length);
            int panelStride = cropWidth * 3;
            var row = new byte[panelStride * 3];
            for (int y = cropY; y < cropY + cropHeight; y++)
            {
                for (int i = 0; i < panelStride; i++)
                {
                    int index = (y * Width + cropX) * 3 + i;
                    row[i] = Display(reference[index]);
                    row[i + panelStride] = Display(candidate[index]);
                    row[i + panelStride * 2] = Display(4 * Math.Abs(candidate[index] - reference[index]));
                }
                file.Write(row, 0, row.Length);
            }
        }
    }
}
'@

Require ((Get-Sha256 (Join-Path $repo $scenePath)) -eq $sceneHash) 'Cornell XML differs from the pinned Mitsuba scene.'
Require ((Get-Sha256 $referencePath) -eq $referenceHash) 'Cornell EXR differs from the pinned Mitsuba reference.'
if (!$FFmpeg) { $FFmpeg = (Get-Command ffmpeg -CommandType Application).Source }
if (!$OutputDirectory) { $OutputDirectory = Join-Path $repo ".validation/mitsuba-cornell/$([DateTime]::UtcNow.ToString('yyyyMMdd-HHmmss'))-$([Guid]::NewGuid().ToString('N').Substring(0,8))" }
$OutputDirectory = [IO.Path]::GetFullPath($OutputDirectory)
Require (!(Test-Path -LiteralPath $OutputDirectory)) "Output directory already exists: $OutputDirectory"
[void][IO.Directory]::CreateDirectory($OutputDirectory)

$report = [ordered]@{
    schemaVersion=1; status='FAIL'
    reference=[ordered]@{ engine='Mitsuba 3.2.0'; sha256=$referenceHash; xmlSha256=$sceneHash; nativeWidth=1920; nativeHeight=1080; file=[IO.Path]::ChangeExtension($scenePath,'.exr') }
    comparison=[ordered]@{ width=$width; height=$height; framesPerSeed=$SettledFrames; maxDepth=$depth; seeds=@(0,1); radiometricGain=1; tileSize=30; diffuseBackWall=@(210,90,60,30); thresholds=$limits }
    preview=[ordered]@{ file='comparison.png'; html='report.html'; crop=@(124,16,232,238); panels=@('Mitsuba','DXR seed 0','4x absolute linear RGB error'); transfer='sRGB applied to clipped linear values for display only' }
}
try {
    $decoded = Join-Path $OutputDirectory 'reference.gbrpf32le'
    & $FFmpeg -v error -nostdin -i $referencePath -frames:v 1 -c:v rawvideo -pix_fmt gbrpf32le -f rawvideo $decoded
    Require ($LASTEXITCODE -eq 0) 'FFmpeg could not decode the reference EXR.'
    $reference = [MitsubaCornellComparison]::ReadReference($decoded)
    Remove-Item -LiteralPath $decoded

    if ($PSCmdlet.ParameterSetName -eq 'Capture') {
        $Executable = (Resolve-Path -LiteralPath $Executable).Path
        if (!$WorkingDirectory) { $WorkingDirectory = Split-Path $Executable -Parent }
        $WorkingDirectory = (Resolve-Path -LiteralPath $WorkingDirectory).Path
        Require ((Get-Sha256 (Join-Path $WorkingDirectory $scenePath)) -eq $sceneHash) 'Runtime uses a different Cornell XML.'
        $report['runtime'] = [ordered]@{ executableSha256=(Get-Sha256 $Executable); shaderSourceSha256=(Get-DxrShaderSourceHashes $WorkingDirectory) }
        $CaptureDirectory = Join-Path $OutputDirectory 'seed-0'
        $RepeatDirectory = Join-Path $OutputDirectory 'seed-1'
        Invoke-CornellCapture $CaptureDirectory 0
        Invoke-CornellCapture $RepeatDirectory 1
    }

    $report['seed0Manifest'] = Read-CornellCapture $CaptureDirectory 0
    $report['seed1Manifest'] = Read-CornellCapture $RepeatDirectory 1
    $a = [MitsubaCornellComparison]::ReadCandidate((Join-Path $CaptureDirectory 'settled.rgba32f'))
    $b = [MitsubaCornellComparison]::ReadCandidate((Join-Path $RepeatDirectory 'settled.rgba32f'))
    $report['seed0'] = Get-Score ([MitsubaCornellComparison]::Compare($reference, $a, 1, $false))
    $report['seed1'] = Get-Score ([MitsubaCornellComparison]::Compare($reference, $b, 1, $false))
    $report['betweenSeeds'] = [MitsubaCornellComparison]::Compare($a, $b, 1, $false)
    # Perturb the reference itself to isolate sensitivity even if DXR is outside the limits.
    $darkened = Get-Score ([MitsubaCornellComparison]::Compare($reference, $reference, 0.95, $false))
    $mirrored = Get-Score ([MitsubaCornellComparison]::Compare($reference, $reference, 1, $true))
    $report['negativeControls'] = [ordered]@{ darkenedFivePercent=$darkened; horizontalMirror=$mirrored }

    $preview = Join-Path $OutputDirectory 'comparison.ppm'
    [MitsubaCornellComparison]::WritePreview($preview, $reference, $a)
    & $FFmpeg -v error -nostdin -i $preview -frames:v 1 (Join-Path $OutputDirectory 'comparison.png')
    Require ($LASTEXITCODE -eq 0) 'FFmpeg could not encode the comparison preview.'
    Remove-Item -LiteralPath $preview
    Require ('global RGB bias' -in $darkened.failures -and 'coarse RGB NRMSE' -in $mirrored.failures -and
        'global RGB bias' -notin $mirrored.failures) 'The negative controls did not exercise the expected checks.'
    if ($report.seed0.status -eq 'PASS' -and $report.seed1.status -eq 'PASS') { $report.status = 'PASS' }
    Write-CornellHtml $report (Join-Path $OutputDirectory 'report.html')
} catch {
    $report.status = 'FAIL'
    $report['error'] = $_.Exception.Message
    throw
} finally {
    $reportPath = Join-Path $OutputDirectory 'report.json'
    $report | ConvertTo-Json -Depth 12 | Set-Content -LiteralPath $reportPath -Encoding utf8
    Write-Host "Cornell Mitsuba $($report.status). Report at $reportPath"
}
if ($report.status -eq 'FAIL') { throw 'Cornell accuracy limits failed. See seed0 and seed1 in the report.' }
