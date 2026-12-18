#requires -Version 7.4
<#
.SYNOPSIS
Compares native Hillaire20 GPU LUTs with the checked-in UnrealEngineSkyAtmosphere DDS dump.
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Executable,
    [string]$OutputDirectory,
    [string]$WorkingDirectory,
    [ValidateRange(1,600)][int]$TimeoutSeconds = 180
)

$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent $PSScriptRoot
$referenceDirectory = Join-Path $repo 'Asset/Validation'
$sourceCommit = 'https://github.com/silvesthu/UnrealEngineSkyAtmosphere/tree/a96cab74a83190146dfb86fa7dd38dc6270bc373'
$zeroTolerance = 1e-7
# The preflight budgets were 1%, 3%, 6%, and 5% RMS, with 10% peak error.
# These regression budgets detect 2% multiplicative drift while allowing the packed
# Sky View format and the larger per-texel variation in aerial opacity.
$specs = @(
    @{ file='TransmittanceTex.dds'; dimensions=@(256,64,1); format=10; channels=3; nrmse=0.005; peak=@(0.01,0.01,0.01) },
    @{ file='MultiScattTex.dds'; dimensions=@(32,32,1); format=10; channels=3; nrmse=0.005; peak=@(0.01,0.01,0.01) },
    @{ file='SkyViewLutTex.dds'; dimensions=@(192,108,1); format=26; channels=3; nrmse=0.01; peak=@(0.05,0.05,0.05) },
    @{ file='AtmosphereCameraScatteringVolume.dds'; dimensions=@(32,32,32); format=10; channels=4; nrmse=0.01; peak=@(0.05,0.05,0.05,0.08) }
)

