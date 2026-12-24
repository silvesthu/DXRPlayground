<#
.SYNOPSIS
Compares the native DXR path tracer with the bundled Mitsuba 3.2.0 Cornell render.

.EXAMPLE
pwsh -File Misc/TestMitsubaCornell.ps1 -Executable build-cmake/Debug/DXRPlayground.exe

.EXAMPLE
pwsh -File Misc/TestMitsubaCornell.ps1 -CaptureDirectory path/seed-0 -RepeatDirectory path/seed-1

.EXAMPLE
pwsh -File Misc/TestMitsubaCornell.ps1 -CaptureDirectory path/stratified-seed-0 -RepeatDirectory path/stratified-seed-1 -CameraStratified16x16
#>
[CmdletBinding(DefaultParameterSetName='Capture')]
param(
    [Parameter(Mandatory, ParameterSetName='Capture')][string]$Executable,
    [Parameter(ParameterSetName='Capture')][string]$WorkingDirectory,
    [Parameter(Mandatory, ParameterSetName='Analyze')][string]$CaptureDirectory,
    [Parameter(Mandatory, ParameterSetName='Analyze')][string]$RepeatDirectory,
    [Parameter(ParameterSetName='Analyze')][switch]$CameraStratified16x16,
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
$meanLimits = [ordered]@{ globalRgbBias=0.001; coarseRgbNrmse=0.01; backWallRgbBias=0.005 }
$meanGateFrames = 256
$residualRange = 0.05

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

function Read-CameraVariant([string]$Directory, [int]$Seed) {
    $cameraStamp = Join-Path $Directory 'camera-sampling.json'
    if ($CameraStratified16x16) {
        Require ($SettledFrames -eq 256 -and (Test-Path -LiteralPath $cameraStamp -PathType Leaf)) "The camera-stratification diagnostic needs the 256-frame variant stamp for seed $Seed."
        $variant = Get-Content -LiteralPath $cameraStamp -Raw | ConvertFrom-Json
        Require ($variant.schemaVersion -eq 1 -and $variant.cameraSampling -eq 'Stratified16x16' -and
            $variant.seedIndex -eq $Seed -and $variant.shaderSha256 -is [string] -and
            $variant.shaderSha256 -match '^[0-9a-fA-F]{64}$') "Unexpected camera sampling variant for seed $Seed."
        return $variant
    } else {
        Require (!(Test-Path -LiteralPath $cameraStamp)) "Camera-variant data cannot run through the stock gate. Use -CameraStratified16x16 for supported diagnostics."
    }
}

function Read-CornellCapture([string]$Directory, [int]$Seed) {
    $manifest = Get-Content -LiteralPath (Join-Path $Directory 'manifest.json') -Raw | ConvertFrom-Json
    $config = $manifest.effectiveConfig
    $output = $manifest.output
    $settled = $manifest.captures.settled
    $source = ([string]$manifest.scene.sourcePath).Replace('\', '/')
    Require ($manifest.status -eq 'complete' -and $manifest.scene.preset -eq 'CornellBox' -and
        $source.EndsWith($scenePath, [StringComparison]::OrdinalIgnoreCase) -and
        !$manifest.scene.dummyFallback -and $manifest.scene.lightCount -eq 1) "Capture seed $Seed did not render the expected scene."
    Require ($manifest.width -eq $width -and $manifest.height -eq $height -and
        $manifest.settledFrames -eq $SettledFrames -and $settled.accumulatedFrames -eq $SettledFrames -and
        $settled.frameIndex -eq $SettledFrames - 1 -and $manifest.captures.first.frameIndex -eq 0 -and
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

function Get-Score($Metrics, $Thresholds = $limits) {
    $failures = @(
        if ($Metrics.MaxGlobalRgbBias -gt $Thresholds.globalRgbBias) { 'global RGB bias' }
        if ($Metrics.CoarseRgbNrmse -gt $Thresholds.coarseRgbNrmse) { 'coarse RGB NRMSE' }
        if ($Metrics.MaxBackWallRgbBias -gt $Thresholds.backWallRgbBias) { 'upper-center patch RGB bias' }
    )
    [ordered]@{ status=if ($failures.Count) { 'FAIL' } else { 'PASS' }; failures=$failures; metrics=$Metrics }
}

function Get-RepeatSummary([double]$Seed0, [double]$Seed1, [double]$Mean) {
    # All three NRMSE values use the same stock reference energy.
    $meanSingleRunEnergy = ($Seed0 * $Seed0 + $Seed1 * $Seed1) / 2
    $meanImageEnergy = $Mean * $Mean
    [ordered]@{
        oneSeedNoiseNrmse = [Math]::Sqrt([Math]::Max(0.0, 2 * ($meanSingleRunEnergy - $meanImageEnergy)))
        sharedResidualEnergy = 2 * $meanImageEnergy - $meanSingleRunEnergy
    }
}

function Write-CornellHtml($Summary, [string]$Path) {
    $rows = foreach ($label in @('DXR seed 0','DXR seed 1','Mean of both seeds','Between seeds','Per-seed limit','Mean limit')) {
        $values = switch ($label) {
            'DXR seed 0' { $m = $Summary.seed0.metrics; $m.MaxGlobalRgbBias; $m.CoarseRgbNrmse; $m.MaxBackWallRgbBias }
            'DXR seed 1' { $m = $Summary.seed1.metrics; $m.MaxGlobalRgbBias; $m.CoarseRgbNrmse; $m.MaxBackWallRgbBias }
            'Mean of both seeds' { $m = $Summary.seedMean.metrics; $m.MaxGlobalRgbBias; $m.CoarseRgbNrmse; $m.MaxBackWallRgbBias }
            'Between seeds' { $m = $Summary.betweenSeeds; $m.MaxGlobalRgbBias; $m.CoarseRgbNrmse; $m.MaxBackWallRgbBias }
            'Per-seed limit' { $limits.Values }
            'Mean limit' { $meanLimits.Values }
        }
        $cells = ($values | ForEach-Object { '<td>{0:P3}</td>' -f $_ }) -join ''
        "<tr><th scope='row'>$label</th>$cells</tr>"
    }
    $meanStatus = if ($Summary.seedMean.gated) { $Summary.seedMean.status } else { $Summary.seedMean.diagnosticReason }
    $cameraLabel = if ($CameraStratified16x16) { 'Diagnostic 16 × 16 camera strata' } else { 'Stock camera jitter' }
    $pixelNoise = '{0:P3}' -f $Summary.repeatNoise.pixel.oneSeedNoiseNrmse
    $coarseNoise = '{0:P3}' -f $Summary.repeatNoise.coarse.oneSeedNoiseNrmse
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
.residual-labels{grid-template-columns:repeat(2,1fr)}
table{border-collapse:collapse}th,td{padding:8px;text-align:left;border-bottom:1px solid #bbb}
</style>
<h1>Mitsuba Cornell reference comparison</h1>
<p><strong>$($Summary.status)</strong> · $cameraLabel · $SettledFrames frames per seed · 480 × 270 linear RGB</p>
<figure>
<figcaption><span>Mitsuba 3.2.0</span><span>DXR mean of two seeds</span><span>Absolute RGB difference ×4</span></figcaption>
<img src="comparison.png" width="696" height="238" alt="Cornell box, two-seed mean, and absolute RGB difference at matched scale, cropped for display">
</figure>
<figure>
<figcaption class="residual-labels"><span>Absolute maximum RGB error</span><span>Signed luminance error</span></figcaption>
<img src="residuals.png" width="464" height="238" alt="Absolute and signed errors between DXR mean and Mitsuba, cropped for display">
<p>Both panels saturate at $residualRange linear radiance units. Red marks brighter DXR luminance and blue marks darker DXR luminance.</p>
</figure>
<p>Two-seed mean gate: $meanStatus</p>
<p>Estimated per-seed sampling noise relative to stock reference energy: $pixelNoise per pixel and $coarseNoise over 30 × 30 tiles. Two seeds give a repeatability diagnostic and do not establish the systematic residual or reference uncertainty.</p>
<table>
<thead><tr><th>Comparison</th><th>Maximum RGB bias</th><th>Coarse RGB NRMSE</th><th>Upper-center patch bias</th></tr></thead>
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
    private const int BackWallX = 210, BackWallY = 90, BackWallWidth = 60, BackWallHeight = 30;
    private const int CropX = 124, CropY = 16, CropWidth = 232, CropHeight = 238;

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
        public double PixelRgbNrmse { get; set; }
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

    public static double[] Average(double[] a, double[] b)
    {
        var mean = new double[a.Length];
        for (int i = 0; i < mean.Length; ++i)
            mean[i] = (a[i] + b[i]) * 0.5;
        return mean;
    }

    public static double[] BalanceLocalFault(double[] reference, double amount)
    {
        var changed = (double[])reference.Clone();
        var positiveSum = new double[3];
        var negativeSum = new double[3];
        const int otherY = 180;
        for (int y = 0; y < BackWallHeight; ++y)
        for (int x = BackWallX; x < BackWallX + BackWallWidth; ++x)
        for (int c = 0; c < 3; ++c)
        {
            positiveSum[c] += reference[((BackWallY + y) * Width + x) * 3 + c];
            negativeSum[c] += reference[((otherY + y) * Width + x) * 3 + c];
        }
        for (int c = 0; c < 3; ++c)
            if (negativeSum[c] <= 0)
                throw new InvalidDataException("The local fault needs a lit compensation region.");

        for (int y = 0; y < BackWallHeight; ++y)
        for (int x = BackWallX; x < BackWallX + BackWallWidth; ++x)
        for (int c = 0; c < 3; ++c)
        {
            int positive = ((BackWallY + y) * Width + x) * 3 + c;
            int negative = ((otherY + y) * Width + x) * 3 + c;
            changed[positive] *= 1 + amount;
            changed[negative] *= 1 - amount * positiveSum[c] / negativeSum[c];
        }
        return changed;
    }

    public static Metrics Compare(double[] reference, double[] candidate, double gain, bool mirror)
    {
        double pixelEnergy = 0, pixelError = 0;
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
            // Historical upper-center region. Preserve its exact bounds for the legacy gate.
            bool wall = x >= BackWallX && x < BackWallX + BackWallWidth &&
                        y >= BackWallY && y < BackWallY + BackWallHeight;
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
                double difference = b - a;
                tile.SignedRgbError[c] += difference;
                pixelEnergy += a * a;
                pixelError += difference * difference;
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
            PixelRgbNrmse = Math.Sqrt(pixelError / pixelEnergy),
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
            byte[] header = System.Text.Encoding.ASCII.GetBytes("P6\n" + (CropWidth * 3) + " " + CropHeight + "\n255\n");
            file.Write(header, 0, header.Length);
            int panelStride = CropWidth * 3;
            var row = new byte[panelStride * 3];
            for (int y = CropY; y < CropY + CropHeight; y++)
            {
                for (int i = 0; i < panelStride; i++)
                {
                    int index = (y * Width + CropX) * 3 + i;
                    row[i] = Display(reference[index]);
                    row[i + panelStride] = Display(candidate[index]);
                    row[i + panelStride * 2] = Display(4 * Math.Abs(candidate[index] - reference[index]));
                }
                file.Write(row, 0, row.Length);
            }
        }
    }

    public static void WriteResidualPreview(string path, double[] reference, double[] candidate, double linearRange)
    {
        using (var file = File.Create(path))
        {
            int panelStride = CropWidth * 3;
            byte[] header = System.Text.Encoding.ASCII.GetBytes("P6\n" + (CropWidth * 2) + " " + CropHeight + "\n255\n");
            file.Write(header, 0, header.Length);
            var row = new byte[panelStride * 2];
            for (int y = CropY; y < CropY + CropHeight; ++y)
            {
                for (int x = 0; x < CropWidth; ++x)
                {
                    int index = (y * Width + CropX + x) * 3;
                    double r = candidate[index] - reference[index];
                    double g = candidate[index + 1] - reference[index + 1];
                    double b = candidate[index + 2] - reference[index + 2];
                    double maxAbs = Math.Max(Math.Abs(r), Math.Max(Math.Abs(g), Math.Abs(b)));
                    double luminance = 0.2126 * r + 0.7152 * g + 0.0722 * b;
                    byte magnitude = (byte)Math.Round(255 * Math.Min(1, maxAbs / linearRange));
                    byte signedMagnitude = (byte)Math.Round(223 * Math.Min(1, Math.Abs(luminance) / linearRange));
                    int left = x * 3, right = panelStride + left;
                    row[left] = row[left + 1] = row[left + 2] = magnitude;
                    row[right] = (byte)(32 + (luminance > 0 ? signedMagnitude : 0));
                    row[right + 1] = 32;
                    row[right + 2] = (byte)(32 + (luminance < 0 ? signedMagnitude : 0));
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
    comparison=[ordered]@{ width=$width; height=$height; framesPerSeed=$SettledFrames; maxDepth=$depth; seeds=@(0,1); radiometricGain=1; tileSize=30; diffuseBackWall=@(210,90,60,30); thresholds=$limits; cameraSampling=if ($CameraStratified16x16) { 'Stratified16x16' } else { 'Stock' } }
    preview=[ordered]@{ file='comparison.png'; residuals='residuals.png'; html='report.html'; crop=@(124,16,232,238); panels=@('Mitsuba','DXR mean of two seeds','4x absolute linear RGB error'); transfer='sRGB applied to clipped linear values for display only'; residualRange=$residualRange; residualPanels=@('maximum absolute linear RGB error','signed linear luminance error') }
    meanGateFrames=$meanGateFrames
    meanThresholds=$meanLimits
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

    $camera0 = Read-CameraVariant $CaptureDirectory 0
    $camera1 = Read-CameraVariant $RepeatDirectory 1
    if ($CameraStratified16x16) {
        Require ($camera0.shaderSha256 -eq $camera1.shaderSha256) 'The camera-stratified captures use different shader sources.'
        $report['cameraVariant'] = [ordered]@{ seed0=$camera0; seed1=$camera1 }
    }
    $report['seed0Manifest'] = Read-CornellCapture $CaptureDirectory 0
    $report['seed1Manifest'] = Read-CornellCapture $RepeatDirectory 1
    $a = [MitsubaCornellComparison]::ReadCandidate((Join-Path $CaptureDirectory 'settled.rgba32f'))
    $b = [MitsubaCornellComparison]::ReadCandidate((Join-Path $RepeatDirectory 'settled.rgba32f'))
    $report['seed0'] = Get-Score ([MitsubaCornellComparison]::Compare($reference, $a, 1, $false))
    $report['seed1'] = Get-Score ([MitsubaCornellComparison]::Compare($reference, $b, 1, $false))
    $mean = [MitsubaCornellComparison]::Average($a, $b)
    $meanScore = Get-Score ([MitsubaCornellComparison]::Compare($reference, $mean, 1, $false)) $meanLimits
    $meanScore['gated'] = !$CameraStratified16x16 -and $SettledFrames -eq $meanGateFrames
    if (!$meanScore.gated) {
        $meanScore.status = 'DIAGNOSTIC'
        $meanScore['diagnosticReason'] = if ($CameraStratified16x16) { 'Camera-stratification metrics are diagnostic only.' } else { "Diagnostic only. Mean thresholds apply at $meanGateFrames frames per seed." }
    }
    $report['seedMean'] = $meanScore
    $report['betweenSeeds'] = [MitsubaCornellComparison]::Compare($a, $b, 1, $false)
    $report['repeatNoise'] = [ordered]@{
        method='Two-seed same-reference NRMSE decomposition. Shared residual energy is signed and includes stock reference uncertainty.'
        pixel=Get-RepeatSummary $report.seed0.metrics.PixelRgbNrmse $report.seed1.metrics.PixelRgbNrmse $meanScore.metrics.PixelRgbNrmse
        coarse=Get-RepeatSummary $report.seed0.metrics.CoarseRgbNrmse $report.seed1.metrics.CoarseRgbNrmse $meanScore.metrics.CoarseRgbNrmse
    }
    # Perturb the reference itself to isolate sensitivity even if DXR is outside the limits.
    $darkened = Get-Score ([MitsubaCornellComparison]::Compare($reference, $reference, 0.95, $false))
    $mirrored = Get-Score ([MitsubaCornellComparison]::Compare($reference, $reference, 1, $true))
    $report['negativeControls'] = [ordered]@{ darkenedFivePercent=$darkened; horizontalMirror=$mirrored }
    $smallGain = [MitsubaCornellComparison]::Compare($reference, $reference, 1.002, $false)
    $localFault = [MitsubaCornellComparison]::BalanceLocalFault($reference, 0.01)
    $localError = [MitsubaCornellComparison]::Compare($reference, $localFault, 1, $false)
    $report.negativeControls['smallGain'] = [ordered]@{ relativeGain=0.002; legacy=Get-Score $smallGain; mean=Get-Score $smallGain $meanLimits }
    $report.negativeControls['balancedLocalFault'] = [ordered]@{ backWallGain=0.01; compensationRegion=@(210,180,60,30); legacy=Get-Score $localError; mean=Get-Score $localError $meanLimits }

    $preview = Join-Path $OutputDirectory 'comparison.ppm'
    [MitsubaCornellComparison]::WritePreview($preview, $reference, $mean)
    & $FFmpeg -v error -nostdin -i $preview -frames:v 1 (Join-Path $OutputDirectory 'comparison.png')
    Require ($LASTEXITCODE -eq 0) 'FFmpeg could not encode the comparison preview.'
    Remove-Item -LiteralPath $preview
    $residualPreview = Join-Path $OutputDirectory 'residuals.ppm'
    [MitsubaCornellComparison]::WriteResidualPreview($residualPreview, $reference, $mean, $residualRange)
    & $FFmpeg -v error -nostdin -i $residualPreview -frames:v 1 (Join-Path $OutputDirectory 'residuals.png')
    Require ($LASTEXITCODE -eq 0) 'FFmpeg could not encode the residual preview.'
    Remove-Item -LiteralPath $residualPreview
    Require ('global RGB bias' -in $darkened.failures -and 'coarse RGB NRMSE' -in $mirrored.failures -and
        'global RGB bias' -notin $mirrored.failures) 'The negative controls did not exercise the expected checks.'
    $gainScore = $report.negativeControls.smallGain
    $localScore = $report.negativeControls.balancedLocalFault
    Require ($gainScore.legacy.status -eq 'PASS' -and 'global RGB bias' -in $gainScore.mean.failures -and
        $localScore.legacy.status -eq 'PASS' -and 'upper-center patch RGB bias' -in $localScore.mean.failures -and
        'global RGB bias' -notin $localScore.mean.failures) 'The tighter checks did not detect the calibrated gain and local faults.'
    if ($CameraStratified16x16) {
        $report.status = 'DIAGNOSTIC'
    } elseif ($report.seed0.status -eq 'PASS' -and $report.seed1.status -eq 'PASS' -and
        (!$meanScore.gated -or $meanScore.status -eq 'PASS')) { $report.status = 'PASS' }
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
if ($report.status -eq 'FAIL') { throw 'Cornell accuracy limits failed. See seed0, seed1 and seedMean in the report.' }
