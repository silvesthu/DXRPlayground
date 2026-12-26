[CmdletBinding()]
param(
    [ValidateSet('Record', 'Compare', 'CompareArtifacts')][string]$Mode,
    [string]$Executable,
    [string]$WorkingDirectory,
    [string]$Store,
    [string]$CasesFile,
    [string]$ValidationFlag = '--validate',
    [string]$BaselineName,
    [string]$BaselineDir,
    [string]$CandidateDir,
    [string]$Case = 'All',
    [string]$ReportLabel,
    [int]$Width = 64,
    [int]$Height = 64,
    [int]$SettledFrames = 8,
    [int]$InitialSamples = 0,
    [ValidateSet('self-regression','rtxdi-algebra-differential')][string]$ComparisonKind = 'self-regression',
    [int]$TimeoutSeconds = 180,
    [double]$MeanTolerance = 0.00001,
    [double]$RmseTolerance = 0.0001,
    [double]$MaxTolerance = 0.001,
    [double]$SensitivityTolerance = 0.000001,
    [switch]$BitwiseLegacy
)

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'ShaderSourceProvenance.ps1')
$repo = [IO.Path]::GetFullPath((Split-Path $PSScriptRoot -Parent))
function Resolve-RepoPath([string]$path) {
    if ([IO.Path]::IsPathRooted($path)) { return [IO.Path]::GetFullPath($path) }
    return [IO.Path]::GetFullPath((Join-Path $repo $path))
}
if (!$Store) { $Store = '.validation\RenderRegression' }
if (!$Executable) { $Executable = 'build-cmake\Debug\DXRPlayground.exe' }
if (!$CasesFile) { $CasesFile = 'Misc\RenderCases.json' }
$Executable = Resolve-RepoPath $Executable
$CasesFile = Resolve-RepoPath $CasesFile
$storePath = Resolve-RepoPath $Store
if (!$WorkingDirectory) { $WorkingDirectory = $repo }
$WorkingDirectory = Resolve-RepoPath $WorkingDirectory
if (!(Test-Path -LiteralPath $CasesFile -PathType Leaf)) { throw "Case file not found: $CasesFile" }
$caseData = Get-Content -LiteralPath $CasesFile -Raw | ConvertFrom-Json
if ($caseData.schemaVersion -ne 1) { throw 'Unsupported case file version.' }
$allCases = @($caseData.cases)
if ($allCases.Count -eq 0) { throw 'Case file has no cases.' }
$names = @{}
foreach ($spec in $allCases) {
    if ($spec.name -notmatch '^[A-Za-z0-9][A-Za-z0-9_-]*$' -or $names.ContainsKey($spec.name)) { throw "Invalid or duplicate case name: $($spec.name)" }
    $names[$spec.name] = $true
}
if ($Case -eq 'All') { $cases = @($allCases | Where-Object { $_.default -eq $true }) }
elseif ($Case.StartsWith('group:',[StringComparison]::OrdinalIgnoreCase)) {
    $group = $Case.Substring(6)
    $cases = @($allCases | Where-Object { $_.group -eq $group })
} else { $cases = @($allCases | Where-Object { $_.name -eq $Case }) }
if ($cases.Count -eq 0) { throw "No selected cases: $Case" }
if ($InitialSamples -gt 0) {
    foreach ($spec in $cases) { $spec.initial = $InitialSamples }
}
if (!$Mode) { throw 'Specify -Mode Record, Compare, or CompareArtifacts.' }
if ($BitwiseLegacy -and ($Mode -eq 'Record' -or !$BaselineDir -or $ComparisonKind -ne 'self-regression' -or $ValidationFlag -ne '--validate')) {
    throw '-BitwiseLegacy requires -Mode Compare or CompareArtifacts, --validate and -BaselineDir pointing to a known-good local replay run with report.json.'
}
if ($Width -lt 1 -or $Height -lt 1 -or $SettledFrames -lt 2 -or $TimeoutSeconds -lt 1 -or $InitialSamples -lt 0 -or $InitialSamples -gt 8) { throw 'Dimensions, frames, and timeout must be positive; settled frames must be at least 2.' }
if ($MeanTolerance -lt 0 -or $RmseTolerance -lt 0 -or $MaxTolerance -lt 0 -or $SensitivityTolerance -lt 0) { throw 'Tolerances must be nonnegative.' }
if ($Mode -eq 'Record' -and !$BaselineName) { throw 'Record requires an explicit new -BaselineName.' }
if ($Mode -eq 'Record' -and $BaselineDir) { throw 'Record uses -BaselineName under -Store, not a custom baseline path.' }
if ($BaselineName -and ($BaselineName -notmatch '^[A-Za-z0-9][A-Za-z0-9_.-]*$' -or $BaselineName -in @('.', '..'))) {
    throw 'BaselineName must be one safe path component.'
}
if ($Mode -in @('Record','Compare') -and !(Test-Path -LiteralPath $Executable -PathType Leaf)) { throw "Executable not found: $Executable" }
if ($Mode -in @('Record','Compare') -and !(Test-Path -LiteralPath $WorkingDirectory -PathType Container)) { throw "Working directory not found: $WorkingDirectory" }
if ($Mode -eq 'Compare' -and !$BaselineDir -and !$BaselineName) {
    $defaultBaseline = [string]$caseData.defaultBaseline
    if ($defaultBaseline -notmatch '^[A-Za-z0-9][A-Za-z0-9_.-]*$' -or $defaultBaseline -in @('.', '..')) { throw 'Case file has no safe default baseline name.' }
    $BaselineDir = Join-Path $repo (Join-Path 'Misc\RenderBaselines' $defaultBaseline)
}
if ($Mode -eq 'CompareArtifacts' -and (!$BaselineDir -or !$CandidateDir)) { throw 'CompareArtifacts requires -BaselineDir and -CandidateDir.' }
if (!$BaselineDir -and $BaselineName) { $BaselineDir = Join-Path (Join-Path $storePath 'baselines') $BaselineName }
if ($BaselineDir) { $BaselineDir = Resolve-RepoPath $BaselineDir }
if ($CandidateDir) { $CandidateDir = Resolve-RepoPath $CandidateDir }
if ($Mode -eq 'Record' -and (Test-Path -LiteralPath $BaselineDir)) { throw "Baseline already exists: $BaselineDir" }
if ($Mode -in @('Compare','CompareArtifacts') -and !(Test-Path -LiteralPath $BaselineDir -PathType Container)) { throw "Baseline directory not found: $BaselineDir" }
if ($Mode -eq 'CompareArtifacts' -and !(Test-Path -LiteralPath $CandidateDir -PathType Container)) { throw "Candidate directory not found: $CandidateDir" }