if (!('DxrSkyLut' -as [type])) {
    Add-Type -TypeDefinition @'

using System;
using System.IO;

public sealed class DxrSkyLut
{
    public int Width;
    public int Height;
    public int Depth;
    public int Format;
    public int Channels;
    public float[] Values;

    public static DxrSkyLut Read(string path)
    {
        byte[] bytes = File.ReadAllBytes(path);
        if (!BitConverter.IsLittleEndian || bytes.Length < 128 || BitConverter.ToUInt32(bytes, 0) != 0x20534444 ||
            BitConverter.ToUInt32(bytes, 4) != 124 || BitConverter.ToUInt32(bytes, 76) != 32 ||
            BitConverter.ToUInt32(bytes, 28) != 1)
            throw new InvalidDataException("Expected a single-mip little-endian DDS: " + path);

        var image = new DxrSkyLut {
            Width = BitConverter.ToInt32(bytes, 16),
            Height = BitConverter.ToInt32(bytes, 12),
            Depth = Math.Max(1, BitConverter.ToInt32(bytes, 24))
        };
        int payload = 128;
        uint fourCC = BitConverter.ToUInt32(bytes, 84);
        if (fourCC == 0x30315844 && bytes.Length >= 148)
        {
            image.Format = BitConverter.ToInt32(bytes, 128);
            int dimension = BitConverter.ToInt32(bytes, 132);
            if (dimension != (image.Depth > 1 ? 4 : 3) || BitConverter.ToInt32(bytes, 140) != 1)
                throw new InvalidDataException("Expected one 2D or volume texture: " + path);
            payload = 148;
        }
        else if (fourCC == 113)
            image.Format = 10;
        else
            throw new InvalidDataException("Unsupported DDS texture format: " + path);

        image.Channels = image.Format == 10 ? 4 : image.Format == 26 ? 3 : 0;
        int pixelBytes = image.Format == 10 ? 8 : 4;
        int pixels = checked(image.Width * image.Height * image.Depth);
        if (image.Width <= 0 || image.Height <= 0 || image.Channels == 0 ||
            bytes.Length != checked(payload + pixels * pixelBytes))
            throw new InvalidDataException("Unexpected DDS dimensions or data length: " + path);

        image.Values = new float[checked(pixels * image.Channels)];
        for (int pixel = 0; pixel < pixels; pixel++)
        {
            int offset = payload + pixel * pixelBytes;
            int value = pixel * image.Channels;
            if (image.Format == 10)
            {
                for (int channel = 0; channel < 4; channel++)
                    image.Values[value + channel] = (float)BitConverter.UInt16BitsToHalf(BitConverter.ToUInt16(bytes, offset + channel * 2));
            }
            else
            {
                uint packed = BitConverter.ToUInt32(bytes, offset);
                image.Values[value] = UnpackFloat(packed & 2047u, 6);
                image.Values[value + 1] = UnpackFloat((packed >> 11) & 2047u, 6);
                image.Values[value + 2] = UnpackFloat(packed >> 22, 5);
            }
        }
        return image;
    }

    private static float UnpackFloat(uint bits, int mantissaBits)
    {
        uint mantissas = 1u << mantissaBits;
        uint mantissa = bits & (mantissas - 1);
        int exponent = (int)(bits >> mantissaBits);
        if (exponent == 31)
            return mantissa == 0 ? float.PositiveInfinity : float.NaN;
        double fraction = (double)mantissa / mantissas;
        return (float)(exponent == 0 ? fraction * Math.Pow(2, -14) : (1 + fraction) * Math.Pow(2, exponent - 15));
    }

    public sealed class ChannelError
    {
        public double ReferenceRms;
        public double ReferencePeak;
        public double ReferenceMean;
        public double CandidateMean;
        public double Rmse;
        public double Maximum;
        public int WorstPixel;
        public int NonFinite;
    }

    public static ChannelError[] Compare(DxrSkyLut reference, DxrSkyLut candidate, int channels, double gain)
    {
        if (reference.Width != candidate.Width || reference.Height != candidate.Height ||
            reference.Depth != candidate.Depth || reference.Format != candidate.Format || channels > reference.Channels)
            throw new InvalidDataException("Sky LUT capture shape or encoding differs from the reference");

        int pixels = reference.Width * reference.Height * reference.Depth;
        var errors = new ChannelError[channels];
        for (int channel = 0; channel < channels; channel++)
        {
            var error = new ChannelError();
            double squaredReference = 0;
            double squaredDifference = 0;
            for (int pixel = 0; pixel < pixels; pixel++)
            {
                int offset = pixel * reference.Channels + channel;
                double expected = reference.Values[offset];
                double actual = candidate.Values[offset] * gain;
                if (!double.IsFinite(expected) || !double.IsFinite(actual))
                {
                    error.NonFinite++;
                    continue;
                }
                double delta = Math.Abs(expected - actual);
                if (delta > error.Maximum)
                {
                    error.Maximum = delta;
                    error.WorstPixel = pixel;
                }
                error.ReferencePeak = Math.Max(error.ReferencePeak, Math.Abs(expected));
                error.ReferenceMean += expected;
                error.CandidateMean += actual;
                squaredReference += expected * expected;
                squaredDifference += delta * delta;
            }
            error.ReferenceMean /= pixels;
            error.CandidateMean /= pixels;
            error.ReferenceRms = Math.Sqrt(squaredReference / pixels);
            error.Rmse = Math.Sqrt(squaredDifference / pixels);
            errors[channel] = error;
        }
        return errors;
    }
}

'@
}
Add-Type -AssemblyName System.Drawing

function Assert-Near([string]$Name, [double[]]$Actual, [double[]]$Expected) {
    if ($Actual.Count -ne $Expected.Count) { throw "Missing or incompatible capture profile field $Name" }
    for ($i = 0; $i -lt $Expected.Count; ++$i) {
        if (![double]::IsFinite($Actual[$i]) -or [Math]::Abs($Actual[$i] - $Expected[$i]) -gt 1e-6 * [Math]::Max(1.0, [Math]::Abs($Expected[$i]))) {
            throw "Capture profile field $Name does not match the reference setup"
        }
    }
}

function Test-Metric($Metric, $Spec, [int]$Channel) {
    if ($Metric.NonFinite -ne 0) { return $false }
    if ($Metric.ReferenceRms -eq 0.0) { return $Metric.Maximum -le $zeroTolerance }
    return ($Metric.Rmse / $Metric.ReferenceRms -le $Spec.nrmse -and
            $Metric.Maximum / $Metric.ReferencePeak -le $Spec.peak[$Channel])
}

