#requires -Version 7.4
<#
.SYNOPSIS
Exercises the interactive DXRPlayground lifecycle in a private runtime directory.
.DESCRIPTION
Run on an interactive Windows desktop with a DXR-capable GPU. Use
RenderRegression.ps1 for deterministic headless captures and baseline comparisons.
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Executable,
    [string]$WorkingDirectory = (Split-Path $PSScriptRoot -Parent),
    [string]$Store = '.validation\RenderLifecycle',
    [ValidateRange(10, 600)][int]$TimeoutSeconds = 120
)

$ErrorActionPreference = 'Stop'
$run = Join-Path ([IO.Path]::GetFullPath($Store)) ([guid]::NewGuid().ToString('N'))
$runtime = Join-Path $run 'runtime'
[void][IO.Directory]::CreateDirectory($run)

$nativeSource = @'
using System;
using System.Collections.Concurrent;
using System.IO;
using System.IO.MemoryMappedFiles;
using System.Runtime.InteropServices;
using System.Security.Cryptography;
using System.Text;
using System.Threading;
using System.Threading.Tasks;

public static class DXRLifecycleNative
{
    [StructLayout(LayoutKind.Sequential)]
    public struct Rect
    {
        public int Left, Top, Right, Bottom;
        public int Width => Right - Left;
        public int Height => Bottom - Top;
    }

    [DllImport("user32.dll", EntryPoint = "GetClientRect", SetLastError = true)]
    private static extern bool GetClientRectNative(IntPtr hwnd, out Rect rect);
    [DllImport("user32.dll", EntryPoint = "SetWindowPos", SetLastError = true)]
    private static extern bool SetWindowPosNative(IntPtr hwnd, IntPtr after, int x, int y, int width, int height, uint flags);
    [DllImport("user32.dll")]
    private static extern IntPtr SetThreadDpiAwarenessContext(IntPtr context);

    public static bool GetClientRect(IntPtr hwnd, out Rect rect)
    {
        IntPtr previous = SetThreadDpiAwarenessContext(new IntPtr(-4)); // Per-monitor aware v2
        try { return GetClientRectNative(hwnd, out rect); }
        finally { SetThreadDpiAwarenessContext(previous); }
    }

    public static bool Resize(IntPtr hwnd, int width, int height)
    {
        const uint flags = 0x4216; // Async, no owner reorder/activation/reorder/move
        IntPtr previous = SetThreadDpiAwarenessContext(new IntPtr(-4));
        try { return SetWindowPosNative(hwnd, IntPtr.Zero, 0, 0, width, height, flags); }
        finally { SetThreadDpiAwarenessContext(previous); }
    }
    [DllImport("user32.dll", SetLastError = true)]
    public static extern bool PostMessage(IntPtr hwnd, uint message, IntPtr word, IntPtr data);
    [DllImport("user32.dll")]
    public static extern uint MapVirtualKey(uint code, uint mapType);

    public static bool Key(IntPtr hwnd, uint key, bool down)
    {
        uint bits = 1 | (MapVirtualKey(key, 0) << 16) | (down ? 0u : 0xC0000000u);
        return PostMessage(hwnd, down ? 0x100u : 0x101u, (IntPtr)key, new IntPtr(unchecked((int)bits)));
    }
}

public sealed class DXRLifecycleTrace : IDisposable
{
    private readonly MemoryMappedFile memory;
    private readonly EventWaitHandle ready, data;
    private readonly ConcurrentQueue<string> messages = new ConcurrentQueue<string>();
    private readonly CancellationTokenSource cancel = new CancellationTokenSource();
    private Task reader;
    private int processId;

    public DXRLifecycleTrace()
    {
        memory = MemoryMappedFile.CreateNew("DBWIN_BUFFER", 4096);
        try
        {
            ready = new EventWaitHandle(false, EventResetMode.AutoReset, "DBWIN_BUFFER_READY", out bool readyCreated);
            data = new EventWaitHandle(false, EventResetMode.AutoReset, "DBWIN_DATA_READY", out bool dataCreated);
            if (!readyCreated || !dataCreated)
                throw new InvalidOperationException("A Windows debug output listener already owns this session.");
        }
        catch
        {
            data?.Dispose();
            ready?.Dispose();
            memory.Dispose();
            throw;
        }
    }

