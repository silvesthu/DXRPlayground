[CmdletBinding()]
param(
    [ValidateSet('Capture','Analyze')][string]$Mode = 'Capture',
    [string]$Executable,
    [string]$Store,
    [string]$RunDir,
    [string]$CasesFile,
    [string]$Case = 'spatial-support',
    [int]$TimeoutSeconds = 180
)

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'ShaderSourceProvenance.ps1')
$repo = [IO.Path]::GetFullPath((Split-Path $PSScriptRoot -Parent)).TrimEnd('\')
function In-Repo([string]$path) {
    $full = if ([IO.Path]::IsPathRooted($path)) { [IO.Path]::GetFullPath($path) } else { [IO.Path]::GetFullPath((Join-Path $repo $path)) }
    if (!$full.StartsWith($repo + '\',[StringComparison]::OrdinalIgnoreCase)) { throw "Path must be in DXRPlayground: $path" }
    return $full
}
function Require([bool]$condition,[string]$message) { if (!$condition) { throw $message } }
function Save-Json([string]$path,$value) {
    [IO.File]::WriteAllText($path,(ConvertTo-Json -InputObject $value -Depth 16)+[Environment]::NewLine,[Text.UTF8Encoding]::new($false))
}
if (!$Store) { $Store = '.validation\DICorrectness' }
if (!$CasesFile) { $CasesFile = 'Misc\DICorrectnessCases.json' }
if (!$Executable) { $Executable = 'build-cmake\Debug\DXRPlayground.exe' }
$storePath = In-Repo $Store
$casesPath = In-Repo $CasesFile
if ($Mode -eq 'Capture') {
    $Executable = In-Repo $Executable
    Require (Test-Path -LiteralPath $Executable -PathType Leaf) "Renderer missing: $Executable"
    Require (Test-Path -LiteralPath $casesPath -PathType Leaf) "Correctness cases missing: $casesPath"
    $data = Get-Content -LiteralPath $casesPath -Raw | ConvertFrom-Json
    Require ($data.schemaVersion -eq 1) 'Unsupported correctness case schema.'
    $selected = @($data.cases | Where-Object { $_.name -eq $Case })
    Require ($selected.Count -eq 1) "Expected one correctness case named $Case."
    $spec = $selected[0]
    Require (@($spec.seeds).Count -ge 8) 'At least eight independent seeds are required for the declared t interval.'
    Require (@($spec.seeds | Select-Object -Unique).Count -eq @($spec.seeds).Count) 'Seed indices must be unique.'
    Require ([int]$spec.seeds[0] -eq 0) 'The one-sample sanity pair requires seed 0 first.'
    Require ($spec.width -gt 0 -and $spec.height -gt 0 -and $spec.settledFrames -ge 2 -and $spec.referenceSamples -gt 0) 'Invalid capture dimensions or sample count.'
    Require ($spec.tCritical -ge 2.365) 'tCritical must be at least 2.365 for eight or more independent runs.'
    Require (@($spec.regions).Count -ge 2 -and @($spec.stages).Count -eq 4) 'Expected center/wide regions and four DI stages.'
    Require ($TimeoutSeconds -gt 0) 'Timeout must be positive.'
    $id = (Get-Date).ToUniversalTime().ToString('yyyyMMddTHHmmssfffZ') + '-' + [guid]::NewGuid().ToString('N').Substring(0,8)
    $run = Join-Path (Join-Path $storePath 'runs') $id
    [void](New-Item -ItemType Directory -Path $run -ErrorAction Stop -Force)
    Save-Json (Join-Path $run 'case.json') $spec
    $shaderHashes = Get-DxrShaderSourceHashes $repo
    $rayQueryHash = $shaderHashes['Shader\Renderer\RayQuery.hpp']
    if (!$rayQueryHash) { $rayQueryHash = $shaderHashes['Shader\RayQuery.hpp'] }
    Require (![string]::IsNullOrWhiteSpace($rayQueryHash)) 'Missing RayQuery.hpp in the capture shader sources.'
    $provenance = [ordered]@{
        executableSha256 = (Get-FileHash -LiteralPath $Executable -Algorithm SHA256).Hash
        shaderSha256 = $rayQueryHash
        shaderSourceSha256 = $shaderHashes
        caseFileSha256 = (Get-FileHash -LiteralPath $casesPath -Algorithm SHA256).Hash
        capturedUtc = [datetime]::UtcNow.ToString('o')
    }
    Save-Json (Join-Path $run 'provenance.json') $provenance
} else {
    Require (![string]::IsNullOrWhiteSpace($RunDir)) 'Analyze requires -RunDir.'
    $run = In-Repo $RunDir
    $caseSnapshot = Join-Path $run 'case.json'
    Require (Test-Path -LiteralPath $caseSnapshot -PathType Leaf) "Capture case snapshot missing: $caseSnapshot"
    $spec = Get-Content -LiteralPath $caseSnapshot -Raw | ConvertFrom-Json
}
$report = [ordered]@{
    schemaVersion=1; kind='independent-di-correctness'; status='NOT RUN'; mode=$Mode; case=$spec.name
    scene=$spec.scene; capture=[ordered]@{ width=$spec.width; height=$spec.height; settledFrames=$spec.settledFrames; seeds=@($spec.seeds); referenceSamples=$spec.referenceSamples }
    method='paired independent full-run differences; conservative >=95% Student t interval, t(7)=2.365; finite variance and independent seeds assumed'
    source=$spec.source; regions=@($spec.regions); stages=@(); firstFailingStage=$null
    reference=$null; sanity=$null; error=$null; run=$run; provenance=$null
}
$provenancePath=Join-Path $run 'provenance.json'
if(Test-Path -LiteralPath $provenancePath -PathType Leaf){$report.provenance=Get-Content -Raw -LiteralPath $provenancePath|ConvertFrom-Json}
function Finish([string]$status,[string]$message) {
    $report.status = $status
    if ($message) { $report.error = $message }
    $reportPath = Join-Path $run 'report.json'
    Save-Json $reportPath $report
    $visual = Join-Path $PSScriptRoot 'DICorrectnessVisual.ps1'
    if (Test-Path -LiteralPath $visual -PathType Leaf) {
        try { & $visual -ReportPath $reportPath } catch { Write-Warning "Visual report failed: $($_.Exception.Message)" }
    }
    Write-Host "$status independent DI correctness; report: $reportPath"
    if ($status -ne 'PASS') { exit 1 }
    exit 0
}
function Read-Capture([string]$folder,[string]$modeName,[int]$seed,$modeSpec) {
    $manifestPath = Join-Path $folder 'manifest.json'
    $imagePath = Join-Path $folder 'settled.rgba32f'
    Require (Test-Path -LiteralPath $manifestPath -PathType Leaf) "Missing $modeName seed $seed manifest: $manifestPath"
    $m = Get-Content -LiteralPath $manifestPath -Raw | ConvertFrom-Json
    Require ($m.status -eq 'complete' -and $m.scene.preset -eq $spec.scene -and $m.scene.dummyFallback -ne $true) "Invalid scene or capture status: $manifestPath"
    Require ([string]$m.scene.sourcePath.Replace('/','\') -like ('*' + $spec.source.Replace('/','\'))) "Unexpected source asset: $manifestPath"
    Require ($m.width -eq $spec.width -and $m.height -eq $spec.height -and $m.settledFrames -eq $spec.settledFrames) "Dimension/frame mismatch: $manifestPath"
    $c = $m.effectiveConfig
    $isReference = $modeName -eq 'reference'
    Require ($c.seedIndex -eq $seed -and $c.directReference -eq $isReference) "Seed or reference-mode mismatch: $manifestPath"
    $expectedReferenceSamples = if ($isReference) { $spec.referenceSamples } else { 0 }
    Require ($c.diReferenceSamples -eq $expectedReferenceSamples) "Reference sample count mismatch: $manifestPath"
    Require ($c.sampleMode -eq 'Light' -and $c.restirEnabled -eq (!$isReference)) "Estimator mode mismatch: $manifestPath"
    Require ($c.initialSamples -eq $modeSpec.initial -and $c.temporalSamples -eq $modeSpec.temporal -and $c.spatialSamples -eq $modeSpec.spatial) "DI stage mismatch: $manifestPath"
    Require ($c.recursionDepthMax -eq 1 -and $c.accumulationMode -eq 'Average') "Transport or accumulation mismatch: $manifestPath"
    Require ($m.output.format -eq 'rgba32f' -and $m.output.linear -eq $true -and $m.output.colorStage -eq 'ScreenColorTexture after Average accumulation and before composite/tonemap') "Output stage mismatch: $manifestPath"
    $exposure = [double]$m.output.preExposure
    Require ($exposure -gt 0 -and ![double]::IsNaN($exposure) -and ![double]::IsInfinity($exposure)) "Invalid exposure: $manifestPath"
    Require ($m.captures.first.frameIndex -eq 0 -and $m.captures.first.accumulatedFrames -eq 1 -and $m.captures.settled.frameIndex -eq $spec.settledFrames-1 -and $m.captures.settled.accumulatedFrames -eq $spec.settledFrames) "Capture frame mismatch: $manifestPath"
    $firstPath=Join-Path $folder 'first.rgba32f'
    Require ($m.captures.first.file -eq 'first.rgba32f' -and $m.captures.settled.file -eq 'settled.rgba32f') "Capture file metadata mismatch: $manifestPath"
    Require (Test-Path -LiteralPath $firstPath -PathType Leaf) "Missing first image: $firstPath"
    Require ((Get-Item -LiteralPath $firstPath).Length -eq [long]$spec.width*$spec.height*16) "Partial first image: $firstPath"
    Require (Test-Path -LiteralPath $imagePath -PathType Leaf) "Missing image: $imagePath"
    $count = [int]($spec.width*$spec.height*4)
    Require ((Get-Item -LiteralPath $imagePath).Length -eq $count*4) "Partial image: $imagePath"
    $values = [double[]]::new($count); $firstValues = [double[]]::new($count)
    $firstReader=[IO.BinaryReader]::new([IO.File]::OpenRead($firstPath))
    try{for($i=0;$i -lt $count;$i++){$v=$firstReader.ReadSingle();Require (![single]::IsNaN($v) -and ![single]::IsInfinity($v)) "Nonfinite first image value $i in $firstPath";$firstValues[$i]=[double]$v/$exposure}}finally{$firstReader.Dispose()}
    $reader = [IO.BinaryReader]::new([IO.File]::OpenRead($imagePath))
    try {
        for ($i=0;$i -lt $count;$i++) {
            $v = $reader.ReadSingle()
            Require (![single]::IsNaN($v) -and ![single]::IsInfinity($v)) "Nonfinite image value $i in $imagePath"
            $values[$i] = [double]$v/$exposure
        }
    } finally { $reader.Dispose() }
    return [pscustomobject]@{ values=$values; firstValues=$firstValues; manifest=$m; path=$imagePath }
}
function Invoke-Capture([string]$folder,[string]$modeName,[int]$seed,$modeSpec,[int]$referenceSamples=$spec.referenceSamples) {
    Require (!(Test-Path -LiteralPath $folder)) "Capture output already exists: $folder"
    $args = @('-headless','--validate','--output',$folder,'--scene',$spec.scene,'--width',"$($spec.width)",'--height',"$($spec.height)",'--settled-frames',"$($spec.settledFrames)",
        '--sample-mode','Light','--restir-enabled',$(if($modeName -in @('reference','sanity-reference')){'0'}else{'1'}),
        '--initial',"$($modeSpec.initial)",'--temporal',"$($modeSpec.temporal)",'--spatial',"$($modeSpec.spatial)",
        '--seed-index',"$seed",'--di-reference-samples',$(if($modeName -in @('reference','sanity-reference')){"$referenceSamples"}else{'0'}))
    $start = [Diagnostics.ProcessStartInfo]::new()
    $start.FileName = $Executable
    $start.WorkingDirectory = $repo
    $start.UseShellExecute = $false
    $start.CreateNoWindow = $true
    $start.RedirectStandardOutput = $true
    $start.RedirectStandardError = $true
    if ($null -ne $start.GetType().GetProperty('ArgumentList')) { foreach($a in $args){[void]$start.ArgumentList.Add($a)} }
    else { throw 'This correctness runner requires PowerShell 7 on Windows.' }
    $process = [Diagnostics.Process]::Start($start)
    Require ($null -ne $process) 'Renderer did not start.'
    try {
        $stdoutTask=$process.StandardOutput.ReadToEndAsync()
        $stderrTask=$process.StandardError.ReadToEndAsync()
        if (!$process.WaitForExit($TimeoutSeconds*1000)) {
            $process.Kill()
            $process.WaitForExit()
            throw "Renderer timeout for $modeName seed $seed"
        }
        $process.WaitForExit()
        $stdout=$stdoutTask.GetAwaiter().GetResult()
        $stderr=$stderrTask.GetAwaiter().GetResult()
        [IO.File]::WriteAllText((Join-Path $run "$modeName-$seed.stdout.txt"),$stdout,[Text.UTF8Encoding]::new($false))
        [IO.File]::WriteAllText((Join-Path $run "$modeName-$seed.stderr.txt"),$stderr,[Text.UTF8Encoding]::new($false))
        Require ($process.ExitCode -eq 0) "Renderer exited $($process.ExitCode) for $modeName seed $seed"
    } finally { $process.Dispose() }
}
function Measure-Parity([string]$nativeFolder,[string]$referenceFolder,[string]$frame) {
    $nativePath=Join-Path $nativeFolder "$frame.rgba32f"
    $referencePath=Join-Path $referenceFolder "$frame.rgba32f"
    $nativeManifest=Get-Content -Raw -LiteralPath (Join-Path $nativeFolder 'manifest.json')|ConvertFrom-Json
    $referenceManifest=Get-Content -Raw -LiteralPath (Join-Path $referenceFolder 'manifest.json')|ConvertFrom-Json
    $exposure=[double]$nativeManifest.output.preExposure
    Require ($exposure -gt 0 -and $exposure -eq [double]$referenceManifest.output.preExposure) 'Sanity pair pre-exposure mismatch.'
    $expected=[long]$spec.width*$spec.height*16
    Require ((Get-Item -LiteralPath $nativePath).Length -eq $expected -and (Get-Item -LiteralPath $referencePath).Length -eq $expected) "Sanity pair $frame image byte count mismatch."
    $a=[IO.File]::ReadAllBytes($nativePath);$b=[IO.File]::ReadAllBytes($referencePath)
    $absoluteTolerance=0.001;$relativeTolerance=0.00002
    $sumSq=0.0;$maxAbs=0.0;$maxScaled=0.0;$maxActiveRelative=0.0;$active=0;$worst=$null
    for($i=0;$i -lt $a.Length/4;$i++){
        $channel=$i%4
        if($channel -eq 3){continue}
        $native=[double][BitConverter]::ToSingle($a,$i*4)/$exposure
        $reference=[double][BitConverter]::ToSingle($b,$i*4)/$exposure
        Require (![double]::IsNaN($native) -and ![double]::IsInfinity($native) -and ![double]::IsNaN($reference) -and ![double]::IsInfinity($reference)) "Nonfinite sanity pixel $i."
        $delta=[math]::Abs($native-$reference)
        $magnitude=[math]::Max([math]::Abs($native),[math]::Abs($reference))
        $limit=$absoluteTolerance+$relativeTolerance*$magnitude
        $scaled=$delta/$limit
        $sumSq+=$delta*$delta
        if($magnitude -ge 1){$active++;$maxActiveRelative=[math]::Max($maxActiveRelative,$delta/$magnitude)}
        if($delta -gt $maxAbs){$maxAbs=$delta}
        if($scaled -gt $maxScaled){
            $maxScaled=$scaled;$pixel=[int][math]::Floor($i/4)
            $worst=[pscustomobject]@{x=($pixel%$spec.width);y=([int][math]::Floor($pixel/$spec.width));channel=@('R','G','B')[$channel];native=$native;reference=$reference;absoluteError=$delta;limit=$limit}
        }
    }
    Require ($active -gt 0) 'Sanity pair has no active RGB signal.'
    return [pscustomobject]@{status=if($maxScaled -le 1){'PASS'}else{'FAIL'};maxAbsolute=$maxAbs;rmse=[math]::Sqrt($sumSq/($spec.width*$spec.height*3));maxActiveRelative=$maxActiveRelative;maxScaledError=$maxScaled;absoluteTolerance=$absoluteTolerance;relativeTolerance=$relativeTolerance;activeChannels=$active;worst=$worst}
}
function Region-Mean([double[]]$image,$region) {
    Require ($region.x -ge 0 -and $region.y -ge 0 -and $region.width -gt 0 -and $region.height -gt 0 -and $region.x+$region.width -le $spec.width -and $region.y+$region.height -le $spec.height) "Invalid region $($region.name)"
    $sum=0.0
    for($y=$region.y;$y -lt $region.y+$region.height;$y++) {
        for($x=$region.x;$x -lt $region.x+$region.width;$x++) {
            $i=($y*$spec.width+$x)*4
            $sum+=0.2126*$image[$i]+0.7152*$image[$i+1]+0.0722*$image[$i+2]
        }
    }
    return $sum/($region.width*$region.height)
}
function Column-Mean([double[]]$image,[int[]]$columns,$region) {
    $sum=0.0
    foreach($x in $columns){
        for($y=$region.y;$y -lt $region.y+$region.height;$y++){
            $i=($y*$spec.width+$x)*4
            $sum+=0.2126*$image[$i]+0.7152*$image[$i+1]+0.0722*$image[$i+2]
        }
    }
    return $sum/($columns.Count*$region.height)
}
function Mean([double[]]$values) {
    $sum=0.0;foreach($v in $values){$sum+=$v};return $sum/$values.Length
}
function Evaluate-Metric([string]$name,[double[]]$reference,[double[]]$candidate,$rule) {
    Require ($reference.Length -eq $candidate.Length -and $reference.Length -ge 8) "Insufficient paired runs for $name"
    $refMean=Mean $reference
    $delta=[double[]]::new($reference.Length)
    for($i=0;$i -lt $delta.Length;$i++){$delta[$i]=$candidate[$i]-$reference[$i]}
    $difference=Mean $delta
    $sumSq=0.0;foreach($d in $delta){$sumSq+=($d-$difference)*($d-$difference)}
    $sd=[math]::Sqrt($sumSq/($delta.Length-1))
    $half=[double]$spec.tCritical*$sd/[math]::Sqrt($delta.Length)
    $absolute=[double]$rule.absoluteTolerance
    $relative=[double]$rule.relativeTolerance
    $floor=[double]$rule.relativeSignalFloor
    Require ($absolute -gt 0 -and $relative -ge 0 -and $floor -ge 0) "Invalid predeclared tolerance for $name"
    $smallSignal=[math]::Abs($refMean) -lt $floor
    $tau=if($smallSignal){$absolute}else{[math]::Max($absolute,$relative*[math]::Abs($refMean))}
    $lower=$difference-$half;$upper=$difference+$half
    $status=if($lower -ge -$tau -and $upper -le $tau){'PASS'}elseif($lower -gt $tau -or $upper -lt -$tau){'FAIL'}else{'INCONCLUSIVE'}
    return [pscustomobject]@{
        name=$name;status=$status;gate=($rule.gate -eq $true);referenceMean=$refMean;candidateMean=(Mean $candidate)
        signedDifference=$difference;relativeDifference=if($smallSignal){$null}else{$difference/$refMean}
        smallSignal=$smallSignal;uncertaintyHalfWidth=$half;ciLower=$lower;ciUpper=$upper
        tolerance=$tau;absoluteTolerance=$absolute;relativeTolerance=$relative;relativeSignalFloor=$floor
        runs=$delta.Length
    }
}
function Write-MeanImage([string]$name,[double[]]$sum,[int]$n) {
    $folder=Join-Path $run 'mean-images';[void](New-Item -ItemType Directory -Path $folder -Force)
    $path=Join-Path $folder "$name.rgba32f"
    $writer=[IO.BinaryWriter]::new([IO.File]::Create($path))
    try { for($i=0;$i -lt $sum.Length;$i++){$writer.Write([single]($sum[$i]/$n))} } finally {$writer.Dispose()}
    return $path
}
try {
    Require (Test-Path -LiteralPath $casesPath -PathType Leaf) "Correctness case definition missing: $casesPath"
    Require ($null -ne $report.provenance -and $report.provenance.caseFileSha256 -eq (Get-FileHash -LiteralPath $casesPath -Algorithm SHA256).Hash) 'Case definition differs from the captured provenance.'
    $currentCases=Get-Content -LiteralPath $casesPath -Raw|ConvertFrom-Json
    $current=@($currentCases.cases|Where-Object{$_.name -eq $spec.name})
    Require ($currentCases.schemaVersion -eq 1 -and $current.Count -eq 1) 'Captured correctness case is not defined once in the current case file.'
    Require ((ConvertTo-Json -InputObject $spec -Depth 16 -Compress) -ceq (ConvertTo-Json -InputObject $current[0] -Depth 16 -Compress)) 'Captured case settings differ from the predeclared case.'
    $centerRules=@($spec.regions|Where-Object{$_.name -eq 'center' -and $_.gate -eq $true})
    Require ($centerRules.Count -eq 1 -and [double]$centerRules[0].relativeSignalFloor -gt 0) 'Primary center gate and positive signal floor are required.'
    $modes=@([pscustomobject]@{name='reference';initial=1;temporal=0;spatial=0})+@($spec.stages)
    $names=@($modes|ForEach-Object{$_.name})
    Require (@($names|Select-Object -Unique).Count -eq $names.Count -and $names[0] -eq 'reference') 'Duplicate or missing mode names.'
    $seeds=@($spec.seeds)
    if($Mode -eq 'Capture') {
        foreach($seed in $seeds) {
            foreach($modeSpec in $modes) {
                $folder=Join-Path (Join-Path (Join-Path $run 'captures') $modeSpec.name) ("seed-{0:d4}" -f [int]$seed)
                Invoke-Capture $folder $modeSpec.name ([int]$seed) $modeSpec
                Write-Host "Captured $($modeSpec.name) seed $seed"
                if($seed -eq 0 -and $modeSpec.name -eq 'initial'){
                    $sanityEarly=Join-Path (Join-Path (Join-Path $run 'captures') 'sanity-reference') 'seed-0000'
                    Invoke-Capture $sanityEarly 'sanity-reference' 0 $modes[0] 1
                    $firstParity=Measure-Parity $folder $sanityEarly 'first'
                    $settledParity=Measure-Parity $folder $sanityEarly 'settled'
                    $sanityStatus=if($firstParity.status -eq 'PASS' -and $settledParity.status -eq 'PASS'){'PASS'}else{'FAIL'}
                    $report.sanity=[pscustomobject]@{status=$sanityStatus;referenceSamples=1;seedIndex=0;first=$firstParity;settled=$settledParity}
                    Require ($sanityStatus -eq 'PASS') 'One-sample reference and initial RIS exceed the floating-point parity tolerance; stopping before cohort.'
                    Write-Host "PASS one-sample numeric parity before cohort: first max=$($firstParity.maxAbsolute), settled max=$($settledParity.maxAbsolute)"
                }
            }
        }
    }
    $sanityFolder=Join-Path (Join-Path (Join-Path $run 'captures') 'sanity-reference') 'seed-0000'
    if($Mode -eq 'Capture'){Require (Test-Path -LiteralPath $sanityFolder -PathType Container) 'Early sanity capture was not created.'}
    $sanityManifest=Join-Path $sanityFolder 'manifest.json'
    Require (Test-Path -LiteralPath $sanityManifest -PathType Leaf) 'One-sample reference sanity manifest missing.'
    $sanityConfig=(Get-Content -Raw -LiteralPath $sanityManifest|ConvertFrom-Json).effectiveConfig
    Require ($sanityConfig.seedIndex -eq 0 -and $sanityConfig.directReference -eq $true -and $sanityConfig.diReferenceSamples -eq 1) 'One-sample reference sanity metadata mismatch.'
    $initialFolder=Join-Path (Join-Path (Join-Path $run 'captures') 'initial') 'seed-0000'
    $firstParity=Measure-Parity $initialFolder $sanityFolder 'first'
    $settledParity=Measure-Parity $initialFolder $sanityFolder 'settled'
    $sanityStatus=if($firstParity.status -eq 'PASS' -and $settledParity.status -eq 'PASS'){'PASS'}else{'FAIL'}
    $report.sanity=[pscustomobject]@{status=$sanityStatus;referenceSamples=1;seedIndex=0;first=$firstParity;settled=$settledParity}
    Require ($sanityStatus -eq 'PASS') 'One-sample conventional reference and initial RIS exceed the floating-point parity tolerance; inspect the worst pixel and PDF/seed parity.'
    $regionByName=@{}
    foreach($region in $spec.regions){ Require (!$regionByName.ContainsKey($region.name)) 'Duplicate region name';$regionByName[$region.name]=$region }
    Require ($regionByName.ContainsKey($spec.contrast.edge) -and $regionByName.ContainsKey($spec.contrast.control)) 'Contrast regions missing.'
    # Camera/strip projection at 64x64. These columns can cross a normal boundary under subpixel jitter.
    Require ($spec.width -eq 64 -and $spec.height -eq 64 -and $spec.scene -eq 'ReSTIRBiasSpatialSupport') 'Boundary diagnostic requires the pinned 64x64 striped scene.'
    $boundaryColumns=[int[]]@(18,20,22,25,27,29,34,36,38,41,43,45)
    $interiorColumns=[int[]]@(16..47|Where-Object{$_ -notin $boundaryColumns})
    $observations=@{};$sums=@{};$imageCount=[int]($spec.width*$spec.height*4);$referenceHashes=@{}
    foreach($m in $modes){$observations[$m.name]=@{};$sums[$m.name]=[double[]]::new($imageCount)}
    foreach($seed in $seeds) {
        foreach($m in $modes) {
            $folder=Join-Path (Join-Path (Join-Path $run 'captures') $m.name) ("seed-{0:d4}" -f [int]$seed)
            $image=Read-Capture $folder $m.name ([int]$seed) $m
            if($m.name -eq 'reference'){$hash=(Get-FileHash -LiteralPath $image.path -Algorithm SHA256).Hash;Require (!$referenceHashes.ContainsKey($hash)) "Reference image duplicated across independent seed indices: $seed";$referenceHashes[$hash]=$true}
            $row=@{}
            foreach($region in $spec.regions){$row[$region.name]=Region-Mean $image.values $region;$row["first-$($region.name)"]=Region-Mean $image.firstValues $region}
            if($m.name -in @('initial','temporal')){
                foreach($group in @('boundary','interior')){
                    $columns=if($group -eq 'boundary'){$boundaryColumns}else{$interiorColumns}
                    $row["first-$group"]=Column-Mean $image.firstValues $columns $centerRules[0]
                    $row["settled-$group"]=Column-Mean $image.values $columns $centerRules[0]
                }
            }
            $row['contrast']=$row[$spec.contrast.edge]-$row[$spec.contrast.control]
            $observations[$m.name][$seed]=$row
            for($i=0;$i -lt $imageCount;$i++){$sums[$m.name][$i]+=$image.values[$i]}
        }
    }
    $centerReference=[double[]]@($seeds|ForEach-Object{$observations.reference[$_]['center']})
    $centerReferenceMean=Mean $centerReference
    Require ($centerReferenceMean -ge [double]$centerRules[0].relativeSignalFloor) "Primary center reference signal $centerReferenceMean is below the declared floor $($centerRules[0].relativeSignalFloor)."
    $meanImages=[ordered]@{}
    foreach($m in $modes){$meanImages[$m.name]=Write-MeanImage $m.name $sums[$m.name] $seeds.Count}
    $temporalRule=[pscustomobject]@{absoluteTolerance=$centerRules[0].absoluteTolerance;relativeTolerance=$centerRules[0].relativeTolerance;relativeSignalFloor=$centerRules[0].relativeSignalFloor;gate=$false}
    $temporalMetrics=@()
    foreach($frame in @('first','settled')){
        foreach($group in @('boundary','interior')){
            $key="$frame-$group"
            $initialValues=[double[]]@($seeds|ForEach-Object{$observations.initial[$_][$key]})
            $temporalValues=[double[]]@($seeds|ForEach-Object{$observations.temporal[$_][$key]})
            $temporalMetrics+=Evaluate-Metric $key $initialValues $temporalValues $temporalRule
        }
    }
    $report.temporalBoundaryDiagnostic=[ordered]@{
        scope='Diagnostic only: temporal minus initial, same seed, center rows 16..47; columns projected from pinned 64x64 camera and receiver strips.'
        boundaryColumns=$boundaryColumns; interiorColumns=$interiorColumns; metrics=$temporalMetrics
    }
    $report.reference=[ordered]@{mode='conventional direct Light';samplesPerPixelPerFrame=$spec.referenceSamples;meanImage=$meanImages.reference}
    $firstFailure=$null;$anyInconclusive=$false
    foreach($stage in $spec.stages) {
        $metrics=@()
        foreach($region in $spec.regions) {
            $ref=[double[]]@($seeds|ForEach-Object{$observations.reference[$_][$region.name]})
            $candidate=[double[]]@($seeds|ForEach-Object{$observations[$stage.name][$_][$region.name]})
            $metrics+=Evaluate-Metric $region.name $ref $candidate $region
        }
        $firstRule=[pscustomobject]@{absoluteTolerance=$centerRules[0].absoluteTolerance;relativeTolerance=$centerRules[0].relativeTolerance;relativeSignalFloor=$centerRules[0].relativeSignalFloor;gate=$false}
        $firstRef=[double[]]@($seeds|ForEach-Object{$observations.reference[$_]['first-center']})
        $firstCandidate=[double[]]@($seeds|ForEach-Object{$observations[$stage.name][$_]['first-center']})
        $firstCenter=Evaluate-Metric 'first-frame center' $firstRef $firstCandidate $firstRule
        $ref=[double[]]@($seeds|ForEach-Object{$observations.reference[$_]['contrast']})
        $candidate=[double[]]@($seeds|ForEach-Object{$observations[$stage.name][$_]['contrast']})
        $metrics+=Evaluate-Metric 'wide-minus-center' $ref $candidate $spec.contrast
        $step=$null
        $from=if($stage.name -eq 'spatial'){'initial'}elseif($stage.name -eq 'combined'){'temporal'}else{$null}
        if($from){
            $center=$regionByName['center']
            $base=[double[]]@($seeds|ForEach-Object{$observations[$from][$_]['center']})
            $current=[double[]]@($seeds|ForEach-Object{$observations[$stage.name][$_]['center']})
            $step=Evaluate-Metric "center-step-$from-to-$($stage.name)" $base $current $center
        }
        $gates=@($metrics|Where-Object{$_.gate})
        if($step){$gates+=@($step)}
        $stageStatus=if(@($gates|Where-Object{$_.status -eq 'FAIL'}).Count){'FAIL'}elseif(@($gates|Where-Object{$_.status -eq 'INCONCLUSIVE'}).Count){'INCONCLUSIVE'}else{'PASS'}
        if($stageStatus -eq 'FAIL' -and !$firstFailure){$firstFailure=$stage.name}
        if($stageStatus -eq 'INCONCLUSIVE'){$anyInconclusive=$true}
        $report.stages += [pscustomobject]@{name=$stage.name;status=$stageStatus;initial=$stage.initial;temporal=$stage.temporal;spatial=$stage.spatial;meanImage=$meanImages[$stage.name];metrics=$metrics;firstCenter=$firstCenter;stepFrom=$from;step=$step}
        Write-Host ("$stageStatus $($stage.name): "+(($metrics|ForEach-Object{"$($_.name) Δ=$([math]::Round($_.signedDifference,4)) CI=[$([math]::Round($_.ciLower,4)),$([math]::Round($_.ciUpper,4))] τ=$([math]::Round($_.tolerance,4))"}) -join '; '))
    }
    $report.firstFailingStage=$firstFailure
    $overall=if($firstFailure){'FAIL'}elseif($anyInconclusive){'INCONCLUSIVE'}else{'PASS'}
    Finish $overall ''
} catch {
    Finish 'FAIL' $_.Exception.Message
}