function Save-Preview($Reference, $Candidate, $Metrics, [int]$Slice, [bool]$Alpha, [string]$File) {
    $w = $Reference.Width
    $h = $Reference.Height
    $image = [Drawing.Bitmap]::new($w * 3, $h)
    $lastChannel = if ($Alpha) { 3 } else { 2 }
    $firstChannel = if ($Alpha) { 3 } else { 0 }
    $white = [Math]::Max($Metrics[$firstChannel].ReferencePeak,[Math]::Max($Metrics[$lastChannel].ReferencePeak, 1e-7))
    if (!$Alpha) { $white = [Math]::Max($white, $Metrics[1].ReferencePeak) }
    try {
        for ($y=0; $y -lt $h; ++$y) {
            for ($x=0; $x -lt $w; ++$x) {
                $offset = (($Slice*$h + $y)*$w + $x)*$Reference.Channels
                $a = @(0,0,0)
                $b = @(0,0,0)
                $peak = 0.0
                for ($c=0; $c -lt 3; ++$c) {
                    $channel = if ($Alpha) { 3 } else { $c }
                    $ref = [double]$Reference.Values[$offset+$channel]
                    $out = [double]$Candidate.Values[$offset+$channel]
                    if (![double]::IsFinite($ref) -or ![double]::IsFinite($out)) {
                        $a = @(255,0,255)
                        $b = @(255,0,255)
                        $peak = 1.0
                        break
                    }
                    $a[$c] = [int](255 * [Math]::Sqrt([Math]::Clamp($ref/$white,0.0,1.0)))
                    $b[$c] = [int](255 * [Math]::Sqrt([Math]::Clamp($out/$white,0.0,1.0)))
                    $peak = [Math]::Max($peak,[Math]::Abs($out-$ref) / [Math]::Max($Metrics[$channel].ReferencePeak,1e-7))
                }
                $heat = [Math]::Sqrt([Math]::Min(1.0,$peak / 0.10))
                $image.SetPixel($x,$y,[Drawing.Color]::FromArgb($a[0],$a[1],$a[2]))
                $image.SetPixel($w+$x,$y,[Drawing.Color]::FromArgb($b[0],$b[1],$b[2]))
                $image.SetPixel(2*$w+$x,$y,[Drawing.Color]::FromArgb([int](255*$heat),[int](220*$heat*$heat),[int](32*(1-$heat))))
            }
        }
        $image.Save($File, [Drawing.Imaging.ImageFormat]::Png)
    } finally { $image.Dispose() }
}