function Require([bool]$condition, [string]$message) {
    if (!$condition) { throw $message }
}
function Write-Json([string]$path, $value) {
    $json = ConvertTo-Json -InputObject $value -Depth 16
    [IO.File]::WriteAllText($path, $json + [Environment]::NewLine, [Text.UTF8Encoding]::new($false))
}
function New-RunDirectory {
    $runs = Join-Path $storePath 'runs'
    [void](New-Item -ItemType Directory -Path $runs -Force)
    $id = (Get-Date).ToUniversalTime().ToString('yyyyMMddTHHmmssfffZ') + '-' + [guid]::NewGuid().ToString('N').Substring(0,8)
    $path = Join-Path $runs $id
    [void](New-Item -ItemType Directory -Path $path -ErrorAction Stop)
    return $path
}
function Get-Provenance {
    $revision = $null; $dirty = $null; $gpu = @(); $hash = $null
    try {
        $revision = (& git -C $repo rev-parse HEAD 2>$null | Select-Object -First 1)
        if ($revision -notmatch '^[0-9a-fA-F]{40}$') { $revision = $null }
        $changes = @(& git -C $repo status --porcelain --untracked-files=no 2>$null)
        $dirty = ($changes.Count -gt 0)
    } catch {}
    try { $gpu = @(Get-CimInstance Win32_VideoController | ForEach-Object { [pscustomobject]@{ name=$_.Name; driver=$_.DriverVersion } }) } catch {}
    if (Test-Path -LiteralPath $Executable -PathType Leaf) { $hash = (Get-FileHash -LiteralPath $Executable -Algorithm SHA256).Hash }
    $shaderHashes = Get-DxrShaderSourceHashes $WorkingDirectory
    return [pscustomobject]@{
        gitRevision=$revision; gitDirty=$dirty; executable=[IO.Path]::GetFullPath($Executable)
        executableSha256=$hash; workingDirectory=$WorkingDirectory; shaderSha256=$shaderHashes
        rtxdiCheckoutRevision=$env:DXRPLAYGROUND_RTXDI_ROOT_SHA; rtxdiRuntimeRevision=$env:DXRPLAYGROUND_RTXDI_RUNTIME_SHA
        gpu=$gpu; machine=$env:COMPUTERNAME
        powerShell=$PSVersionTable.PSVersion.ToString()
    }
}

