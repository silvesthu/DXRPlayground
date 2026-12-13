[CmdletBinding()]
param([switch]$AllowMissing)

$ErrorActionPreference = 'Stop'
$repo = Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
$baselineRoot = Join-Path $repo 'Misc\RenderBaselines'
$casesPath = Join-Path $repo 'Misc\RenderCases.json'

function No-Baseline([string]$message) {
    if ($AllowMissing) {
        Write-Host $message
        return
    }
    throw $message
}

if (!(Test-Path -LiteralPath $casesPath -PathType Leaf) -or !(Test-Path -LiteralPath $baselineRoot -PathType Container)) {
    No-Baseline 'No committed render cases or baseline directory is available.'
    return
}
$caseData = Get-Content -LiteralPath $casesPath -Raw | ConvertFrom-Json
if ($caseData.schemaVersion -ne 1) { throw 'Unsupported render case schema.' }
$defaultCases = @($caseData.cases | Where-Object { $_.default -eq $true })
if ($defaultCases.Count -eq 0) { throw 'The render case file has no default cases.' }

$preferredName = [string]$caseData.defaultBaseline
if (![string]::IsNullOrWhiteSpace($preferredName)) {
    if ($preferredName -notmatch '^[A-Za-z0-9][A-Za-z0-9_.-]*$' -or $preferredName -in @('.', '..')) {
        throw 'defaultBaseline must be one safe path component.'
    }
    $preferredPath = Join-Path $baselineRoot $preferredName
    if (!(Test-Path -LiteralPath $preferredPath -PathType Container)) {
        No-Baseline "The designated committed baseline is missing: $preferredName"
        return
    }
    $directories = @(Get-Item -LiteralPath $preferredPath)
} else {
    $directories = @(Get-ChildItem -LiteralPath $baselineRoot -Directory)
}

$candidates = [Collections.Generic.List[IO.DirectoryInfo]]::new()
foreach ($directory in $directories) {
    $valid = $true
    $width = $null; $height = $null; $settledFrames = $null
    foreach ($spec in $defaultCases) {
        $caseDir = Join-Path $directory.FullName $spec.name
        $manifestPath = Join-Path $caseDir 'manifest.json'
        if (!(Test-Path -LiteralPath $manifestPath -PathType Leaf)) { $valid = $false; break }
        try { $manifest = Get-Content -LiteralPath $manifestPath -Raw | ConvertFrom-Json } catch { $valid = $false; break }
        if ($manifest.schemaVersion -lt 1 -or $manifest.status -ne 'complete' -or $manifest.scene.preset -ne $spec.scene) { $valid = $false; break }
        if ($manifest.output.format -ne 'rgba32f' -or $manifest.output.linear -ne $true) { $valid = $false; break }
        if ($null -eq $width) { $width = [int]$manifest.width; $height = [int]$manifest.height; $settledFrames = [int]$manifest.settledFrames }
        if ($manifest.width -ne $width -or $manifest.height -ne $height -or $manifest.settledFrames -ne $settledFrames) { $valid = $false; break }
        $expectedBytes = [long]$width * $height * 16
        foreach ($frame in 'first','settled') {
            $imagePath = Join-Path $caseDir "$frame.rgba32f"
            if (!(Test-Path -LiteralPath $imagePath -PathType Leaf) -or (Get-Item -LiteralPath $imagePath).Length -ne $expectedBytes) { $valid = $false; break }
        }
        if (!$valid) { break }
    }
    if ($valid) { $candidates.Add($directory) }
}

if ($candidates.Count -eq 1) {
    Write-Output $candidates[0].Name
    return
}
if ($candidates.Count -eq 0) {
    No-Baseline 'No complete committed baseline covers every default render case.'
    return
}
No-Baseline "$($candidates.Count) complete baseline folders are ambiguous; set defaultBaseline to one approved project baseline."