$Executable = (Resolve-Path -LiteralPath $Executable).Path
if (!$WorkingDirectory) { $WorkingDirectory = Split-Path -Parent $Executable }
$WorkingDirectory = (Resolve-Path -LiteralPath $WorkingDirectory).Path
if (!$OutputDirectory) { $OutputDirectory = Join-Path $repo ('.validation/sky-reference/' + [guid]::NewGuid().ToString('N')) }
$OutputDirectory = [IO.Path]::GetFullPath($OutputDirectory)
if (Test-Path -LiteralPath $OutputDirectory) { throw "Output directory already exists: $OutputDirectory" }
[void][IO.Directory]::CreateDirectory($OutputDirectory)
$capture = Join-Path $OutputDirectory 'capture'
$reportPath = Join-Path $OutputDirectory 'report.json'
$stdout = Join-Path $OutputDirectory 'stdout.txt'
$stderr = Join-Path $OutputDirectory 'stderr.txt'
$report = [ordered]@{
    status='FAIL'; referenceSource=$sourceCommit; executableSha256=(Get-FileHash -LiteralPath $Executable).Hash
    profile=$null; comparison='Linear texels in DDS order, all bins, without rescaling'
    channels='RGB for the three 2D LUTs, RGB in-scattering and alpha opacity for the camera volume'
    zeroTolerance=$zeroTolerance; luts=@(); error=$null
}
try {
    $arguments = @('-headless','--validate','--scene','Hillaire20','--width',64,'--height',36,
        '--settled-frames',2,'--sky-luts',1,'--output',('"{0}"' -f $capture))
    $process = Start-Process -FilePath $Executable -ArgumentList $arguments -WorkingDirectory $WorkingDirectory -WindowStyle Hidden -PassThru -RedirectStandardOutput $stdout -RedirectStandardError $stderr
    if (!$process.WaitForExit($TimeoutSeconds*1000)) {
        $process.Kill()
        [void]$process.WaitForExit(10000)
        throw 'Sky reference capture timed out'
    }
    if ($process.ExitCode -ne 0) {
        $reason = Get-Content -Raw -LiteralPath (Join-Path $capture 'error.txt') -ErrorAction SilentlyContinue
        throw "Sky capture exited $($process.ExitCode). $reason"
    }

    $profile = Get-Content -Raw -LiteralPath (Join-Path $capture 'sky-profile.json') | ConvertFrom-Json
    $report.profile = $profile
    if ($profile.scene -ne 'Hillaire20' -or $profile.skyViewInLuminance -ne $false) { throw 'Unexpected Sky View setup' }
    Assert-Near 'viewport aspect' ($profile.width / $profile.height) (16.0 / 9.0)
    Assert-Near 'camera position' $profile.cameraPosition @(0,0.5,-1)
    Assert-Near 'camera front' $profile.cameraFront @(0,0,1)
    Assert-Near 'horizontal FOV' $profile.horizontalFovDegrees 98.8514328
    Assert-Near 'sun zenith' $profile.sunZenithRadians ([Math]::PI/2 - 0.45)
    Assert-Near 'sun azimuth' $profile.sunAzimuthRadians 0
    Assert-Near 'scene scale' $profile.sceneScaleToKm 1
    Assert-Near 'radii' @($profile.bottomRadiusKm,$profile.topRadiusKm) @(6360,6460)
    Assert-Near 'solar irradiance' $profile.solarIrradiance @(1,1,1)
    Assert-Near 'ground albedo' $profile.groundAlbedo @(0,0,0)
    Assert-Near 'Rayleigh coefficients' $profile.rayleighScatteringPerKm @(0.005802,0.013558,0.0331)
    Assert-Near 'Mie scattering' $profile.mieScatteringPerKm @(0.003996,0.003996,0.003996)
    Assert-Near 'Mie extinction' $profile.mieExtinctionPerKm @(0.00444,0.00444,0.00444)
    Assert-Near 'ozone extinction' $profile.ozoneExtinctionPerKm @(0.00065,0.001881,0.000085)
    Assert-Near 'Mie g' $profile.miePhaseG 0.8

    foreach ($spec in $specs) {
        $expectedFile = Join-Path $referenceDirectory $spec.file
        $actualFile = Join-Path $capture $spec.file
        $expected = [DxrSkyLut]::Read($expectedFile)
        $actual = [DxrSkyLut]::Read($actualFile)
        if ($expected.Format -ne $spec.format -or (@($expected.Width,$expected.Height,$expected.Depth) -join ',') -ne ($spec.dimensions -join ',')) {
            throw "Unexpected checked-in DDS layout for $($spec.file)"
        }
        $metrics = [DxrSkyLut]::Compare($expected,$actual,$spec.channels,1.0)
        $attenuated = [DxrSkyLut]::Compare($expected,$actual,$spec.channels,0.98)
        $offset = [int][Math]::Floor($actual.Values.Length / 2 / $actual.Channels) * $actual.Channels
        $saved = $actual.Values[$offset]
        $actual.Values[$offset] += [single](0.2 * $metrics[0].ReferencePeak)
        try { $spike = [DxrSkyLut]::Compare($expected,$actual,$spec.channels,1.0) }
        finally { $actual.Values[$offset] = $saved }
        $attenuationRejected = $false
        $spikeRejected = !(Test-Metric $spike[0] $spec 0)
        $channels = @(for ($c=0; $c -lt $spec.channels; ++$c) {
            $m = $metrics[$c]
            if (!(Test-Metric $attenuated[$c] $spec $c)) { $attenuationRejected = $true }
            [pscustomobject]@{
                channel = 'RGBA'[$c]; rmse = $m.Rmse; maxAbsolute = $m.Maximum; referencePeak = $m.ReferencePeak
                nrmse = if ($m.ReferenceRms -gt 0) { $m.Rmse/$m.ReferenceRms }
                maxNormalized = if ($m.ReferencePeak -gt 0) { $m.Maximum/$m.ReferencePeak }
                nrmseLimit = $spec.nrmse; maxNormalizedLimit = $spec.peak[$c]; nonFinite = $m.NonFinite
                worstX = $m.WorstPixel % $expected.Width
                worstY = [int][Math]::Floor($m.WorstPixel / $expected.Width) % $expected.Height
                worstZ = [int][Math]::Floor($m.WorstPixel / ($expected.Width*$expected.Height))
                passed = Test-Metric $m $spec $c
            }
        })
        $worstRgb = $channels | Where-Object channel -ne 'A' | Sort-Object maxNormalized -Descending | Select-Object -First 1
        $name = [IO.Path]::GetFileNameWithoutExtension($spec.file)
        $preview = "$name.png"
        Save-Preview $expected $actual $metrics $worstRgb.worstZ $false (Join-Path $OutputDirectory $preview)
        $previewAlpha = $null
        if ($spec.channels -eq 4) {
            $previewAlpha = "$name-alpha.png"
            Save-Preview $expected $actual $metrics $channels[3].worstZ $true (Join-Path $OutputDirectory $previewAlpha)
        }
        $pass = @($channels | Where-Object { !$_.passed }).Count -eq 0 -and $attenuationRejected -and $spikeRejected
        $report.luts += [pscustomobject]@{
            file=$spec.file; dimensions=$spec.dimensions; dxgiFormat=$spec.format
            referenceSha256=(Get-FileHash -LiteralPath $expectedFile).Hash
            candidateSha256=(Get-FileHash -LiteralPath $actualFile).Hash
            channels=$channels; attenuationRejected=$attenuationRejected; peakSpikeRejected=$spikeRejected
            rgbPreview=$preview; rgbSlice=$worstRgb.worstZ; alphaPreview=$previewAlpha; passed=$pass
        }
    }
    if ($report.luts.Count -eq 4 -and @($report.luts | Where-Object { !$_.passed }).Count -eq 0) { $report.status = 'PASS' }
} catch {
    $report.error = $_.Exception.Message
} finally {
    $report | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath $reportPath -Encoding utf8
}

