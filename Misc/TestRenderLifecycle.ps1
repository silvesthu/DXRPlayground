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
$Executable = (Resolve-Path -LiteralPath $Executable).Path
$WorkingDirectory = (Resolve-Path -LiteralPath $WorkingDirectory).Path
$run = Join-Path ([IO.Path]::GetFullPath($Store)) ([guid]::NewGuid().ToString('N'))
$runtime = Join-Path $run 'runtime'
[void][IO.Directory]::CreateDirectory($runtime)
Copy-Item -LiteralPath (Join-Path $WorkingDirectory 'Shader') -Destination $runtime -Recurse
[void](New-Item -ItemType Junction -Path (Join-Path $runtime 'Asset') -Target (Join-Path $WorkingDirectory 'Asset'))
$rayQuery = Join-Path $runtime 'Shader\RayQuery.hpp'
foreach ($pathToCheck in @((Join-Path $runtime 'Shader'), $rayQuery)) {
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

if (-not ('DXRLifecycleNative' -as [type])) {
    Add-Type -TypeDefinition @'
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
        reader?.GetAwaiter().GetResult();
        ready.Set();
        cancel.Dispose();
        data.Dispose();
        ready.Dispose();
        memory.Dispose();
    }
}

public static class DXRLifecycleImage
{
    public static object Read(string path)
    {
        using var stream = File.OpenRead(path);
        using var input = new BinaryReader(stream);
        if (input.ReadUInt32() != 0x20534444 || input.ReadUInt32() != 124)
            throw new InvalidDataException("Expected a DDS header.");
        stream.Position = 12;
        int height = input.ReadInt32();
        int width = input.ReadInt32();
        stream.Position = 84;
        uint fourCC = input.ReadUInt32();
        const int rgba32Float = 2;
        const int rgba16Float = 10;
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
        float ReadComponent() => format == rgba32Float ? input.ReadSingle() : (float)BitConverter.UInt16BitsToHalf(input.ReadUInt16());
        int nonblack = 0, nonfinite = 0, sentinel = 0, inspectorOdd = 0;
        for (int i = 0; i < count; i++)
        {
            float r = ReadComponent(), g = ReadComponent(), b = ReadComponent(), a = ReadComponent();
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
        stream.Position = dataOffset;
        return new {
            width, height, count, format, nonblack, nonfinite, sentinel, inspectorOdd,
            sha256 = Convert.ToHexString(SHA256.HashData(stream))
        };
    }
}
'@
}

$report = [ordered]@{
    status = 'RUNNING'
    executable = $Executable
    executableSha256 = (Get-FileHash -LiteralPath $Executable -Algorithm SHA256).Hash
    workingDirectory = $WorkingDirectory
    runtime = $runtime
    rayQuerySha256 = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($originalShader))
    captures = [ordered]@{}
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
        $trace.Snapshot() | Select-Object -Skip $From | Where-Object { $_.Contains($Text) } | Select-Object -First 1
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

try {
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
    $resizedImage = Save-Capture 'resized' $resized
    $report.checks.resize = $true

    Send-Key 0x57 180  # W
    $movedImage = Save-Capture 'camera-moved' $resized
    Send-Key 0x75  # F6
    $resetImage = Save-Capture 'camera-reset' $resized
    if ($movedImage.sha256 -eq $resizedImage.sha256 -or $movedImage.sha256 -eq $resetImage.sha256) {
        throw 'Camera movement/reset did not change rendered pixels.'
    }
    $report.checks.cameraMovementAndReset = $true
    $report.checks.cameraResetExact = $resetImage.sha256 -eq $resizedImage.sha256

    $sceneTrace = $trace.Snapshot().Length
    Send-Key 0x73  # F4
    $null = Wait-Trace $sceneTrace '[CPUTimingScope] sLoadScene takes'
    $sceneImage = Save-Capture 'scene-reloaded' $resized
    $report.checks.sceneReload = $true

    $watcher = 'Reload triggered by RayQuery.hpp'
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
    $report.checks.repairedShader = $true
    $report.checks.restoredImageExact = $repairedImage.sha256 -eq $sceneImage.sha256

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
    if ($process -and !$process.HasExited) {
        [void]$process.CloseMainWindow()
        if (!$process.WaitForExit(5000)) { $process.Kill() }
    }
    if ($trace) {
        $trace.Snapshot() | Set-Content -LiteralPath (Join-Path $run 'renderer-trace.txt') -Encoding UTF8
        $trace.Dispose()
    }
    if ($ownsShader) { [IO.File]::WriteAllBytes($rayQuery, $originalShader) }
    if ($process) { $process.Dispose() }
    $reportPath = Join-Path $run 'report.json'
    $report | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath $reportPath -Encoding UTF8
    Write-Host "$($report.status) render lifecycle. Report $reportPath"
}