function Read-Rgba([string]$path, [long]$expectedBytes) {
    Require (Test-Path -LiteralPath $path -PathType Leaf) "Missing image: $path"
    Require ((Get-Item -LiteralPath $path).Length -eq $expectedBytes) "Partial image: $path"
    $stream = [IO.File]::OpenRead($path)
    $reader = [IO.BinaryReader]::new($stream)
    $count = [int]($expectedBytes / 4)
    $values = [single[]]::new($count)
    $sumAbs = 0.0
    try {
        for ($i=0; $i -lt $count; $i++) {
            $v = $reader.ReadSingle()
            Require (![single]::IsNaN($v) -and ![single]::IsInfinity($v)) "Nonfinite image value at float index $i in $path"
            $values[$i] = $v
            if (($i % 4) -lt 3) { $sumAbs += [math]::Abs([double]$v) }
        }
    } finally { $reader.Dispose(); $stream.Dispose() }
    return [pscustomobject]@{ values=$values; meanAbsolute=$sumAbs/($Width*$Height*3) }
}
function Read-Case([string]$root, $spec, [bool]$fresh, [datetime]$started) {
    $dir = Join-Path $root $spec.name
    $manifestPath = Join-Path $dir 'manifest.json'
    Require (Test-Path -LiteralPath $manifestPath -PathType Leaf) "Missing manifest: $manifestPath"
    if ($fresh) { Require ((Get-Item -LiteralPath $manifestPath).LastWriteTimeUtc -ge $started.AddSeconds(-2)) "Stale manifest: $manifestPath" }
    $m = Get-Content -LiteralPath $manifestPath -Raw | ConvertFrom-Json
    Require ($m.schemaVersion -ge 1 -and $m.status -eq 'complete') "Incomplete capture: $manifestPath"
    Require ($m.scene.preset -eq $spec.scene) "Wrong scene: $manifestPath"
    Require (![string]::IsNullOrWhiteSpace([string]$m.scene.sourcePath)) "Missing scene source path: $manifestPath"
    $sourcePath = [string]$m.scene.sourcePath
    if (![IO.Path]::IsPathRooted($sourcePath)) { $sourcePath = Join-Path $WorkingDirectory $sourcePath }
    if ($fresh) { Require (Test-Path -LiteralPath $sourcePath -PathType Leaf) "Scene source asset missing: $sourcePath" }
    if ($spec.source) { Require ($sourcePath.Replace('/','\').EndsWith($spec.source.Replace('/','\'),[StringComparison]::OrdinalIgnoreCase)) "Unexpected scene source: $sourcePath" }
    Require ($m.width -eq $Width -and $m.height -eq $Height -and $m.settledFrames -eq $SettledFrames) "Wrong dimensions or frame count: $manifestPath"
    $c = $m.effectiveConfig
    Require ($c.restirEnabled -eq $spec.restirEnabled -and $c.sampleMode -eq $spec.sampleMode -and $c.initialSamples -eq $spec.initial -and $c.temporalSamples -eq $spec.temporal -and $c.spatialSamples -eq $spec.spatial) "Wrong render configuration: $manifestPath"
    if ($m.scene.dummyFallback -eq $true) { throw "Dummy scene fallback: $manifestPath" }
    if ($null -ne $spec.checks.minInstances) { Require ($m.scene.instanceCount -ge $spec.checks.minInstances) "Too few scene instances: $manifestPath" }
    if ($null -ne $spec.checks.minLights) { Require ($m.scene.lightCount -ge $spec.checks.minLights) "Too few scene lights: $manifestPath" }
    foreach ($field in @('sampleMode','accumulationMode','recursionDepthMax','seedPolicy')) {
        Require ($null -ne $c.$field -and "$($c.$field)".Length -gt 0) "Missing effectiveConfig.$($field): $manifestPath"
    }
    $checkAverageAccumulation = $spec.checks.averageAccumulation -eq $true
    if ($checkAverageAccumulation) {
        Require ($c.accumulationMode -ceq 'Average') "Expected Average accumulation: $manifestPath"
    }
    $o = $m.output
    Require ($o.format -eq 'rgba32f' -and $o.linear -eq $true) "Wrong output format or transfer: $manifestPath"
    Require ("$($o.endianness)".ToLowerInvariant().Contains('little')) "Wrong endianness: $manifestPath"
    Require ("$($o.rowOrder)".ToLowerInvariant().Contains('top')) "Wrong row order: $manifestPath"
    Require ($o.colorStage -eq 'ScreenColorTexture after Average accumulation and before composite/tonemap') "Wrong color stage: $manifestPath"
    Require ($null -ne $o.preExposure -and ![double]::IsNaN([double]$o.preExposure) -and [double]$o.preExposure -gt 0) "Invalid preExposure: $manifestPath"
    $expectedBytes = [long]$Width * $Height * 16
    $images = @{}
    foreach ($frame in @('first','settled')) {
        $capture = $m.captures.$frame
        $frameIndex = if ($frame -eq 'first') { 0 } else { $SettledFrames - 1 }
        $accumulated = if ($frame -eq 'first') { 1 } else { $SettledFrames }
        Require ($capture.frameIndex -eq $frameIndex -and $capture.accumulatedFrames -eq $accumulated) "Wrong $frame frame metadata: $manifestPath"
        if ($checkAverageAccumulation) {
            $expectedWeight = 1.0 / $accumulated
            $weightError = [Math]::Abs([double]$capture.frameWeight - $expectedWeight)
            Require ($null -ne $capture.frameWeight -and $weightError -le 1e-6) "Wrong $frame Average accumulation weight: expected $expectedWeight, got $($capture.frameWeight): $manifestPath"
        }
        Require ($capture.file -eq "$frame.rgba32f") "Wrong $frame image name: $manifestPath"
        $imagePath = Join-Path $dir $capture.file
        if ($fresh) { Require (Test-Path -LiteralPath $imagePath -PathType Leaf) "Missing image: $imagePath" }
        if ($fresh) { Require ((Get-Item -LiteralPath $imagePath).LastWriteTimeUtc -ge $started.AddSeconds(-2)) "Stale image: $imagePath" }
        $images[$frame] = Read-Rgba $imagePath $expectedBytes
        $mean = $images[$frame].meanAbsolute / [double]$o.preExposure
        if ($null -ne $spec.checks.minMeanAbsolute) { Require ($mean -ge $spec.checks.minMeanAbsolute) "RGB mean below case minimum: $imagePath" }
        if ($null -ne $spec.checks.maxMeanAbsolute) { Require ($mean -le $spec.checks.maxMeanAbsolute) "RGB mean above case maximum: $imagePath" }
        if ($null -ne $spec.checks.roi) {
            $roi = $spec.checks.roi
            Require ($roi.x -ge 0 -and $roi.y -ge 0 -and $roi.width -gt 0 -and $roi.height -gt 0 -and $roi.x + $roi.width -le $Width -and $roi.y + $roi.height -le $Height) "Invalid ROI for $($spec.name)"
            $roiSum = 0.0
            for ($y=$roi.y; $y -lt $roi.y+$roi.height; $y++) {
                for ($x=$roi.x; $x -lt $roi.x+$roi.width; $x++) {
                    $offset = ($y*$Width+$x)*4
                    for ($channel=0; $channel -lt 3; $channel++) { $roiSum += [double]$images[$frame].values[$offset+$channel] / [double]$o.preExposure }
                }
            }
            $roiMean = $roiSum / ($roi.width*$roi.height*3)
            if ($null -ne $roi.minMean) { Require ($roiMean -ge $roi.minMean) "ROI mean below minimum: $imagePath" }
            if ($null -ne $roi.maxMean) { Require ($roiMean -le $roi.maxMean) "ROI mean above maximum: $imagePath" }
        }
    }
    return [pscustomobject]@{ manifest=$m; first=$images.first; settled=$images.settled }
}
function Read-BitwiseRun([string]$dir, [string]$role) {
    $path = Join-Path $dir 'report.json'
    Require (Test-Path -LiteralPath $path -PathType Leaf) "Missing $role run report: $path. Use a recorded local Legacy replay run directory."
    $runReport = Get-Content -LiteralPath $path -Raw | ConvertFrom-Json
    Require ($runReport.schemaVersion -eq 1 -and $runReport.mode -in @('Record', 'Compare') -and
        ($role -ne 'baseline' -or $runReport.status -eq 'PASS')) "Invalid $role run report: $path"
    return $runReport
}

function Compare-FrameBits([string]$baseline, [string]$candidate) {
    $a = (Get-FileHash -LiteralPath $baseline -Algorithm SHA256).Hash
    $b = (Get-FileHash -LiteralPath $candidate -Algorithm SHA256).Hash
    $result = [ordered]@{ baselineSha256=$a; candidateSha256=$b; firstDifference=$null }
    if ($a -ne $b) {
        $before = [IO.File]::ReadAllBytes($baseline)
        $after = [IO.File]::ReadAllBytes($candidate)
        Require ($before.Length -eq $after.Length) 'Frame size changed during bitwise comparison'
        for ($offset = 0; $offset -lt $before.Length; $offset += 4) {
            $expected = [BitConverter]::ToUInt32($before, $offset)
            $actual = [BitConverter]::ToUInt32($after, $offset)
            if ($expected -eq $actual) { continue }
            $pixel = $offset -shr 4
            $result.firstDifference = [pscustomobject]@{
                x=$pixel % $Width; y=[int][math]::Floor($pixel / $Width)
                channel=[string]('RGBA'[($offset -shr 2) % 4])
                baselineWord=('0x{0:X8}' -f $expected); candidateWord=('0x{0:X8}' -f $actual)
            }
            break
        }
        Require ($null -ne $result.firstDifference) 'Frame bytes changed during bitwise comparison'
    }
    return [pscustomobject]$result
}

function Seed-Policy-Key($c) {
    $old = 'PixelContext::RandomSeed=(x*1973+y*9277+frameIndex*26699)|1; fresh process starts frameIndex at 0'
    $new = 'base=(x*1973+y*9277+frameIndex*26699)|1; nonzero seedIndex XORs seedIndex*0x9e3779b9; seedIndex=0 preserves base; fresh process starts frameIndex at 0'
    $seedIndex = if ($null -eq $c.seedIndex) { 0 } else { [int]$c.seedIndex }
    $reference = ($c.directReference -eq $true)
    $samples = if ($null -eq $c.diReferenceSamples) { 0 } else { [int]$c.diReferenceSamples }
    Require (($c.seedPolicy -ceq $old) -or ($c.seedPolicy -ceq $new)) 'Unknown seed policy'
    if ($c.seedPolicy -ceq $old) {
        Require ($seedIndex -eq 0 -and -not $reference -and $samples -eq 0) 'Legacy seed policy requires seed zero and no direct reference'
    }
    if ($seedIndex -eq 0 -and -not $reference -and $samples -eq 0) { return $old }
    return $new
}
function Config-Key($m, $spec) {
    $c = $m.effectiveConfig; $o = $m.output
    $key = [ordered]@{
        schemaVersion=$m.schemaVersion; scene=$m.scene.preset; sourcePath=$spec.source
        width=$m.width; height=$m.height; settledFrames=$m.settledFrames
        restirEnabled=$c.restirEnabled; initialSamples=$c.initialSamples
        temporalSamples=$c.temporalSamples; spatialSamples=$c.spatialSamples
        sampleMode=$c.sampleMode; accumulationMode=$c.accumulationMode
        recursionDepthMax=$c.recursionDepthMax; lightCount=$m.scene.lightCount; instanceCount=$m.scene.instanceCount; seedPolicy=(Seed-Policy-Key $c)
        seedIndex=if ($null -eq $c.seedIndex) { 0 } else { [int]$c.seedIndex }
        directReference=($c.directReference -eq $true); diReferenceSamples=if ($null -eq $c.diReferenceSamples) { 0 } else { [int]$c.diReferenceSamples }
        format=$o.format; channels=$o.channels; endianness=$o.endianness
        rowOrder=$o.rowOrder; colorStage=$o.colorStage; linear=$o.linear; preExposure=$o.preExposure
        firstIndex=$m.captures.first.frameIndex; firstAccumulated=$m.captures.first.accumulatedFrames
        settledIndex=$m.captures.settled.frameIndex; settledAccumulated=$m.captures.settled.accumulatedFrames
    }
    return (ConvertTo-Json -InputObject $key -Compress -Depth 8)
}

function Measure-Images($a, $b, [double]$preExposure, [string]$difference) {
    Require ($a.values.Length -eq $b.values.Length) 'Image array length mismatch'
    $writer = $null
    if ($difference) {
        [void](New-Item -ItemType Directory -Path (Split-Path $difference -Parent) -Force)
        $writer = [IO.BinaryWriter]::new([IO.File]::Create($difference))
    }
    $sumA = 0.0; $sumB = 0.0; $sumSq = 0.0; $maxAbs = 0.0
    $maxX = 0; $maxY = 0; $maxChannel = 0
    try {
        for ($i=0; $i -lt $a.values.Length; $i+=4) {
            for ($channel=0; $channel -lt 3; $channel++) {
                $av = [double]$a.values[$i+$channel] / $preExposure
                $bv = [double]$b.values[$i+$channel] / $preExposure
                $delta = $bv - $av
                $sumA += $av; $sumB += $bv; $sumSq += $delta*$delta
                if ([math]::Abs($delta) -gt $maxAbs) {
                    $maxAbs = [math]::Abs($delta)
                    $pixel = [int]($i/4); $maxX = $pixel % $Width
                    $maxY = [int][math]::Floor($pixel/$Width); $maxChannel = $channel
                }
                if ($writer) { $writer.Write([single]$delta) }
            }
            if ($writer) { $writer.Write([single]1) }
        }
    } finally { if ($writer) { $writer.Dispose() } }
    $samples = [double]$Width*$Height*3
    $meanDifference = ($sumB-$sumA)/$samples
    $rmse = [math]::Sqrt($sumSq/$samples)
    return [pscustomobject]@{
        units='linear-radiance-before-pre-exposure'
        baselineMean=$sumA/$samples; candidateMean=$sumB/$samples
        meanDifference=$meanDifference; rmse=$rmse; maxAbsoluteError=$maxAbs
        maxLocation=[pscustomobject]@{ x=$maxX; y=$maxY; channel=@('R','G','B')[$maxChannel] }
        difference=$difference
        thresholds=[pscustomobject]@{ meanAbsolute=$MeanTolerance; rmse=$RmseTolerance; maxAbsolute=$MaxTolerance }
        status=if ([math]::Abs($meanDifference) -le $MeanTolerance -and $rmse -le $RmseTolerance -and $maxAbs -le $MaxTolerance) { 'PASS' } else { 'FAIL' }
    }
}
function Invoke-Capture([string]$run, $spec) {
    $caseDir = Join-Path $run $spec.name
    Require (!(Test-Path -LiteralPath $caseDir)) "Output case directory already exists: $caseDir"
    $stdout = Join-Path $run "$($spec.name).stdout.txt"
    $stderr = Join-Path $run "$($spec.name).stderr.txt"
    $enabled = if ($spec.restirEnabled) { '1' } else { '0' }
    $cliArgs = @('-headless',$ValidationFlag,'--output',$caseDir,
        '--scene',$spec.scene,'--width',"$Width",'--height',"$Height",
        '--initial',"$($spec.initial)",'--temporal',"$($spec.temporal)",'--spatial',"$($spec.spatial)",
        '--settled-frames',"$SettledFrames",'--restir-enabled',$enabled,'--sample-mode',$spec.sampleMode)
    $startInfo = [Diagnostics.ProcessStartInfo]::new()
    $startInfo.FileName = [IO.Path]::GetFullPath($Executable)
    $startInfo.WorkingDirectory = $WorkingDirectory
    $startInfo.UseShellExecute = $false
    $startInfo.CreateNoWindow = $true
    $startInfo.WindowStyle = [Diagnostics.ProcessWindowStyle]::Hidden
    $startInfo.RedirectStandardOutput = $true
    $startInfo.RedirectStandardError = $true
    if ($null -ne $startInfo.GetType().GetProperty('ArgumentList')) {
        foreach ($argument in $cliArgs) { [void]$startInfo.ArgumentList.Add($argument) }
    } else {
        $startInfo.Arguments = (($cliArgs | ForEach-Object {
            if ($_ -match '[\s"]') { '"' + $_.Replace('"','\"') + '"' } else { $_ }
        }) -join ' ')
    }
    $process = [Diagnostics.Process]::new()
    $process.StartInfo = $startInfo
    $started = [datetime]::UtcNow
    $timer = [Diagnostics.Stopwatch]::StartNew()
    $exitCode = $null
    try {
        Require ($process.Start()) "Could not launch renderer: $Executable"
        $outTask = $process.StandardOutput.ReadToEndAsync()
        $errTask = $process.StandardError.ReadToEndAsync()
        if (!$process.WaitForExit($TimeoutSeconds * 1000)) {
            $process.Kill()
            $process.WaitForExit()
            throw "Renderer timeout after $TimeoutSeconds seconds"
        }
        $process.WaitForExit()
        $exitCode = $process.ExitCode
        [IO.File]::WriteAllText($stdout,$outTask.GetAwaiter().GetResult(),[Text.UTF8Encoding]::new($false))
        [IO.File]::WriteAllText($stderr,$errTask.GetAwaiter().GetResult(),[Text.UTF8Encoding]::new($false))
        Require ($null -ne $exitCode -and $exitCode -eq 0) "Renderer exit $exitCode; logs: $stdout, $stderr"
    } finally { $timer.Stop(); $process.Dispose() }
    return [pscustomobject]@{ capture=(Read-Case $run $spec $true $started); elapsedSeconds=$timer.Elapsed.TotalSeconds; stdout=$stdout; stderr=$stderr; exitCode=$exitCode }
}

[void](New-Item -ItemType Directory -Path $storePath -Force)
$run = New-RunDirectory
$replayBaseline = if ($BaselineName) { '-BaselineName ' + $BaselineName } else { '-BaselineDir "' + $BaselineDir + '"' }
$replay = 'powershell -NoProfile -ExecutionPolicy Bypass -File "' + $PSCommandPath + '" -Mode Compare ' + $replayBaseline + ' -Executable "' + $Executable + '" -Store "' + $storePath + '" -Case ' + $Case + ' -Width ' + $Width + ' -Height ' + $Height + ' -SettledFrames ' + $SettledFrames + ' -MeanTolerance ' + $MeanTolerance + ' -RmseTolerance ' + $RmseTolerance + ' -MaxTolerance ' + $MaxTolerance + ' -InitialSamples ' + $InitialSamples + ' -CasesFile "' + $CasesFile + '" -ValidationFlag ' + $ValidationFlag + ' -WorkingDirectory "' + $WorkingDirectory + '" -ComparisonKind ' + $ComparisonKind
$report = [ordered]@{
    schemaVersion=1; kind=$ComparisonKind; mode=$Mode; status='NOT RUN'
    startedUtc=[datetime]::UtcNow.ToString('o'); elapsedSeconds=0
    baseline=$BaselineDir; candidate=if ($Mode -eq 'CompareArtifacts') { $CandidateDir } else { $run }
    label=$ReportLabel
    replayCommand=$replay
    capture=[pscustomobject]@{ width=$Width; height=$Height; settledFrames=$SettledFrames; initialSamplesOverride=$InitialSamples; timeoutSeconds=$TimeoutSeconds; selectedCase=$Case; caseFile=[IO.Path]::GetFullPath($CasesFile); caseFileSha256=(Get-FileHash -LiteralPath $CasesFile -Algorithm SHA256).Hash; validationFlag=$ValidationFlag }
    thresholds=[pscustomobject]@{ units='linear-radiance-before-pre-exposure'; meanAbsolute=$MeanTolerance; rmse=$RmseTolerance; maxAbsolute=$MaxTolerance; sensitivity=$SensitivityTolerance }
    provenance=(Get-Provenance); cases=@(); stageSensitivity=@()
}
if ($Mode -eq 'Record') { $report.kind='regression-baseline'; $report.candidate=$BaselineDir }
if ($Mode -eq 'CompareArtifacts') { $report.kind='artifact-difference' }
if ($BitwiseLegacy) {
    $baselineRun = Read-BitwiseRun $BaselineDir 'baseline'
    $candidateRun = if ($Mode -eq 'CompareArtifacts') { Read-BitwiseRun $CandidateDir 'candidate' } else { $report }
    foreach ($record in @(@{role='baseline'; data=$baselineRun}, @{role='candidate'; data=$candidateRun})) {
        $runCapture = $record.data.capture
        foreach ($field in @('width', 'height', 'settledFrames', 'initialSamplesOverride', 'validationFlag', 'caseFileSha256')) {
            Require ($null -ne $runCapture.$field -and $runCapture.$field -ceq $report.capture.$field) "Bitwise Legacy $($record.role) run $field mismatch."
        }
        $provenance = $record.data.provenance
        Require ($provenance.machine -and $provenance.gpu -and
            $provenance.executableSha256 -match '^[0-9A-Fa-f]{64}$') "Missing Bitwise Legacy $($record.role) machine, GPU or executable provenance."
        foreach ($adapter in $provenance.gpu) {
            Require ($adapter.name -and $adapter.driver) "Missing Bitwise Legacy $($record.role) GPU name or driver."
        }
        if ($record.role -eq 'baseline' -or $Mode -eq 'CompareArtifacts') {
            foreach ($spec in $cases) {
                Require ($spec.name -in @($record.data.cases.name)) "Bitwise Legacy $($record.role) run did not capture $($spec.name)."
            }
        }
    }
    $beforeGpu = @($baselineRun.provenance.gpu | Sort-Object name,driver | ConvertTo-Json -Compress)
    $afterGpu = @($candidateRun.provenance.gpu | Sort-Object name,driver | ConvertTo-Json -Compress)
    Require ($baselineRun.provenance.machine -ieq $candidateRun.provenance.machine -and
        ($beforeGpu -join '') -ceq ($afterGpu -join '')) 'Bitwise Legacy requires matching recorded machine, GPU and driver.'
    $report.bitwiseLegacy = $true
    if ($Mode -eq 'CompareArtifacts') {
        $replay = $replay.Replace(' -Mode Compare ', ' -Mode CompareArtifacts ') + ' -CandidateDir "' + $CandidateDir + '"'
    }
    $report.replayCommand = $replay + ' -BitwiseLegacy'
}
$clock = [Diagnostics.Stopwatch]::StartNew()
$captures = @{}
$failed = $false; $fatal = $false
foreach ($spec in $cases) {
    $result = [ordered]@{
        name=$spec.name; scene=$spec.scene; group=$spec.group; restirEnabled=$spec.restirEnabled
        status='NOT RUN'; first=$null; settled=$null; firstToSettled=$null
        elapsedSeconds=$null; error=$null
    }
    try {
        if ($Mode -eq 'CompareArtifacts') { $current = Read-Case $CandidateDir $spec $false ([datetime]::MinValue) }
        else {
            $captureRun = Invoke-Capture $run $spec
            $current = $captureRun.capture
            $result.elapsedSeconds = $captureRun.elapsedSeconds
        }
        $captures[$spec.name] = $current
        $preExposure = [double]$current.manifest.output.preExposure
        $result.firstToSettled = Measure-Images $current.first $current.settled $preExposure ''
        $minimumChange = $spec.checks.minFirstSettledChange
        $result.firstToSettled.thresholds = [pscustomobject]@{ minFirstSettledChange = $minimumChange }
        $result.firstToSettled.status = 'MEASURED'
        if ($null -ne $minimumChange) {
            $changed = $result.firstToSettled.maxAbsoluteError -gt $minimumChange
            $result.firstToSettled.status = if ($changed) { 'PASS' } else { 'FAIL' }
            Require $changed "First and settled images did not change enough for $($spec.name)"
        }
        if ($Mode -eq 'Record') { $result.status='PASS' }
        else {
            $reference = Read-Case $BaselineDir $spec $false ([datetime]::MinValue)
            Require ((Config-Key $reference.manifest $spec) -eq (Config-Key $current.manifest $spec)) "Effective scene/configuration mismatch for $($spec.name)"
            $bitFailures = @()
            if ($BitwiseLegacy) {
                Require (!$reference.manifest.mitsuba -and !$current.manifest.mitsuba -and
                    ($current.manifest.output.channels -join '') -ceq 'RGBA' -and
                    $null -ne $reference.manifest.effectiveConfig.emissionBoost -and
                    $reference.manifest.effectiveConfig.emissionBoost -ceq $current.manifest.effectiveConfig.emissionBoost) "Bitwise Legacy capture format or configuration mismatch for $($spec.name)."
            }
            foreach ($frame in @('first','settled')) {
                $diff = Join-Path (Join-Path (Join-Path $run 'diff') $spec.name) "$frame.diff.rgba32f"
                $result[$frame] = Measure-Images $reference.$frame $current.$frame $preExposure $diff
                if ($BitwiseLegacy) {
                    Require ($null -ne $reference.manifest.captures.$frame.frameWeight -and
                        $reference.manifest.captures.$frame.frameWeight -ceq $current.manifest.captures.$frame.frameWeight) "Bitwise Legacy $frame frame weight mismatch for $($spec.name)."
                    $file = Join-Path $spec.name "$frame.rgba32f"
                    $bits = Compare-FrameBits (Join-Path $BaselineDir $file) (Join-Path $report.candidate $file)
                    $result[$frame] | Add-Member -NotePropertyName bitwise -NotePropertyValue $bits
                    $d = $bits.firstDifference
                    if ($d) { $bitFailures += "$frame mismatch at ($($d.x), $($d.y)) $($d.channel) $($d.baselineWord) -> $($d.candidateWord)" }
                }
            }
            if ($bitFailures.Count) { $result.error = "Bitwise Legacy $($spec.name) " + ($bitFailures -join ', ') }
            $result.status = if (!$bitFailures.Count -and $result.first.status -eq 'PASS' -and $result.settled.status -eq 'PASS') { 'PASS' } else { 'FAIL' }
        }
    } catch {
        $result.status='FAIL'; $result.error=$_.Exception.Message
        $fatal=$true
    }
    $report.cases += [pscustomobject]$result
    $summary = if ($result.error) { $result.error } elseif ($Mode -eq 'Record') { "first/settled change=$([math]::Round($result.firstToSettled.maxAbsoluteError,7))" } else { "first RMSE=$([math]::Round($result.first.rmse,7)), settled RMSE=$([math]::Round($result.settled.rmse,7))" }
    Write-Host "$($result.status) $($spec.name): $summary"
    if ($result.status -ne 'PASS') { $failed=$true }
    if ($fatal) { break }
}
if (!$fatal) {
    foreach ($pair in @($caseData.relations)) {
        if (!$captures.ContainsKey($pair.from) -or !$captures.ContainsKey($pair.to)) { continue }
        $a = $captures[$pair.from]; $b = $captures[$pair.to]
        $frame = [string]$pair.frame
        Require ($frame -in @('first','settled')) "Invalid relation frame: $frame"
        $threshold = [double]$pair.minMaxDifference
        Require ($threshold -ge 0) "Invalid relation threshold: $($pair.from) -> $($pair.to)"
        $sameScene = $a.manifest.scene.preset -eq $b.manifest.scene.preset
        $sameExposure = $a.manifest.output.preExposure -eq $b.manifest.output.preExposure
        if (!$sameScene -or !$sameExposure) { $failed=$true; $status='FAIL'; $distance=$null }
        else {
            $distance = Measure-Images $a.$frame $b.$frame ([double]$a.manifest.output.preExposure) ''
            $status = if ($distance.maxAbsoluteError -gt $threshold) { 'PASS' } else { 'FAIL' }
            if ($status -eq 'FAIL') { $failed=$true }
        }
        $report.stageSensitivity += [pscustomobject]@{
            scene=$a.manifest.scene.preset; from=$pair.from; to=$pair.to; frame=$frame; status=$status
            maxDifference=if ($distance) { $distance.maxAbsoluteError } else { $null }
            threshold=$threshold
        }
        Write-Host "$status stage sensitivity $($pair.from) -> $($pair.to) ($frame)"
    }
}
$done = @($report.cases | ForEach-Object { $_.name })
foreach ($spec in $cases) {
    if ($spec.name -notin $done) { $report.cases += [pscustomobject]@{ name=$spec.name; scene=$spec.scene; group=$spec.group; status='NOT RUN' } }
}
$clock.Stop()
$report.elapsedSeconds=$clock.Elapsed.TotalSeconds
$report.status=if ($failed) { 'FAIL' } else { 'PASS' }
$reportPath = Join-Path $run 'report.json'
Write-Json $reportPath $report
if (!$failed -and $Mode -eq 'Record') {
    $parent = Split-Path $BaselineDir -Parent
    [void](New-Item -ItemType Directory -Path $parent -Force)
    Require (!(Test-Path -LiteralPath $BaselineDir)) "Baseline appeared while recording: $BaselineDir"
    [IO.Directory]::Move($run, $BaselineDir)
    $reportPath = Join-Path $BaselineDir 'report.json'
}
$visualHelper = Join-Path $PSScriptRoot 'RenderRegressionVisual.ps1'
try {
    if (!(Test-Path -LiteralPath $visualHelper -PathType Leaf)) { throw "Visual report helper missing: $visualHelper" }
    & $visualHelper -ReportPath $reportPath
} catch {
    Write-Warning "Visual report unavailable: $($_.Exception.Message)"
}
Write-Host "$($report.status) $($report.kind) in $([math]::Round($report.elapsedSeconds,2)) s; report: $reportPath"
if ($failed) { exit 1 }