    public void SetProcessId(int id) => Volatile.Write(ref processId, id);

    public void Start()
    {
        reader = Task.Run(() => {
            using var buffer = memory.CreateViewAccessor();
            byte[] text = new byte[4092];
            while (!cancel.IsCancellationRequested)
            {
                ready.Set();
                if (!data.WaitOne(100) || buffer.ReadInt32(0) != Volatile.Read(ref processId))
                    continue;
                buffer.ReadArray(4, text, 0, text.Length);
                int end = Array.IndexOf(text, (byte)0);
                string line = Encoding.UTF8.GetString(text, 0, end < 0 ? text.Length : end).Trim();
                if (line.Contains("Startup") || line.Contains("sLoadScene") ||
                    line.Contains("RayQueryCS") || line.Contains("Reload triggered") ||
                    line.Contains("DXR_LIFECYCLE_RELOAD_FAULT") || line.Contains("DumpTexture"))
                    messages.Enqueue(line);
            }
        });
    }

    public string[] Snapshot() => messages.ToArray();

    public void Dispose()
    {
        cancel.Cancel();
        try { reader?.GetAwaiter().GetResult(); }
        finally
        {
            ready.Set();
            cancel.Dispose();
            data.Dispose();
            ready.Dispose();
            memory.Dispose();
        }
    }
}

public static class DXRLifecycleImage
{
    private const int rgba32Float = 2;
    private const int rgba16Float = 10;

    private static (int width, int height, int format, int dataOffset) ReadHeader(BinaryReader input)
    {
        Stream stream = input.BaseStream;
        if (input.ReadUInt32() != 0x20534444 || input.ReadUInt32() != 124)
            throw new InvalidDataException("Expected a DDS header.");
        stream.Position = 12;
        int height = input.ReadInt32();
        int width = input.ReadInt32();
        stream.Position = 84;
        uint fourCC = input.ReadUInt32();
        const uint dx10Header = 0x30315844;
        int dataOffset = fourCC == dx10Header ? 148 : 128;
        stream.Position = 128;
        int format = fourCC switch {
            116 => rgba32Float, // Legacy D3DFMT_A32B32G32R32F
            113 => rgba16Float, // Legacy D3DFMT_A16B16G16R16F
            dx10Header => input.ReadInt32(),
            _ => 0
        };
        if (format != rgba32Float && format != rgba16Float)
            throw new InvalidDataException($"Expected float RGBA. Found DXGI format {format}.");
        int count = checked(width * height);
        int pixelBytes = format == rgba32Float ? 16 : 8;
        if (width <= 0 || height <= 0 || stream.Length != dataOffset + (long)pixelBytes * count)
            throw new InvalidDataException("DDS payload does not match its dimensions.");
        stream.Position = dataOffset;
        return (width, height, format, dataOffset);
    }

    private static float ReadComponent(BinaryReader input, int format) =>
        format == rgba32Float ? input.ReadSingle() : (float)BitConverter.UInt16BitsToHalf(input.ReadUInt16());

    public static object Read(string path)
    {
        using var input = new BinaryReader(File.OpenRead(path));
        var (width, height, format, dataOffset) = ReadHeader(input);
        int count = checked(width * height);
        int nonblack = 0, nonfinite = 0, sentinel = 0, inspectorOdd = 0;
        for (int i = 0; i < count; i++)
        {
            float r = ReadComponent(input, format), g = ReadComponent(input, format);
            float b = ReadComponent(input, format), a = ReadComponent(input, format);
            if (!float.IsFinite(r) || !float.IsFinite(g) || !float.IsFinite(b) || !float.IsFinite(a))
                nonfinite++;
            if (r != 0 || g != 0 || b != 0)
                nonblack++;
            if ((r == 0.25f || r == 0.5f) && g == 0.5f && b == 0.75f && a == 1.0f)
            {
                sentinel++;
                if (r == 0.5f)
                    inspectorOdd++;
            }
        }
        input.BaseStream.Position = dataOffset;
        return new {
            width, height, count, format, nonblack, nonfinite, sentinel, inspectorOdd,
            sha256 = Convert.ToHexString(SHA256.HashData(input.BaseStream))
        };
    }

