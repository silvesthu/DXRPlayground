[CmdletBinding()]
param([string]$BaselineDir,[string]$OutputRoot)

$ErrorActionPreference='Stop'
$repo=[IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..'))
if(!$BaselineDir){$BaselineDir=Join-Path $repo 'Misc\RenderBaselines\agent-generic-all-64px-8f-r2'}
if(!$OutputRoot){$OutputRoot=Join-Path $repo '.validation\ci-di-correctness-self-check'}
function Require([bool]$condition,[string]$message){if(!$condition){throw $message}}
function Save-Json([string]$path,$value){[IO.File]::WriteAllText($path,(ConvertTo-Json -InputObject $value -Depth 16),[Text.UTF8Encoding]::new($false))}
$casePath=Join-Path $repo 'Misc\DICorrectnessCases.json'
$analyzer=Join-Path $repo 'Misc\TestDICorrectness.ps1'
Require (Test-Path -LiteralPath $casePath -PathType Leaf) 'DI correctness case file missing.'
Require (Test-Path -LiteralPath $analyzer -PathType Leaf) 'DI correctness analyzer missing.'
$spec=(Get-Content -LiteralPath $casePath -Raw|ConvertFrom-Json).cases|Where-Object{$_.name -eq 'spatial-support'}|Select-Object -First 1
Require ($null -ne $spec -and @($spec.seeds).Count -eq 8) 'Expected eight-seed spatial-support case.'
$initial=Join-Path $BaselineDir 'di-spatial-initial'
$spatial=Join-Path $BaselineDir 'di-spatial'
foreach($source in @($initial,$spatial)){
    foreach($name in @('manifest.json','first.rgba32f','settled.rgba32f')){
        Require (Test-Path -LiteralPath (Join-Path $source $name) -PathType Leaf) "Committed GPU source missing: $source/$name"
    }
}
$initialManifest=Get-Content -LiteralPath (Join-Path $initial 'manifest.json') -Raw|ConvertFrom-Json
$spatialManifest=Get-Content -LiteralPath (Join-Path $spatial 'manifest.json') -Raw|ConvertFrom-Json
Require ($initialManifest.scene.preset -eq $spec.scene -and $spatialManifest.scene.preset -eq $spec.scene) 'Stored scene mismatch.'
Require ($initialManifest.width -eq $spec.width -and $initialManifest.height -eq $spec.height -and $initialManifest.settledFrames -eq $spec.settledFrames) 'Stored image dimensions mismatch.'
$root=Join-Path $OutputRoot ('self-check-'+[guid]::NewGuid().ToString('N').Substring(0,8))
[void](New-Item -ItemType Directory -Path $root -ErrorAction Stop)
function Make-Capture([string]$run,[string]$mode,[int]$seed,[string]$source,[int]$samples,[bool]$reference,[int]$temporal,[int]$spatialCount){
    $folder=Join-Path $run ("captures\$mode\seed-{0:d4}" -f $seed)
    [void](New-Item -ItemType Directory -Path $folder -Force)
    foreach($name in @('first.rgba32f','settled.rgba32f')){
        $bytes=[IO.File]::ReadAllBytes((Join-Path $source $name))
        Require ($bytes.Length -eq $spec.width*$spec.height*16) "Stored image size mismatch: $source/$name"
        if($seed -gt 0){
            # Outside both ROIs. This distinct marker tests seed-record uniqueness; it is not a new GPU sample.
            $value=[BitConverter]::ToSingle($bytes,0)
            $marker=[BitConverter]::GetBytes([single]($value+$seed*0.000001))
            [Array]::Copy($marker,0,$bytes,0,4)
        }
        [IO.File]::WriteAllBytes((Join-Path $folder $name),$bytes)
    }
    $m=Get-Content -LiteralPath (Join-Path $source 'manifest.json') -Raw|ConvertFrom-Json
    $m.effectiveConfig.restirEnabled=(-not $reference)
    $m.effectiveConfig.initialSamples=1
    $m.effectiveConfig.temporalSamples=$temporal
    $m.effectiveConfig.spatialSamples=$spatialCount
    $m.effectiveConfig|Add-Member -NotePropertyName seedIndex -NotePropertyValue $seed -Force
    $m.effectiveConfig|Add-Member -NotePropertyName directReference -NotePropertyValue $reference -Force
    $m.effectiveConfig|Add-Member -NotePropertyName diReferenceSamples -NotePropertyValue $samples -Force
    Save-Json (Join-Path $folder 'manifest.json') $m
}
foreach($kind in @('pass','fail')){
    $run=Join-Path $root $kind
    [void](New-Item -ItemType Directory -Path $run)
    Save-Json (Join-Path $run 'case.json') $spec
    Save-Json (Join-Path $run 'provenance.json') ([ordered]@{
        caseFileSha256=(Get-FileHash -LiteralPath $casePath -Algorithm SHA256).Hash
        controlLabel='CONTROLLED ANALYZER SELF-CHECK: copied GPU images, synthetic seed markers and mode substitution. Not independent GPU correctness evidence.'
        sourceBaseline='Misc/RenderBaselines/agent-generic-all-64px-8f-r2'
    })
    foreach($seed in $spec.seeds){
        Make-Capture $run 'reference' $seed $initial 9 $true 0 0
        Make-Capture $run 'initial' $seed $initial 0 $false 0 0
        Make-Capture $run 'temporal' $seed $initial 0 $false 1 0
        $spatialSource=if($kind -eq 'fail'){$spatial}else{$initial}
        Make-Capture $run 'spatial' $seed $spatialSource 0 $false 0 8
        Make-Capture $run 'combined' $seed $spatialSource 0 $false 1 8
    }
    Make-Capture $run 'sanity-reference' 0 $initial 1 $true 0 0
    & $analyzer -Mode Analyze -RunDir $run
    $exit=$LASTEXITCODE
    $reportPath=Join-Path $run 'report.json'
    $htmlPath=Join-Path $run 'report.html'
    Require (Test-Path -LiteralPath $reportPath -PathType Leaf) "Analyzer report missing: $kind"
    Require (Test-Path -LiteralPath $htmlPath -PathType Leaf) "Visual report missing: $kind"
    $report=Get-Content -LiteralPath $reportPath -Raw|ConvertFrom-Json
    $html=Get-Content -LiteralPath $htmlPath -Raw
    Require ($html.Contains('CONTROLLED ANALYZER SELF-CHECK')) "Control label absent from HTML: $kind"
    if($kind -eq 'pass'){
        Require ($exit -eq 0 -and $report.status -eq 'PASS' -and @($report.stages|Where-Object{$_.status -ne 'PASS'}).Count -eq 0) 'Controlled PASS case was not accepted.'
    }else{
        Require ($exit -ne 0 -and $report.status -eq 'FAIL' -and $report.firstFailingStage -eq 'spatial') 'Controlled spatial failure was not detected.'
        $stage=@{};foreach($s in $report.stages){$stage[$s.name]=$s.status}
        Require ($stage.initial -eq 'PASS' -and $stage.temporal -eq 'PASS' -and $stage.spatial -eq 'FAIL' -and $stage.combined -eq 'FAIL') 'Controlled stage classification mismatch.'
    }
}
Write-Host "PASS controlled DI analyzer self-check: $root"
exit 0