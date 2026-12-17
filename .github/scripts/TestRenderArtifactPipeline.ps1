[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
$repo = Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
$selector = Join-Path $PSScriptRoot 'SelectRenderBaseline.ps1'
$harness = Join-Path $repo 'Misc\RenderRegression.ps1'
$casesPath = Join-Path $repo 'Misc\RenderCases.json'
$baselineName = & $selector
if ([string]::IsNullOrWhiteSpace($baselineName)) { throw 'No complete committed render baseline was selected.' }
if (!(Test-Path -LiteralPath $harness -PathType Leaf)) { throw "Render comparison harness is missing: $harness" }
$caseData = Get-Content -LiteralPath $casesPath -Raw | ConvertFrom-Json
$defaultCases = @($caseData.cases | Where-Object { $_.default -eq $true })
$baselineDir = Join-Path (Join-Path $repo 'Misc\RenderBaselines') $baselineName
$referenceSpec = $defaultCases | Where-Object { $_.name -eq 'cornell-surface' }
if (!$referenceSpec) { throw 'The default cases must include cornell-surface for the artifact controls.' }
$referenceManifest = Get-Content -LiteralPath (Join-Path (Join-Path $baselineDir $referenceSpec.name) 'manifest.json') -Raw | ConvertFrom-Json
$width = [int]$referenceManifest.width
$height = [int]$referenceManifest.height
$settledFrames = [int]$referenceManifest.settledFrames
$runRoot = Join-Path $repo ('.validation\ci-render-artifact-tests\' + [guid]::NewGuid().ToString('N'))
$passStore = Join-Path $runRoot 'identical'
$failureStore = Join-Path $runRoot 'synthetic-failure'
$candidateDir = Join-Path $runRoot 'candidate'
[void][IO.Directory]::CreateDirectory($runRoot)
[void][IO.Directory]::CreateDirectory($candidateDir)
Copy-Item -Path (Join-Path $baselineDir '*') -Destination $candidateDir -Recurse -Force

function Invoke-ArtifactCompare([string]$store, [string]$candidate, [int]$expectedExitCode) {
    $command = Get-Command pwsh -CommandType Application -ErrorAction Stop
    $startInfo = [Diagnostics.ProcessStartInfo]::new($command.Source)
    $startInfo.UseShellExecute = $false
    $startInfo.CreateNoWindow = $true
    $startInfo.WorkingDirectory = $repo
    $startInfo.RedirectStandardOutput = $true
    $startInfo.RedirectStandardError = $true
    $arguments = @(
        '-NoLogo','-NoProfile','-File',$harness,
        '-Mode','CompareArtifacts','-BaselineDir',$baselineDir,'-CandidateDir',$candidate,
        '-Store',$store,'-Case','All','-Width',"$width",'-Height',"$height",
        '-SettledFrames',"$settledFrames",'-WorkingDirectory',$repo
    )
    foreach ($argument in $arguments) { [void]$startInfo.ArgumentList.Add([string]$argument) }
    $process = [Diagnostics.Process]::Start($startInfo)
    $stdoutTask = $process.StandardOutput.ReadToEndAsync()
    $stderrTask = $process.StandardError.ReadToEndAsync()
    $process.WaitForExit()
    $stdout = $stdoutTask.GetAwaiter().GetResult()
    $stderr = $stderrTask.GetAwaiter().GetResult()
    if ($stdout) { Write-Host $stdout.TrimEnd() }
    if ($stderr) { Write-Host $stderr.TrimEnd() }
    if ($process.ExitCode -ne $expectedExitCode) {
        throw "CompareArtifacts exit code $($process.ExitCode), expected $expectedExitCode."
    }
    return $process.ExitCode
}

function Get-Report([string]$store, [string]$expectedStatus, [string]$expectedDifferenceText) {
    $runs = Join-Path $store 'runs'
    if (!(Test-Path -LiteralPath $runs -PathType Container)) { throw "Comparison reports missing: $runs" }
    $reports = @(Get-ChildItem -LiteralPath $runs -Recurse -File -Filter 'report.json')
    if ($reports.Count -ne 1) { throw "Expected one report.json under $runs, found $($reports.Count)." }
    $jsonPath = $reports[0].FullName
    $htmlPath = Join-Path $reports[0].DirectoryName 'report.html'
    if (!(Test-Path -LiteralPath $htmlPath -PathType Leaf)) { throw "Visual report missing: $htmlPath" }
    $report = Get-Content -LiteralPath $jsonPath -Raw | ConvertFrom-Json
    if ($report.status -ne $expectedStatus -or $report.cases.Count -ne $defaultCases.Count) {
        throw "Unexpected report status or case count in $jsonPath."
    }
    $html = Get-Content -LiteralPath $htmlPath -Raw
    if ($html -notmatch 'data:image/png;base64,' -or $html -notmatch [regex]::Escape($expectedDifferenceText)) {
        throw "Visual report does not contain the embedded image/difference view: $htmlPath"
    }
    return [pscustomobject]@{ json=$jsonPath; html=$htmlPath; report=$report }
}

$null = Invoke-ArtifactCompare $passStore $baselineDir 0
$pass = Get-Report $passStore 'PASS' 'Absolute RGB difference'
foreach ($coreCase in @('cornell-surface', 'cornell-medium')) {
    $case = $pass.report.cases | Where-Object { $_.name -eq $coreCase }
    if ($case.firstToSettled.status -ne 'PASS') {
        throw "Expected a passing first-to-settled change for $coreCase."
    }
}
$failedCase = [string]$referenceSpec.name
$caseDir = Join-Path $candidateDir $failedCase
$imagePath = Join-Path $caseDir 'first.rgba32f'
$bytes = [IO.File]::ReadAllBytes($imagePath)
$original = [single][BitConverter]::ToSingle($bytes,0)
$preExposure = [double]$referenceManifest.output.preExposure
if ([double]::IsNaN($original) -or [double]::IsInfinity($original) -or $preExposure -le 0) { throw 'Cannot create a finite synthetic image difference.' }
$replacement = [single]($original + ($preExposure * 10.0))
if ($replacement -eq $original) { $replacement = [single]($original + ($preExposure * 1000.0)) }
if ([double]::IsNaN($replacement) -or [double]::IsInfinity($replacement) -or $replacement -eq $original) { throw 'Synthetic pixel edit was not representable as a finite float.' }
[Array]::Copy([BitConverter]::GetBytes($replacement),0,$bytes,0,4)
[IO.File]::WriteAllBytes($imagePath,$bytes)
$null = Invoke-ArtifactCompare $failureStore $candidateDir 1
$failure = Get-Report $failureStore 'FAIL' 'Absolute RGB difference'
$failedCases = @($failure.report.cases | Where-Object { $_.status -ne 'PASS' })
if ($failedCases.Count -ne 1 -or $failedCases[0].name -ne $failedCase -or $failedCases[0].error) {
    throw 'Synthetic one-pixel control did not produce exactly one numeric case failure.'
}
$relationFailures = @($failure.report.stageSensitivity | Where-Object { $_.status -ne 'PASS' })
if ($relationFailures.Count -ne 0) { throw 'Synthetic one-pixel control unexpectedly changed a stage relation.' }

function Test-CaptureFailure([string]$store, [string]$expectedError, [string]$expectedChangeStatus) {
    $null = Invoke-ArtifactCompare $store $candidateDir 1
    $failure = Get-Report $store 'FAIL' $expectedError
    $case = $failure.report.cases | Where-Object { $_.name -eq $failedCase }
    if ($case.status -ne 'FAIL' -or $case.error -notlike "$expectedError*") {
        throw "Expected '$expectedError' for $failedCase but got '$($case.error)'."
    }
    if ($expectedChangeStatus -and $case.firstToSettled.status -ne $expectedChangeStatus) {
        throw "Expected first-to-settled status $expectedChangeStatus for $failedCase but got '$($case.firstToSettled.status)'."
    }
    return $failure.html
}

$referenceCaseDir = Join-Path $baselineDir $failedCase
Copy-Item -LiteralPath (Join-Path $referenceCaseDir 'first.rgba32f') -Destination $imagePath -Force
$settledPath = Join-Path $caseDir 'settled.rgba32f'
Copy-Item -LiteralPath $imagePath -Destination $settledPath -Force
$frozenReport = Test-CaptureFailure (Join-Path $runRoot 'frozen-accumulation') "First and settled images did not change enough for $failedCase" 'FAIL'

Copy-Item -LiteralPath (Join-Path $referenceCaseDir 'settled.rgba32f') -Destination $settledPath -Force
$referenceManifest.captures.settled.frameWeight = 0
$referenceManifest | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath (Join-Path $caseDir 'manifest.json') -Encoding UTF8
$weightReport = Test-CaptureFailure (Join-Path $runRoot 'wrong-accumulation-weight') 'Wrong settled Average accumulation weight:'

$summary = @(
    'Hosted artifact validation: identical baseline comparison PASS.'
    'Synthetic one-pixel comparison: expected numeric FAIL detected; test harness PASS.'
    'Frozen accumulation and wrong frame weight: expected capture failures detected.'
    "Visual reports: $($pass.html), $($failure.html), $frozenReport, $weightReport"
) -join [Environment]::NewLine
Write-Host $summary
if ($env:GITHUB_STEP_SUMMARY) { Add-Content -LiteralPath $env:GITHUB_STEP_SUMMARY -Value $summary }