    public static object CompareRgb(string referencePath, string candidatePath)
    {
        using var reference = new BinaryReader(File.OpenRead(referencePath));
        using var candidate = new BinaryReader(File.OpenRead(candidatePath));
        var (width, height, referenceFormat, _) = ReadHeader(reference);
        var (candidateWidth, candidateHeight, candidateFormat, _) = ReadHeader(candidate);
        if (width != candidateWidth || height != candidateHeight)
            throw new InvalidDataException("DDS dimensions differ.");

        double squaredError = 0, referenceEnergy = 0;
        int count = checked(width * height);
        for (int pixel = 0; pixel < count; pixel++)
        {
            for (int channel = 0; channel < 3; channel++)
            {
                double a = ReadComponent(reference, referenceFormat), b = ReadComponent(candidate, candidateFormat);
                double difference = a - b;
                squaredError += difference * difference;
                referenceEnergy += a * a;
            }
            ReadComponent(reference, referenceFormat);
            ReadComponent(candidate, candidateFormat);
        }
        double rmse = Math.Sqrt(squaredError / (3.0 * count));
        double referenceRms = Math.Sqrt(referenceEnergy / (3.0 * count));
        if (!double.IsFinite(rmse) || !double.IsFinite(referenceRms))
            throw new InvalidDataException("Nonfinite RGB values in DDS comparison.");
        return new { rmse, referenceRms };
    }
}
'@

$report = [ordered]@{
    status = 'RUNNING'
    executable = $Executable
    executableSha256 = $null
    workingDirectory = $WorkingDirectory
    runtime = $runtime
    rayQuerySha256 = $null
    captures = [ordered]@{}
    metrics = [ordered]@{}
    checks = [ordered]@{}
}
$process = $null
$trace = $null
$window = [IntPtr]::Zero
$ownsShader = $false

function Wait-Result([string]$Operation, [scriptblock]$Condition) {
    $clock = [Diagnostics.Stopwatch]::StartNew()
    while ($clock.Elapsed.TotalSeconds -lt $TimeoutSeconds) {
        if ($process.HasExited) { throw "Renderer exited during $Operation with code $($process.ExitCode)." }
        $result = & $Condition
        if ($result) { return $result }
        Start-Sleep -Milliseconds 100
    }
    throw "Timed out waiting for $Operation after $TimeoutSeconds seconds."
}

