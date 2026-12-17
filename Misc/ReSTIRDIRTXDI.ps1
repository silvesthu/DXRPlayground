[CmdletBinding()]
param(
    [string]$Executable,
    [string]$Store,
    [string]$ScratchRoot,
    [string]$SdkRoot,
    [ValidateSet('All','Initial','Temporal','Spatial','Combined','ManyLight')][string]$Case = 'Initial',
    [int]$InitialSamples = 2,
    [int]$Width = 128,
    [int]$Height = 128,
    [int]$SettledFrames = 32,
    [int]$TimeoutSeconds = 180,
    [switch]$PrepareOnly
)

$ErrorActionPreference = 'Stop'
$repo = [IO.Path]::GetFullPath((Split-Path $PSScriptRoot -Parent)).TrimEnd('\')
function Resolve-InRepo([string]$path) {
    $full = if ([IO.Path]::IsPathRooted($path)) { [IO.Path]::GetFullPath($path) } else { [IO.Path]::GetFullPath((Join-Path $repo $path)) }
    if (!$full.StartsWith($repo + '\',[StringComparison]::OrdinalIgnoreCase)) { throw "Validation path must be inside DXRPlayground: $path" }
    return $full
}
if (!$Executable) { $Executable = 'build-cmake\Debug\DXRPlayground.exe' }
if (!$Store) { $Store = '.validation\RTXDIDifferential' }
if (!$ScratchRoot) { $ScratchRoot = '.validation\RTXDIScratch' }
if (!$SdkRoot) { $SdkRoot = '.validation\RTXDI-Library' }
$Executable = Resolve-InRepo $Executable
$Store = Resolve-InRepo $Store
$ScratchRoot = Resolve-InRepo $ScratchRoot
$sdk = Resolve-InRepo $SdkRoot
$runtime = $sdk
$driver = Join-Path $PSScriptRoot 'RenderRegression.ps1'
$caseMap = @{ All='group:di'; Initial='di-initial'; Temporal='di-temporal'; Spatial='di-spatial'; Combined='di-combined'; ManyLight='group:many-light' }
$selectedCase = $caseMap[$Case]
$adapter = Join-Path $PSScriptRoot 'RTXDIReservoirAdapter.h'
$expectedRuntime = 'd28e20f11c6bdd5a1cca273cfbad5e8493e4ba05'
$sdkUrl = 'https://github.com/NVIDIA-RTX/RTXDI-Library.git'
if (!(Test-Path -LiteralPath $Executable -PathType Leaf)) { throw "Executable not found: $Executable" }
if (!(Test-Path -LiteralPath $driver -PathType Leaf) -or !(Test-Path -LiteralPath $adapter -PathType Leaf)) { throw 'Missing agent validation support file' }
if ($InitialSamples -lt 1 -or $InitialSamples -gt 8) { throw 'InitialSamples must be in [1,8]' }
if (!(Test-Path -LiteralPath $sdk -PathType Container)) {
    [void](New-Item -ItemType Directory -Path (Split-Path $sdk -Parent) -Force)
    $stage = $sdk + '-fetch-' + [guid]::NewGuid().ToString('N').Substring(0,8)
    & git init -q $stage
    if ($LASTEXITCODE -ne 0) { throw 'Could not initialize project-local RTXDI checkout' }
    & git -C $stage remote add origin $sdkUrl
    if ($LASTEXITCODE -ne 0) { throw 'Could not set official RTXDI runtime remote' }
    & git -C $stage fetch --depth 1 origin $expectedRuntime
    if ($LASTEXITCODE -ne 0) { throw 'Could not fetch pinned RTXDI runtime commit' }
    & git -C $stage checkout --detach --quiet FETCH_HEAD
    if ($LASTEXITCODE -ne 0) { throw 'Could not check out pinned RTXDI runtime commit' }
    [IO.Directory]::Move($stage,$sdk)
}
$runtimeRevision = (& git -C $runtime rev-parse HEAD 2>$null)
if ($LASTEXITCODE -ne 0 -or $runtimeRevision -ne $expectedRuntime) { throw "RTXDI runtime commit differs from pin: $runtimeRevision" }
$changedIncludes = @(& git -C $runtime status --porcelain -- Include/Rtxdi 2>$null)
if ($LASTEXITCODE -ne 0 -or $changedIncludes.Count -ne 0) { throw 'Pinned RTXDI shader include tree has local changes or could not be checked' }
$rootRevision = $null

$stamp = (Get-Date).ToUniversalTime().ToString('yyyyMMddTHHmmssfffZ') + '-' + [guid]::NewGuid().ToString('N').Substring(0,8)
$scratch = Join-Path ([IO.Path]::GetFullPath($ScratchRoot)) $stamp
[void](New-Item -ItemType Directory -Path $scratch -ErrorAction Stop)
$shadow = Join-Path $scratch 'cwd'
$native = Join-Path $scratch 'native-cwd'
$runtimeDir = Join-Path (Split-Path ([IO.Path]::GetFullPath($Executable)) -Parent) 'D3D12'
foreach ($cwd in @($native,$shadow)) {
    [void](New-Item -ItemType Directory -Path $cwd -ErrorAction Stop)
    Copy-Item -LiteralPath (Join-Path $repo 'Shader') -Destination (Join-Path $cwd 'Shader') -Recurse -ErrorAction Stop
    if (Test-Path -LiteralPath $runtimeDir -PathType Container) {
        Copy-Item -LiteralPath $runtimeDir -Destination (Join-Path $cwd 'D3D12') -Recurse -ErrorAction Stop
    }
    [void](New-Item -ItemType Junction -Path (Join-Path $cwd 'Asset') -Target (Join-Path $repo 'Asset') -ErrorAction Stop)
}
$includeSource = Join-Path $runtime 'Include\Rtxdi'
$includeTarget = Join-Path $shadow 'Shader\Rtxdi'
Copy-Item -LiteralPath $includeSource -Destination $includeTarget -Recurse -ErrorAction Stop
$shadowAdapter = Join-Path $shadow 'Shader\Features\ReSTIR\Reservoir.h'
Copy-Item -LiteralPath $adapter -Destination $shadowAdapter -Force -ErrorAction Stop
$rayQuery = Join-Path $shadow 'Shader\Renderer\RayQuery.hpp'
$sourceText = [IO.File]::ReadAllText($rayQuery)
$needle = '#include "Features/ReSTIR/Reservoir.h"'
if ($sourceText.Split(@($needle),[StringSplitOptions]::None).Length -ne 2) { throw 'Expected RayQuery reservoir include is not unique' }
$guard = $needle + [Environment]::NewLine + '#ifndef RTXDI_ORACLE_ACTIVE' + [Environment]::NewLine + '#error RTXDI shadow adapter was not loaded' + [Environment]::NewLine + '#endif'
[IO.File]::WriteAllText($rayQuery,$sourceText.Replace($needle,$guard),[Text.UTF8Encoding]::new($false))
$variant = [ordered]@{
    kind='RTXDI reservoir algebra shadow'; sdkSource=$sdkUrl; sdkRuntime=$runtimeRevision
    native=$native; shadow=$shadow; adapterSha256=(Get-FileHash -LiteralPath $shadowAdapter -Algorithm SHA256).Hash
    nvidiaHeaderSha256=(Get-FileHash -LiteralPath (Join-Path $includeTarget 'DI\Reservoir.hlsli') -Algorithm SHA256).Hash
}
[IO.File]::WriteAllText((Join-Path $scratch 'variant.json'),($variant | ConvertTo-Json -Depth 5),[Text.UTF8Encoding]::new($false))
Write-Host "Prepared RTXDI shadow: $shadow"
if ($PrepareOnly) { exit 0 }

$powerShell = (Get-Process -Id $PID).Path
$common = @('-NoProfile','-ExecutionPolicy','Bypass','-File',$driver,
    '-Executable',([IO.Path]::GetFullPath($Executable)),
    '-InitialSamples',"$InitialSamples",'-Width',"$Width",'-Height',"$Height",
    '-SettledFrames',"$SettledFrames",'-TimeoutSeconds',"$TimeoutSeconds")
$baselineName = 'rtxdi-native-' + $Case.ToLowerInvariant() + '-' + $stamp
$baselineDir = Join-Path (Join-Path ([IO.Path]::GetFullPath($Store)) 'baselines') $baselineName
Write-Host "Recording native GPU baseline $baselineName"
& $powerShell @common -Mode Record -Store ([IO.Path]::GetFullPath($Store)) -Case $selectedCase -BaselineName $baselineName -WorkingDirectory $native
if ($LASTEXITCODE -ne 0) { throw 'Native GPU baseline failed; see the driver report' }

$needleWeight = 'mContributionWeight = mRTXDI.weightSum;'
$adapterText = [IO.File]::ReadAllText($shadowAdapter)
if ($adapterText.Split(@($needleWeight),[StringSplitOptions]::None).Length -ne 2) { throw 'RTXDI adapter weight assignment is not unique' }
[IO.File]::WriteAllText($shadowAdapter,$adapterText.Replace($needleWeight,'mContributionWeight = mRTXDI.weightSum * 2.0;'),[Text.UTF8Encoding]::new($false))
$proofStore = Join-Path $scratch 'negative-control'
$proofCase = if ($Case -eq 'All' -or $Case -eq 'ManyLight') { if ($Case -eq 'All') { 'di-initial' } else { 'many-light-initial' } } else { $selectedCase }
Write-Host 'Checking that the shadow shader changes live GPU output'
$env:DXRPLAYGROUND_RTXDI_ROOT_SHA = $rootRevision
$env:DXRPLAYGROUND_RTXDI_RUNTIME_SHA = $runtimeRevision
& $powerShell @common -Mode Compare -Store $proofStore -Case $proofCase -BaselineDir $baselineDir -WorkingDirectory $shadow -ComparisonKind rtxdi-algebra-differential
$proofExit = $LASTEXITCODE
Copy-Item -LiteralPath $adapter -Destination $shadowAdapter -Force -ErrorAction Stop
$proofReports = @(Get-ChildItem -LiteralPath (Join-Path $proofStore 'runs') -Filter report.json -File -Recurse -ErrorAction SilentlyContinue)
if ($proofExit -eq 0 -or $proofReports.Count -ne 1) { throw 'Shadow shader negative control did not produce one failing numeric report' }
$proof = Get-Content -LiteralPath $proofReports[0].FullName -Raw | ConvertFrom-Json
$numericFailure = @($proof.cases | Where-Object { !$_.error -and (($_.first -and $_.first.status -eq 'FAIL') -or ($_.settled -and $_.settled.status -eq 'FAIL')) })
if ($numericFailure.Count -eq 0) { throw 'Shadow negative control failed for a reason other than a rendered numeric difference' }

$proofDir = Join-Path ([IO.Path]::GetFullPath($Store)) 'proofs'
[void](New-Item -ItemType Directory -Path $proofDir -Force)
$proofSaved = Join-Path $proofDir "$baselineName-negative-control.json"
Copy-Item -LiteralPath $proofReports[0].FullName -Destination $proofSaved -ErrorAction Stop

Write-Host 'Comparing pinned NVIDIA reservoir algebra against the native live shader'
& $powerShell @common -Mode Compare -Store ([IO.Path]::GetFullPath($Store)) -Case $selectedCase -BaselineDir $baselineDir -WorkingDirectory $shadow -ComparisonKind rtxdi-algebra-differential
$comparisonExit = $LASTEXITCODE
Write-Host "Native baseline: $baselineDir"
Write-Host "Negative control proof: $proofSaved"
Write-Host "Shadow source and SDK provenance: $scratch"
if ($comparisonExit -ne 0) { exit 1 }