$html = [Collections.Generic.List[string]]::new()
$html.Add('<!doctype html><meta charset="utf-8"><title>Sky Atmosphere reference</title><style>body{font:15px system-ui;margin:28px;background:#111827;color:#e5e7eb}a{color:#93c5fd}img{width:min(100%,768px);image-rendering:pixelated}table{border-collapse:collapse}td,th{padding:4px 12px;border-bottom:1px solid #475569;text-align:right}section{margin:2rem 0}</style>')
$html.Add("<h1>Sky Atmosphere reference · $($report.status)</h1><p>UnrealEngineSkyAtmosphere capture, native Hillaire20 LUT, absolute difference. RGB previews share display scale. The heatmap saturates at 10% of reference peak. All volume slices enter the scores.</p><p><a href='report.json'>Metrics and captures</a> · <a href='$sourceCommit'>Reference source</a></p>")
if ($report.error) { $html.Add('<pre>'+[Net.WebUtility]::HtmlEncode($report.error)+'</pre>') }
foreach ($lut in $report.luts) {
    $html.Add("<section><h2>$($lut.file)</h2><p>RGB slice $($lut.rgbSlice)</p><img src='$($lut.rgbPreview)' alt='Reference, GPU and RGB error'>")
    if ($lut.alphaPreview) { $html.Add("<p>Opacity slice $($lut.channels[3].worstZ)</p><img src='$($lut.alphaPreview)' alt='Reference, GPU and opacity error'>") }
    $html.Add('<table><tr><th>Channel</th><th>NRMSE</th><th>Max / peak</th><th>Worst texel (x, y, z)</th></tr>')
    foreach ($channel in $lut.channels) {
        $html.Add("<tr><td>$($channel.channel)</td><td>$('{0:P4}' -f $channel.nrmse)</td><td>$('{0:P4}' -f $channel.maxNormalized)</td><td>$($channel.worstX), $($channel.worstY), $($channel.worstZ)</td></tr>")
    }
    $html.Add('</table></section>')
}
$html | Set-Content -LiteralPath (Join-Path $OutputDirectory 'report.html') -Encoding utf8
Write-Host "$($report.status) UnrealEngineSkyAtmosphere comparison. Report: $reportPath"
if ($report.status -ne 'PASS') { exit 1 }
exit 0