function Wait-Trace([int]$From, [string]$Text) {
    Wait-Result $Text {
        $trace.Snapshot() | Select-Object -Skip $From | Where-Object { $_.Replace('\', '/').Contains($Text) } | Select-Object -First 1
    }
}

function Send-Key([uint32]$Key, [int]$HoldMilliseconds = 70) {
    if (![DXRLifecycleNative]::Key($window, $Key, $true)) { throw "Could not post key down $Key." }
    Start-Sleep -Milliseconds $HoldMilliseconds
    if (![DXRLifecycleNative]::Key($window, $Key, $false)) { throw "Could not post key up $Key." }
}

function Get-ClientSize {
    $rectangle = [DXRLifecycleNative+Rect]::new()
    if (![DXRLifecycleNative]::GetClientRect($window, [ref]$rectangle)) { return }
    if ($rectangle.Width -gt 0 -and $rectangle.Height -gt 0) {
        [pscustomobject]@{ width = $rectangle.Width; height = $rectangle.Height }
    }
}

function Save-Capture([string]$Name, $Size, [switch]$AllowBlack) {
    $dump = Join-Path $runtime 'Dump/Luminance.dds'
    if (Test-Path -LiteralPath $dump) { throw "A previous capture still exists: $dump" }
    $offset = $trace.Snapshot().Length
    Send-Key 0x78  # F9
    $null = Wait-Trace $offset '[CPUTimingScope] DumpTexture takes'
    if (!(Test-Path -LiteralPath $dump -PathType Leaf)) { throw "F9 did not produce $dump." }
    $capture = Join-Path $run "$Name.dds"
    Move-Item -LiteralPath $dump -Destination $capture
    $image = [DXRLifecycleImage]::Read($capture)
    $report.captures[$Name] = $image
    if ($image.width -ne $Size.width -or $image.height -ne $Size.height) {
        throw "$Name DDS size $($image.width)x$($image.height) differs from client $($Size.width)x$($Size.height)."
    }
    if ((!$AllowBlack -and $image.nonblack -eq 0) -or $image.nonfinite -ne 0) {
        throw "$Name DDS has $($image.nonblack) nonblack and $($image.nonfinite) nonfinite pixels."
    }
    Write-Host "Captured $Name ($($image.width)x$($image.height), $($image.sentinel) sentinel pixels)."
    return $image
}

function Measure-CaptureDelta([string]$Reference, [string]$Candidate) {
    [DXRLifecycleImage]::CompareRgb((Join-Path $run "$Reference.dds"), (Join-Path $run "$Candidate.dds"))
}

function Assert-CameraReset($Movement, $Reset, [double]$Tolerance) {
    if ($Movement.rmse -le 20 * $Tolerance) {
        throw "Camera movement RGB RMSE $($Movement.rmse) is within the noise gate $(20 * $Tolerance)."
    }
    $resetTolerance = [Math]::Min($Tolerance, 0.01 * $Movement.rmse)
    if ($Reset.rmse -gt $resetTolerance) {
        throw "F6 did not restore the resized view. RGB RMSE $($Reset.rmse) exceeds $resetTolerance."
    }
}

function Invoke-Cleanup([string]$Name, [scriptblock]$Action) {
    try { & $Action }
    catch { $cleanupErrors.Add("$($Name): $($_.Exception.Message)") }
}

try {
    $Executable = (Resolve-Path -LiteralPath $Executable).Path
    $WorkingDirectory = (Resolve-Path -LiteralPath $WorkingDirectory).Path
    [void][IO.Directory]::CreateDirectory($runtime)
    Copy-Item -LiteralPath (Join-Path $WorkingDirectory 'Shader') -Destination $runtime -Recurse
    [void](New-Item -ItemType Junction -Path (Join-Path $runtime 'Asset') -Target (Join-Path $WorkingDirectory 'Asset'))
    $shaderDirectory = Join-Path $runtime 'Shader'
    $rayQueryRelative = 'Renderer/RayQuery.hpp'
    if (!(Test-Path -LiteralPath (Join-Path $shaderDirectory $rayQueryRelative) -PathType Leaf)) {
        $rayQueryRelative = 'RayQuery.hpp' # Pinned runtimes from before shader organization.
    }
    $rayQuery = Join-Path $shaderDirectory $rayQueryRelative
    foreach ($pathToCheck in @($shaderDirectory, (Split-Path $rayQuery -Parent), $rayQuery)) {
        if ((Get-Item -LiteralPath $pathToCheck).Attributes -band [IO.FileAttributes]::ReparsePoint) {
            throw "Expected a private shader copy at $pathToCheck."
        }
    }
    $originalShader = [IO.File]::ReadAllBytes($rayQuery)
    $originalSource = [Text.Encoding]::UTF8.GetString($originalShader)
    $entry = [regex]::new('(void RayQueryCS\(COMPUTE_SHADER_INPUT\)\s*\{[\s\S]*?\bTraceRay\(pixel_context\);)')
    if ($entry.Matches($originalSource).Count -ne 1) { throw 'RayQueryCS insertion point changed.' }
    $sentinelSource = $entry.Replace($originalSource, {
        param($match)
        $match.Value + "`n" + @'
        if (all(inDispatchThreadID.xy < output_dimensions))
            ScreenColorUAV[inDispatchThreadID.xy] =
                float4((mConstants.mPixelDebugCoord.x & 1) ? 0.5 : 0.25, 0.5, 0.75, 1.0);
'@
    }, 1)
    $faultMarker = 'DXR_LIFECYCLE_RELOAD_FAULT'
    $faultySource = "#if ENTRY_POINT_RayQueryCS`n#error $faultMarker`n#endif`n" + $sentinelSource
    $report.executable = $Executable
    $report.workingDirectory = $WorkingDirectory
    $report.executableSha256 = (Get-FileHash -LiteralPath $Executable -Algorithm SHA256).Hash
    $report.rayQuerySha256 = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($originalShader))
    if (-not ('DXRLifecycleNative' -as [type])) { Add-Type -TypeDefinition $nativeSource }

    $trace = [DXRLifecycleTrace]::new()
    $trace.Start()
    $start = [Diagnostics.ProcessStartInfo]::new($Executable)
    $start.UseShellExecute = $false
    $start.WorkingDirectory = $runtime
    $process = [Diagnostics.Process]::Start($start)
    $trace.SetProcessId($process.Id)
    $null = Wait-Trace 0 '[CPUTimingScope] Startup takes'
    $window = Wait-Result 'renderer window' {
        $process.Refresh()
        if ($process.MainWindowHandle -ne [IntPtr]::Zero) { $process.MainWindowHandle }
    }
    $initialSize = Wait-Result 'startup client size' { Get-ClientSize }
    $startupImage = Save-Capture 'startup' $initialSize -AllowBlack
    if ($startupImage.nonblack -eq 0) {
        Start-Sleep -Seconds 1
        $null = Save-Capture 'startup-ready' $initialSize
    }
    $report.checks.startup = $true

    if (![DXRLifecycleNative]::Resize($window, 560, 400)) {
        throw 'Could not request renderer resize.'
    }
    $resized = Wait-Result 'resized client size' {
        $size = Get-ClientSize
        if ($size -and ($size.width -ne $initialSize.width -or $size.height -ne $initialSize.height)) { $size }
    }
    $null = Save-Capture 'resized' $resized
    $report.checks.resize = $true

    Send-Key 0x57 180  # W
    $null = Save-Capture 'camera-moved' $resized
    Send-Key 0x75  # F6
    $null = Save-Capture 'camera-reset' $resized
    $movement = Measure-CaptureDelta 'resized' 'camera-moved'
    $reset = Measure-CaptureDelta 'resized' 'camera-reset'
    $imageTolerance = 1e-5 * [Math]::Max(1.0, $movement.referenceRms)
    $report.metrics.cameraMovementRmse = $movement.rmse
    $report.metrics.cameraResetRmse = $reset.rmse
    $report.metrics.viewRmseTolerance = $imageTolerance
    Assert-CameraReset $movement $reset $imageTolerance
    $report.checks.cameraMovementAndReset = $true

    $sceneTrace = $trace.Snapshot().Length
    Send-Key 0x73  # F4
    $null = Wait-Trace $sceneTrace '[CPUTimingScope] sLoadScene takes'
    $null = Save-Capture 'scene-reloaded' $resized
    $report.metrics.sceneReloadRmse = (Measure-CaptureDelta 'resized' 'scene-reloaded').rmse
    if ($report.metrics.sceneReloadRmse -gt $imageTolerance) {
        throw "F4 reloaded the scene, but RGB RMSE $($report.metrics.sceneReloadRmse) exceeds $imageTolerance."
    }
    $report.checks.sceneReload = $true

    $watcher = "Reload triggered by $rayQueryRelative"
    $reloadTrace = $trace.Snapshot().Length
    $ownsShader = $true
    [IO.File]::WriteAllText($rayQuery, $sentinelSource, [Text.UTF8Encoding]::new($false))
    $null = Wait-Trace $reloadTrace $watcher
    $null = Wait-Trace $reloadTrace '[RayQueryCS] takes'
    $sentinelImage = Save-Capture 'shader-sentinel' $resized
    if ($sentinelImage.sentinel -ne $sentinelImage.count) { throw 'The valid reload did not install the sentinel shader.' }
    $report.checks.validReload = $true

    Send-Key 0x27  # Right Arrow updates the inspected pixel
    $inspectImage = Save-Capture 'inspection-coordinate' $resized
    if ($inspectImage.sentinel -ne $inspectImage.count -or
        $inspectImage.inspectorOdd -ne ($inspectImage.count - $sentinelImage.inspectorOdd)) {
        throw 'The inspection arrow did not update the GPU pixel coordinate.'
    }
    $report.checks.inspectionCoordinate = $true

    $faultTrace = $trace.Snapshot().Length
    [IO.File]::WriteAllText($rayQuery, $faultySource, [Text.UTF8Encoding]::new($false))
    $null = Wait-Trace $faultTrace $watcher
    $null = Wait-Trace $faultTrace $faultMarker
    $retainedImage = Save-Capture 'shader-fault-retained' $resized
    if ($retainedImage.sha256 -ne $inspectImage.sha256) { throw 'The failed reload did not retain the last good shader.' }
    $report.checks.failedReloadRetention = $true

    $repairTrace = $trace.Snapshot().Length
    [IO.File]::WriteAllBytes($rayQuery, $originalShader)
    $ownsShader = $false
    $null = Wait-Trace $repairTrace $watcher
    $null = Wait-Trace $repairTrace '[RayQueryCS] takes'
    $repairedImage = Save-Capture 'shader-restored' $resized
    if ($repairedImage.sentinel -eq $repairedImage.count) { throw 'The repaired shader did not replace the sentinel.' }
    $report.metrics.shaderRestoreRmse = (Measure-CaptureDelta 'scene-reloaded' 'shader-restored').rmse
    if ($report.metrics.shaderRestoreRmse -gt $imageTolerance) {
        throw "Restored shader RGB RMSE $($report.metrics.shaderRestoreRmse) exceeds $imageTolerance."
    }
    $report.checks.repairedShader = $true

    if (!$process.CloseMainWindow() -or !$process.WaitForExit($TimeoutSeconds * 1000)) {
        throw 'The renderer did not shut down after WM_CLOSE.'
    }
    if ($process.ExitCode -ne 0) { throw "Renderer shutdown returned $($process.ExitCode)." }
    $report.checks.shutdown = $true
    $report.status = 'PASS'
} catch {
    $report.status = 'FAIL'
    $report.error = $_.Exception.Message
    throw
} finally {
    $passed = $report.status -eq 'PASS'
    $cleanupErrors = [Collections.Generic.List[string]]::new()
    if ($process) {
        Invoke-Cleanup 'Stop renderer' {
            if (!$process.HasExited) {
                [void]$process.CloseMainWindow()
                if (!$process.WaitForExit(5000)) {
                    $process.Kill()
                    if (!$process.WaitForExit(5000)) { throw 'Renderer did not exit after kill.' }
                }
            }
        }
        Invoke-Cleanup 'Dispose renderer handle' { $process.Dispose() }
    }
    if ($ownsShader) {
        Invoke-Cleanup 'Restore scratch shader' { [IO.File]::WriteAllBytes($rayQuery, $originalShader) }
    }
    if ($trace) {
        Invoke-Cleanup 'Save debug trace' {
            $trace.Snapshot() | Set-Content -LiteralPath (Join-Path $run 'renderer-trace.txt') -Encoding UTF8
        }
        Invoke-Cleanup 'Dispose debug trace' { $trace.Dispose() }
    }
    if ($cleanupErrors.Count) {
        $report.cleanupErrors = $cleanupErrors.ToArray()
        if ($passed) {
            $report.status = 'FAIL'
            $report.error = 'Lifecycle cleanup failed.'
        }
    }
    $reportPath = Join-Path $run 'report.json'
    try {
        $report | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath $reportPath -Encoding UTF8
        Write-Host "$($report.status) render lifecycle. Report $reportPath"
    } catch {
        if ($passed) { throw }
        Write-Warning "Could not write lifecycle report $($reportPath): $($_.Exception.Message)"
    }
    if ($passed -and $cleanupErrors.Count) { throw "$($report.error) See $reportPath." }
}
