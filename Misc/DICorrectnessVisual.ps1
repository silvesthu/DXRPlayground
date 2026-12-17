[CmdletBinding()]
param([Parameter(Mandatory)][string]$ReportPath)

$ErrorActionPreference='Stop'
Add-Type -AssemblyName System.Drawing
$report=Get-Content -LiteralPath $ReportPath -Raw|ConvertFrom-Json
$run=Split-Path ([IO.Path]::GetFullPath($ReportPath)) -Parent
$width=[int]$report.capture.width
$height=[int]$report.capture.height
function Esc([object]$v){[Net.WebUtility]::HtmlEncode([string]$v)}
function Num([object]$v,[int]$digits=3){if($null -eq $v){return 'n/a'};([double]$v).ToString("F$digits",[Globalization.CultureInfo]::InvariantCulture)}
function Read-Mean([string]$path){
    if(!(Test-Path -LiteralPath $path -PathType Leaf)){return $null}
    $count=$width*$height*4
    if((Get-Item -LiteralPath $path).Length -ne $count*4){throw "Mean image byte count mismatch: $path"}
    $values=[single[]]::new($count)
    $reader=[IO.BinaryReader]::new([IO.File]::OpenRead($path))
    try{for($i=0;$i -lt $count;$i++){$v=$reader.ReadSingle();if([single]::IsNaN($v)-or [single]::IsInfinity($v)){throw "Nonfinite image: $path"};$values[$i]=$v}}
    finally{$reader.Dispose()}
    return ,$values
}
function White-Level([single[]]$image){
    $l=[Collections.Generic.List[double]]::new()
    for($i=0;$i -lt $image.Length;$i+=4){[void]$l.Add([math]::Max(0,0.2126*$image[$i]+0.7152*$image[$i+1]+0.0722*$image[$i+2]))}
    $l.Sort();[math]::Max(1e-6,$l[[int][math]::Floor(0.99*($l.Count-1))])
}
function Display-Byte([double]$value,[double]$white){
    $v=[math]::Max(0,$value)/$white;$v=$v/(1+$v)
    $s=if($v -le 0.0031308){12.92*$v}else{1.055*[math]::Pow($v,1/2.4)-0.055}
    [int][math]::Round([math]::Min(255,[math]::Max(0,255*$s)))
}
function Png([single[]]$image,[double]$white,[single[]]$reference,[double]$scale){
    $bmp=[Drawing.Bitmap]::new($width,$height)
    try{
        for($y=0;$y -lt $height;$y++){for($x=0;$x -lt $width;$x++){
            $i=($y*$width+$x)*4
            if($reference){
                $d=0.2126*($image[$i]-$reference[$i])+0.7152*($image[$i+1]-$reference[$i+1])+0.0722*($image[$i+2]-$reference[$i+2])
                $v=[math]::Min(1,[math]::Abs($d)/[math]::Max($scale,1e-9))
                if($d -gt 0){$color=[Drawing.Color]::FromArgb([int](35+220*$v),[int](35+25*(1-$v)),[int](47+35*(1-$v)))}
                elseif($d -lt 0){$color=[Drawing.Color]::FromArgb([int](35+20*(1-$v)),[int](45+75*$v),[int](55+200*$v))}
                else{$color=[Drawing.Color]::FromArgb(30,36,46)}
            }else{$color=[Drawing.Color]::FromArgb((Display-Byte $image[$i] $white),(Display-Byte $image[$i+1] $white),(Display-Byte $image[$i+2] $white))}
            $bmp.SetPixel($x,$y,$color)
        }}
        $stream=[IO.MemoryStream]::new()
        try{$bmp.Save($stream,[Drawing.Imaging.ImageFormat]::Png);'data:image/png;base64,'+[Convert]::ToBase64String($stream.ToArray())}
        finally{$stream.Dispose()}
    }finally{$bmp.Dispose()}
}
function Overlay([bool]$markBoundaries=$false){
    $svg="<svg class='roi' viewBox='0 0 $width $height' preserveAspectRatio='none' aria-hidden='true'>"
    foreach($r in $report.regions){$color=if($r.gate){'#ffd166'}else{'#6fd4e8'};$svg+="<rect x='$($r.x)' y='$($r.y)' width='$($r.width)' height='$($r.height)' fill='none' stroke='$color' stroke-width='0.5'/>"}
    if($markBoundaries -and $report.temporalBoundaryDiagnostic){
        foreach($x in $report.temporalBoundaryDiagnostic.boundaryColumns){$svg+="<rect x='$x' y='16' width='1' height='32' fill='#f5bf64' fill-opacity='0.27'/>"}
    }
    $svg+'</svg>'
}
function Row($m){
    $role=if($m.gate){'GATE'}else{'diagnostic'}
    $rel=if($null -eq $m.relativeDifference){'small signal'}else{(Num (100*$m.relativeDifference) 2)+'%'}
    $direction=if($m.signedDifference -lt 0){'darker'}elseif($m.signedDifference -gt 0){'brighter'}else{'same'}
    "<tr class='$($m.status.ToLowerInvariant())'><td>$(Esc $m.name)<small>$role</small></td><td>$(Num $m.referenceMean)</td><td>$(Num $m.candidateMean)</td><td>$(Num $m.signedDifference) ($rel, $direction)</td><td>[$(Num $m.ciLower), $(Num $m.ciUpper)]</td><td>±$(Num $m.tolerance)</td><td>$(Esc $m.status)</td></tr>"
}
function Explanation($stage,$center){
    if(!$center){return 'Central ROI metric missing.'}
    $direction=if($center.signedDifference -lt 0){'darker'}elseif($center.signedDifference -gt 0){'brighter'}else{'unchanged'}
    $magnitude=if($center.smallSignal){"$(Num $center.signedDifference) radiance units"}else{"$(Num ([math]::Abs(100*$center.relativeDifference)) 2)%"}
    $inspect=switch($stage.name){
        initial {'TraceRay initial light-candidate loop in Shader/Renderer/RayQuery.hpp and Reservoir::ComputeContributionWeight in Shader/Features/ReSTIR/Reservoir.h cover target/source PDFs and initial normalization.'}
        temporal {'TraceRay mReservoirTemporal branch in Shader/Renderer/RayQuery.hpp covers history retargeting, same-pixel camera jitter across strips, and two-stream normalization.'}
        spatial {'TraceRay mReservoirSpatial branch in Shader/Renderer/RayQuery.hpp covers neighbor support and spatial normalization.'}
        combined {'TraceRay mReservoirTemporal and mReservoirSpatial branches in Shader/Renderer/RayQuery.hpp cover temporal output entering spatial reuse.'}
        default {'The selected-path reservoir values and stage configuration.'}
    }
    "Measured center is $direction by $magnitude relative to conventional direct lighting. Inspect $inspect The pattern identifies where to investigate, not a proven cause."
}
$parts=[Collections.Generic.List[string]]::new()
[void]$parts.Add('<!doctype html><html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1"><title>DXRPlayground DI correctness</title>')
[void]$parts.Add('<style>:root{color-scheme:dark;font-family:Segoe UI,Arial,sans-serif;background:#0e131c;color:#edf2f8}body{max-width:1500px;margin:auto;padding:24px}h1,h2{margin:0 0 8px}p{line-height:1.5}header,section{background:#192230;border:1px solid #344359;border-radius:12px;padding:20px;margin:0 0 18px}.badge{display:inline-block;padding:4px 9px;border-radius:6px;background:#276b4b;font-weight:700}.badge.fail{background:#a23e40}.badge.inconclusive{background:#7e612e}.subtle{color:#abbad0}.error{color:#ffb2ac;white-space:pre-wrap}.small{font-size:13px;color:#aab9ca}.grid{display:grid;grid-template-columns:repeat(3,minmax(0,1fr));gap:14px}figure{margin:0;min-width:0}figcaption{margin-bottom:8px}.viewport{position:relative;overflow:auto;border:1px solid #485a70;background:#090e15}.viewport img{display:block;width:100%;height:auto;image-rendering:pixelated}.roi{position:absolute;inset:0;width:100%;height:100%;pointer-events:none}.legend{height:12px;border-radius:3px;background:linear-gradient(90deg,#2379ef,#273848,#e64a4a)}.legend-label{display:flex;justify-content:space-between;font-size:12px;color:#c8d2df}table{border-collapse:collapse;width:100%;font-variant-numeric:tabular-nums}th,td{text-align:left;padding:8px;border-bottom:1px solid #36465b}td small{display:block;color:#9eacbd}tr.fail{background:#4b252b}tr.inconclusive{background:#493c27}.cards{display:flex;gap:14px;flex-wrap:wrap}.cards>*{flex:1;min-width:260px}.wipe{position:relative}.wipe img.overlay{position:absolute;inset:0;clip-path:inset(0 50% 0 0)}@media(max-width:850px){.grid{grid-template-columns:1fr}}</style></head><body>')
$controlled=if($report.provenance.controlLabel){"<p class='error'>$(Esc $report.provenance.controlLabel)</p>"}else{''}
$status=[string]$report.status
$first=if($report.firstFailingStage){"First failing stage: <a href='#stage-$($report.firstFailingStage)'>$(Esc $report.firstFailingStage)</a>"}else{'No failing stage was classified.'}
[void]$parts.Add("<header><h1>Direct-light correctness <span class='badge $($status.ToLowerInvariant())'>$(Esc $status)</span></h1><p>$first</p>$controlled<p class='subtle'>$(Esc $report.scene) · $width × $height · $($report.capture.settledFrames) frames · $(@($report.capture.seeds).Count) independent full-run seeds · $($report.capture.referenceSamples) conventional light samples/frame</p><p>Signed difference is DI minus conventional direct lighting in linear radiance. Blue is darker; red is brighter. Each DI seed is paired with the same reference seed; different full runs use independent seed indices.</p><p class='small'>PASS requires the paired mean-difference interval wholly inside the declared tolerance. Wholly outside is FAIL; overlap is INCONCLUSIVE. The reference shares geometry, BSDF and light sampling code, so this tests reservoir-related agreement, not independent physical truth.</p></header>")
if($report.error){[void]$parts.Add("<section><h2>Capture or analysis failed</h2><p class='error'>$(Esc $report.error)</p><p>Check capture manifests, stderr and effective settings before interpreting a DI image.</p></section>")}
if($report.sanity){$s=$report.sanity;[void]$parts.Add("<section><h2>One-sample floating-point parity · $(Esc $s.status)</h2><p>Conventional direct Light with one sample and initial RIS with one candidate use seed 0. Each RGB channel must satisfy |Δ| ≤ 0.001 + 0.00002 × max(|native|, |reference|) in de-pre-exposed linear radiance. This strict arithmetic-order check is separate from the 3% bias gate.</p><p>First: max |Δ| $(Num $s.first.maxAbsolute 6), RMSE $(Num $s.first.rmse 6), worst scaled error $(Num $s.first.maxScaledError 3) at ($($s.first.worst.x), $($s.first.worst.y), $($s.first.worst.channel)). Settled: max |Δ| $(Num $s.settled.maxAbsolute 6), RMSE $(Num $s.settled.rmse 6), worst scaled error $(Num $s.settled.maxScaledError 3) at ($($s.settled.worst.x), $($s.settled.worst.y), $($s.settled.worst.channel)).</p></section>")}
[void]$parts.Add('<section><h2>Why this scene tests reuse</h2><div class="cards"><div><svg viewBox="0 0 480 135" role="img" aria-label="Two opposing lights and a receiver with alternating normal strips" style="width:100%;max-width:520px;background:#111a26;border-radius:8px"><text x="15" y="26" fill="#d6e4f6">left light</text><text x="393" y="26" fill="#d6e4f6">right light</text><circle cx="36" cy="55" r="10" fill="#f7d176"/><circle cx="444" cy="55" r="10" fill="#f7d176"/><g id="stripes"></g><text x="100" y="125" fill="#c1cee0">24 strips, alternating normals</text></svg></div><div><p>Neighboring strips face opposed emitters. A reused light sample can have different or zero target value at the destination. Spatial or temporal darkening is consistent with candidate-support, history, or normalization problems. Camera jitter can move a pixel across strips between frames. These images do not isolate the exact operation.</p><p class="small">Gold marks the preregistered central gate. Cyan marks a wider diagnostic view that overlaps it. No region in this receiver is a clean spatial-control surface; initial and temporal-only stages are algorithm controls.</p></div></div></section>')
if($report.temporalBoundaryDiagnostic){
    $d=$report.temporalBoundaryDiagnostic
    $rows=($d.metrics|ForEach-Object{Row $_}) -join [Environment]::NewLine
    $columns=@($d.boundaryColumns) -join ', '
    [void]$parts.Add("<section><h2>Temporal boundary diagnostic</h2><p>Amber columns on the temporal and combined images mark pixels that can cross a projected normal-stripe boundary under camera jitter: x = $(Esc $columns), center rows 16–47. The other center columns are interior. This is a measured association, not a separate correctness gate or a proof of cause.</p><p>Each row compares temporal minus initial for the same seed. Frame 0 has no prior history, so its paired difference should be zero. The settled rows show where reuse changes the image after history accumulates. The reference for this table is initial RIS, not conventional direct lighting.</p><table><thead><tr><th>Frame and columns</th><th>Initial</th><th>Temporal</th><th>Signed Δ</th><th>95% CI for Δ</th><th>Tolerance context</th><th>Diagnostic</th></tr></thead><tbody>$rows</tbody></table></section>")
}
$reference=$null
if($report.reference){$reference=Read-Mean $report.reference.meanImage}
if($reference){
    $white=White-Level $reference;$referenceUrl=Png $reference $white $null 1;$overlay=Overlay
    foreach($stage in $report.stages){
        $image=Read-Mean $stage.meanImage
        if(!$image){continue}
        $overlay=Overlay ($stage.name -in @('temporal','combined'))
        $center=@($stage.metrics|Where-Object{$_.name -eq 'center'})|Select-Object -First 1
        $scale=if($center){[double]$center.tolerance}else{1}
        $candidateUrl=Png $image $white $null $scale
        $heatUrl=Png $image $white $reference $scale
        $rows=($stage.metrics|ForEach-Object{Row $_}) -join [Environment]::NewLine
        if($stage.firstCenter){$rows+=Row $stage.firstCenter}
        if($stage.step){$rows+=Row $stage.step}
        $explain=Explanation $stage $center
        $timeText=if($stage.firstCenter){" First-frame center Δ $(Num $stage.firstCenter.signedDifference); settled center Δ $(Num $center.signedDifference). These are paired DI minus reference means; a temporal discrepancy on this striped scene can involve camera-jitter boundary crossing."}else{''}
        $stepText=if($stage.step){" Step $($stage.stepFrom) → $($stage.name) center: Δ $(Num $stage.step.signedDifference), CI [$(Num $stage.step.ciLower), $(Num $stage.step.ciUpper)], $(Esc $stage.step.status)."}else{''}
        [void]$parts.Add("<section id='stage-$(Esc $stage.name)'><h2>$(Esc $stage.name) <span class='badge $($stage.status.ToLowerInvariant())'>$(Esc $stage.status)</span></h2><p>$(Esc $explain)$(Esc $timeText)$(Esc $stepText)</p><div class='grid'><figure><figcaption>Conventional reference</figcaption><div class='viewport'><img alt='Reference mean image' src='$referenceUrl'>$overlay</div></figure><figure><figcaption>DI stage · identical tone map</figcaption><div class='viewport'><img alt='$(Esc $stage.name) mean image' src='$candidateUrl'>$overlay</div></figure><figure><figcaption>Signed DI − reference luminance</figcaption><div class='viewport'><img alt='$(Esc $stage.name) signed heatmap' src='$heatUrl'>$overlay</div><div class='legend'></div><div class='legend-label'><span>≤ −$(Num $scale 2) darker</span><span>0</span><span>≥ +$(Num $scale 2) brighter</span></div></figure></div><p><label>Wipe reference / DI <input class='wipe-range' type='range' min='0' max='100' value='50'></label></p><div class='viewport wipe'><img alt='Reference wipe base' src='$referenceUrl'><img class='overlay' alt='DI wipe overlay' src='$candidateUrl'></div><table><thead><tr><th>Region or step</th><th>Reference</th><th>DI</th><th>Signed Δ</th><th>95% CI for Δ</th><th>Tolerance</th><th>Status</th></tr></thead><tbody>$rows</tbody></table></section>")
    }
}
[void]$parts.Add('<script>document.querySelectorAll(".wipe-range").forEach(s=>{const o=s.closest("section").querySelector(".wipe img.overlay");const u=()=>o.style.clipPath="inset(0 "+(100-Number(s.value))+"% 0 0)";s.addEventListener("input",u);u()});const g=document.querySelector("#stripes");if(g){for(let i=0;i<24;i++){let x=86+i*13,l=i%2===0;g.insertAdjacentHTML("beforeend","<rect x="+x+" y=45 width=12 height=57 fill="+(l?"#4779a5":"#835b9d")+"></rect><text x="+(x+3)+" y=82 fill=white font-size=11>"+(l?"‹":"›")+"</text>")}}</script></body></html>')
$htmlPath=Join-Path $run 'report.html'
[IO.File]::WriteAllText($htmlPath,($parts -join [Environment]::NewLine),[Text.UTF8Encoding]::new($false))
Write-Host "DI visual report: $htmlPath"