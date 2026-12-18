#requires -Version 7.4
<#
.SYNOPSIS
Runs the Unreal Engine Sky Atmosphere and Mitsuba ground-truth checks independently.
.EXAMPLE
pwsh -File Misc/CheckReferenceHealth.ps1 -Executable build-cmake/Debug/DXRPlayground.exe
.NOTES
The Mitsuba check uses FFmpeg to decode the bundled linear EXR. Pass -FFmpeg,
set DXR_FFMPEG to its path, or make ffmpeg available on PATH.
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Executable,
    [string]$OutputDirectory,
    [string]$FFmpeg
)

$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $false
$Executable = (Resolve-Path -LiteralPath $Executable).Path
if (!$FFmpeg) { $FFmpeg = $env:DXR_FFMPEG }
if (!$OutputDirectory) {
    $runId = [datetime]::UtcNow.ToString('yyyyMMddTHHmmssfffZ')
    $OutputDirectory = Join-Path (Split-Path $PSScriptRoot -Parent) ".validation\references\$runId"
}
$OutputDirectory = [IO.Path]::GetFullPath($OutputDirectory, (Get-Location).Path)
if (Test-Path -LiteralPath $OutputDirectory) { throw "Output directory already exists: $OutputDirectory" }
[void][IO.Directory]::CreateDirectory($OutputDirectory)

$checks = @(
    @{ name = 'Unreal Engine Sky Atmosphere'; key = 'sky'; script = 'TestUnrealSkyAtmosphere.ps1' },
    @{ name = 'Mitsuba Cornell Box'; key = 'cornell'; script = 'TestMitsubaCornell.ps1' }
)
$pwsh = (Get-Process -Id $PID).Path
$results = foreach ($check in $checks) {
    $directory = Join-Path $OutputDirectory $check.key
    $log = Join-Path $OutputDirectory "$($check.key).log"
    $exitCode = 1
    $errorMessage = $null
    $status = 'NO REPORT'
    $report = $null
    try {
        $parameters = @(
            '-NoProfile', '-NonInteractive', '-File', (Join-Path $PSScriptRoot $check.script),
            '-Executable', $Executable, '-OutputDirectory', $directory
        )
        if ($FFmpeg -and $check.key -eq 'cornell') {
            $parameters += '-FFmpeg', (Resolve-Path -LiteralPath $FFmpeg).Path
        }
        & $pwsh @parameters *> $log
        $exitCode = $LASTEXITCODE
        if (Test-Path -LiteralPath (Join-Path $directory 'report.json')) {
            $report = "$($check.key)/report.json"
            $status = (Get-Content -LiteralPath (Join-Path $OutputDirectory $report) -Raw | ConvertFrom-Json).status
        }
    } catch {
        $errorMessage = $_.Exception.Message
    }
    $passed = $exitCode -eq 0 -and $status -eq 'PASS' -and !$errorMessage
    Write-Host "$($check.name) $status (exit $exitCode). Log: $log"
    [pscustomobject]@{
        name = $check.name
        status = $status
        exitCode = $exitCode
        passed = $passed
        report = $report
        log = "$($check.key).log"
        error = $errorMessage
    }
}
$status = if ($results | Where-Object { !$_.passed }) { 'FAIL' } else { 'PASS' }
$summary = [ordered]@{
    status = $status
    executableSha256 = (Get-FileHash -LiteralPath $Executable -Algorithm SHA256).Hash
    checks = $results
}
$summary | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath (Join-Path $OutputDirectory 'report.json') -Encoding utf8

$items = foreach ($result in $results) {
    $name = [Net.WebUtility]::HtmlEncode($result.name)
    $message = [Net.WebUtility]::HtmlEncode($result.status)
    $reportLink = if ($result.report) { '<a href="' + $result.report.Replace('.json', '.html') + '">Report</a> · ' }
    "<li><strong>$name</strong> $message (exit $($result.exitCode)) · $reportLink<a href=""$($result.log)"">Log</a></li>"
}
@"
<!doctype html><html lang="en"><meta charset="utf-8"><title>DXRPlayground external references</title>
<h1>External renderer references</h1><p>Overall $status</p><ul>$($items -join '')</ul></html>
"@ | Set-Content -LiteralPath (Join-Path $OutputDirectory 'report.html') -Encoding utf8

Write-Host "$status external reference comparisons. Report: $(Join-Path $OutputDirectory 'report.json')"
if ($status -ne 'PASS') { exit 1 }
exit 0
