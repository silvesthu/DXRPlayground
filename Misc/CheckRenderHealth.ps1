[CmdletBinding()]
param([string]$Executable,[string]$RegressionStore='.validation\RenderRegression',[string]$CorrectnessStore='.validation\DICorrectness')

$ErrorActionPreference='Stop'
$repo=[IO.Path]::GetFullPath((Split-Path $PSScriptRoot -Parent))
if(!$Executable){$Executable='build-cmake\Debug\DXRPlayground.exe'}
function Report-After([string]$store,[datetime]$started){
    $path=if([IO.Path]::IsPathRooted($store)){$store}else{Join-Path $repo $store}
    $runs=Join-Path $path 'runs'
    if(!(Test-Path -LiteralPath $runs)){return $null}
    $file=Get-ChildItem -LiteralPath $runs -Directory|Where-Object{$_.CreationTimeUtc -ge $started.AddSeconds(-1)}|Sort-Object CreationTimeUtc -Descending|Select-Object -First 1
    if($file){$report=Join-Path $file.FullName 'report.json';if(Test-Path -LiteralPath $report){return $report}}
    return $null
}
$regStart=[datetime]::UtcNow;$global:LASTEXITCODE=0
try{& (Join-Path $PSScriptRoot 'RenderRegression.ps1') -Mode Compare -Case All -Executable $Executable -WorkingDirectory $repo -Store $RegressionStore;$regExit=$LASTEXITCODE}catch{Write-Warning "Render replay failed: $($_.Exception.Message)";$regExit=1}
$regReport=Report-After $RegressionStore $regStart
$regStatus=if($regReport){(Get-Content -LiteralPath $regReport -Raw|ConvertFrom-Json).status}else{'NO REPORT'}
Write-Host "Render replay $regStatus (exit $regExit): $regReport"
$diStart=[datetime]::UtcNow;$global:LASTEXITCODE=0
try{& (Join-Path $PSScriptRoot 'TestDICorrectness.ps1') -Mode Capture -Executable $Executable -Store $CorrectnessStore;$diExit=$LASTEXITCODE}catch{Write-Warning "DI correctness failed: $($_.Exception.Message)";$diExit=1}
$diReport=Report-After $CorrectnessStore $diStart
$di=if($diReport){Get-Content -LiteralPath $diReport -Raw|ConvertFrom-Json}else{$null}
$diStatus=if($di){$di.status}else{'NO REPORT'}
$first=if($di){$di.firstFailingStage}else{$null}
Write-Host "Independent DI correctness $diStatus (exit $diExit), first failing stage: $first; report: $diReport"
if($regExit -ne 0 -or $regStatus -ne 'PASS' -or $diExit -ne 0 -or $diStatus -ne 'PASS'){exit 1}
exit 0