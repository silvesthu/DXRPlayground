[CmdletBinding()]
param([Parameter(Mandatory)][string]$ReportPath)

$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing
$report = Get-Content -LiteralPath $ReportPath -Raw | ConvertFrom-Json
$run = Split-Path ([IO.Path]::GetFullPath($ReportPath)) -Parent
$width = [int]$report.capture.width
$height = [int]$report.capture.height
$maxTolerance = [math]::Max([double]$report.thresholds.maxAbsolute, 1e-12)

function Escape-Html([object]$value) {
    return [Net.WebUtility]::HtmlEncode([string]$value)
}
function Read-Frame([string]$root, [string]$caseName, [string]$frameName) {
    if (!$root) { return [pscustomobject]@{ error='No capture root was recorded.' } }
    $dir = Join-Path $root $caseName
    $manifestPath = Join-Path $dir 'manifest.json'
    $imagePath = Join-Path $dir "$frameName.rgba32f"
    if (!(Test-Path -LiteralPath $manifestPath -PathType Leaf)) { return [pscustomobject]@{ error="Missing manifest: $manifestPath" } }
    if (!(Test-Path -LiteralPath $imagePath -PathType Leaf)) { return [pscustomobject]@{ error="Missing image: $imagePath" } }
    try {
        $manifest = Get-Content -LiteralPath $manifestPath -Raw | ConvertFrom-Json
        if ($manifest.width -ne $width -or $manifest.height -ne $height -or $manifest.output.format -ne 'rgba32f' -or $manifest.output.linear -ne $true) {
            throw 'Image metadata is incompatible with the report.'
        }
        $exposure = [double]$manifest.output.preExposure
        if ($exposure -le 0 -or [double]::IsNaN($exposure) -or [double]::IsInfinity($exposure)) { throw 'Invalid pre-exposure.' }
        $expected = [long]$width * $height * 16
        if ((Get-Item -LiteralPath $imagePath).Length -ne $expected) { throw "Wrong image byte length; expected $expected." }
        $values = [single[]]::new($width * $height * 4)
        $reader = [IO.BinaryReader]::new([IO.File]::OpenRead($imagePath))
        try {
            for ($i=0; $i -lt $values.Length; $i++) {
                $v = $reader.ReadSingle()
                if ([single]::IsNaN($v) -or [single]::IsInfinity($v)) { throw "Nonfinite float at index $i." }
                $values[$i] = $v
            }
        } finally { $reader.Dispose() }
        return [pscustomobject]@{ values=$values; preExposure=$exposure; error=$null }
    } catch { return [pscustomobject]@{ error="$imagePath — $($_.Exception.Message)" } }
}
function Reference-White($first, $settled) {
    $luminances = [Collections.Generic.List[double]]::new()
    foreach ($frame in @($first,$settled)) {
        if (!$frame -or $frame.error) { continue }
        for ($i=0; $i -lt $frame.values.Length; $i+=4) {
            $r = [math]::Max(0,[double]$frame.values[$i] / $frame.preExposure)
            $g = [math]::Max(0,[double]$frame.values[$i+1] / $frame.preExposure)
            $b = [math]::Max(0,[double]$frame.values[$i+2] / $frame.preExposure)
            [void]$luminances.Add(0.2126*$r + 0.7152*$g + 0.0722*$b)
        }
    }
    if ($luminances.Count -eq 0) { return 1.0 }
    $luminances.Sort()
    $index = [int][math]::Floor(0.99 * ($luminances.Count-1))
    return [math]::Max($luminances[$index], 1e-6)
}
function Byte-Color([double]$linear, [double]$white) {
    $v = [math]::Max(0,$linear) / $white
    $v = $v / (1+$v)
    $srgb = if ($v -le 0.0031308) { 12.92*$v } else { 1.055*[math]::Pow($v,1.0/2.4)-0.055 }
    return [int][math]::Round([math]::Min(255,[math]::Max(0,$srgb*255)))
}
function Heat-Color([double]$error, [double]$threshold) {
    if ($error -eq 0) { return [Drawing.Color]::FromArgb(8,10,18) }
    $stops = @(
        @(8,10,18), @(39,40,119), @(0,157,205), @(248,216,67),
        @(245,126,37), @(210,37,44), @(250,250,250)
    )
    $position = [math]::Min(6,[math]::Max(0,[math]::Log10($error/$threshold)+3))
    $lower = [int][math]::Floor($position)
    $upper = [math]::Min(6,$lower+1)
    $mix = $position-$lower
    $red = [int][math]::Round($stops[$lower][0]*(1-$mix)+$stops[$upper][0]*$mix)
    $green = [int][math]::Round($stops[$lower][1]*(1-$mix)+$stops[$upper][1]*$mix)
    $blue = [int][math]::Round($stops[$lower][2]*(1-$mix)+$stops[$upper][2]*$mix)
    return [Drawing.Color]::FromArgb($red,$green,$blue)
}
function Image-Url($frame, [double]$white, $reference, [double]$heatThreshold=$maxTolerance) {
    $bitmap = [Drawing.Bitmap]::new($width,$height)
    try {
        for ($y=0; $y -lt $height; $y++) {
            for ($x=0; $x -lt $width; $x++) {
                $i = ($y*$width+$x)*4
                if ($reference) {
                    $difference = 0.0
                    for ($c=0; $c -lt 3; $c++) {
                        $a = [double]$reference.values[$i+$c] / $reference.preExposure
                        $b = [double]$frame.values[$i+$c] / $frame.preExposure
                        $difference = [math]::Max($difference,[math]::Abs($a-$b))
                    }
                    $color = Heat-Color $difference $heatThreshold
                } else {
                    $r = Byte-Color ([double]$frame.values[$i] / $frame.preExposure) $white
                    $g = Byte-Color ([double]$frame.values[$i+1] / $frame.preExposure) $white
                    $b = Byte-Color ([double]$frame.values[$i+2] / $frame.preExposure) $white
                    $color = [Drawing.Color]::FromArgb($r,$g,$b)
                }
                $bitmap.SetPixel($x,$y,$color)
            }
        }
        $stream = [IO.MemoryStream]::new()
        try {
            $bitmap.Save($stream,[Drawing.Imaging.ImageFormat]::Png)
            return 'data:image/png;base64,'+[Convert]::ToBase64String($stream.ToArray())
        } finally { $stream.Dispose() }
    } finally { $bitmap.Dispose() }
}
function Metric-Line($metric) {
    if (!$metric) { return '<p class="muted">No numeric comparison was recorded.</p>' }
    $location = if ($metric.maxLocation) { " at ($($metric.maxLocation.x), $($metric.maxLocation.y), $($metric.maxLocation.channel))" } else { '' }
    return '<div class="metrics"><span>Mean Δ <b>'+ (Escape-Html ([math]::Round([double]$metric.meanDifference,7))) +
        '</b> / ±'+(Escape-Html $report.thresholds.meanAbsolute)+'</span><span>RMSE <b>'+
        (Escape-Html ([math]::Round([double]$metric.rmse,7)))+'</b> / '+(Escape-Html $report.thresholds.rmse)+
        '</span><span>Max |Δ| <b>'+(Escape-Html ([math]::Round([double]$metric.maxAbsoluteError,7)))+
        '</b> / '+(Escape-Html $report.thresholds.maxAbsolute)+(Escape-Html $location)+'</span></div>'
}
$parts = [Collections.Generic.List[string]]::new()
[void]$parts.Add(@'
<!doctype html><html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>DXRPlayground render comparison</title>
<style>
:root{color-scheme:dark;font-family:Segoe UI,Arial,sans-serif;background:#10131b;color:#e9edf4}
body{max-width:1560px;margin:auto;padding:24px}h1{margin-bottom:4px}h2{margin:0}p{line-height:1.5}
header,.case{background:#191f2b;border:1px solid #313a4a;border-radius:12px;padding:20px;margin-bottom:18px}
.subtle,.muted{color:#abb6c9}.controls{display:flex;gap:20px;align-items:center;flex-wrap:wrap;margin:20px 0}
input[type=search]{background:#10131b;color:inherit;border:1px solid #526077;border-radius:6px;padding:9px;min-width:270px}
.case-head{display:flex;gap:12px;align-items:center}.badge{font-size:12px;font-weight:700;padding:4px 8px;border-radius:5px;background:#286946}
.case.bad .badge,header.bad .badge{background:#9b3434}.error{color:#ffb3a9;white-space:pre-wrap;overflow-wrap:anywhere}
.frame{border-top:1px solid #343c4a;margin-top:18px;padding-top:16px}.frame h3{margin:0 0 8px}
.grid{display:grid;grid-template-columns:repeat(3,minmax(0,1fr));gap:14px}
figure{margin:0;min-width:0}figcaption{margin-bottom:6px;color:#d2dbea}
.viewport{overflow:auto;border:1px solid #40506a;background:#080b10;min-height:100px}
.viewport img{display:block;width:100%;height:auto;image-rendering:pixelated}
.wipe{position:relative}.wipe .overlay{position:absolute;inset:0;clip-path:inset(0 50% 0 0)}
.metrics{display:flex;gap:10px;flex-wrap:wrap;margin-top:10px}.metrics span{background:#242c3b;border-radius:5px;padding:7px 9px}
.legend{height:14px;border-radius:3px;background:linear-gradient(90deg,#080a12,#272877,#009dcd,#f8d843,#f57e25,#d2252c,#fafafa)}
.notice{padding:10px 14px;border:1px solid #d3ac53;border-radius:8px;background:#28251b;color:#f3d99b}
.legend-labels{display:flex;justify-content:space-between;font-size:11px;color:#bdc8dc}.toolbar{display:flex;gap:18px;align-items:center;flex-wrap:wrap;margin-top:8px}
pre{white-space:pre-wrap;overflow-wrap:anywhere}@media(max-width:900px){.grid{grid-template-columns:1fr}}
</style></head><body>
'@)
$status = Escape-Html $report.status
$headerClass = if ($report.status -eq 'PASS') { '' } else { 'bad' }
$kind = Escape-Html $report.kind
[void]$parts.Add("<header class='$headerClass'><h1>Render comparison <span class='badge'>$status</span></h1><p class='subtle'>$kind · $width × $height · $($report.capture.settledFrames) frames · $($report.cases.Count) cases</p><p>Linear radiance is divided by each capture's recorded pre-exposure before display. Reference and candidate use one tone map and one display exposure per case, chosen from the reference's 99th percentile luminance. Negative values are clipped only in previews. Metrics use the original signed linear values.</p><p class='subtle'>This report detects regressions against recorded output. A matching image does not establish physical correctness. For direct lighting, the agent health run also writes a separate DI correctness report; a replay PASS never overrides a DI correctness FAIL.</p></header>")
if ($report.label) { [void]$parts.Add("<p class='notice'>$(Escape-Html $report.label)</p>") }
[void]$parts.Add('<div class="controls"><input id="search" type="search" placeholder="Find case or scene"><label><input id="failOnly" type="checkbox"> Failures only</label></div>')
foreach ($item in $report.cases) {
    $bad = $item.status -ne 'PASS'
    $class = if ($bad) { 'case bad' } else { 'case' }
    $name = Escape-Html $item.name
    $scene = Escape-Html $item.scene
    $caseStatus = Escape-Html $item.status
    [void]$parts.Add("<section class='$class' data-name='$name $scene'><div class='case-head'><h2>$name</h2><span class='badge'>$caseStatus</span><span class='subtle'>$scene</span></div>")
    if ($item.error) { [void]$parts.Add("<p class='error'>$(Escape-Html $item.error)</p>") }
    $candidateFirst = Read-Frame $report.candidate $item.name 'first'
    $candidateSettled = Read-Frame $report.candidate $item.name 'settled'
    $referenceFirst = if ($report.mode -ne 'Record') { Read-Frame $report.baseline $item.name 'first' } else { $null }
    $referenceSettled = if ($report.mode -ne 'Record') { Read-Frame $report.baseline $item.name 'settled' } else { $null }
    $white = if ($report.mode -eq 'Record') { Reference-White $candidateFirst $candidateSettled } else { Reference-White $referenceFirst $referenceSettled }
    [void]$parts.Add("<p class='subtle'>Shared display white point: $([math]::Round($white,5)) linear radiance. Tone map: positive RGB / (RGB + white point), then sRGB.</p>")
    foreach ($frameName in @('first','settled')) {
        $candidate = if ($frameName -eq 'first') { $candidateFirst } else { $candidateSettled }
        $reference = if ($frameName -eq 'first') { $referenceFirst } else { $referenceSettled }
        [void]$parts.Add("<div class='frame'><h3>$(Escape-Html $frameName)</h3>")
        if ($candidate.error) { [void]$parts.Add("<p class='error'>Candidate: $(Escape-Html $candidate.error)</p>") }
        if ($report.mode -ne 'Record' -and $reference.error) { [void]$parts.Add("<p class='error'>Reference: $(Escape-Html $reference.error)</p>") }
        if (!$candidate.error -and ($report.mode -eq 'Record' -or !$reference.error)) {
            $candidateUrl = Image-Url $candidate $white $null
            if ($report.mode -eq 'Record') {
                [void]$parts.Add("<div class='grid'><figure><figcaption>Captured image</figcaption><div class='viewport'><img alt='$(Escape-Html $item.name) $frameName capture' src='$candidateUrl'></div></figure></div>")
            } else {
                $referenceUrl = Image-Url $reference $white $null
                $heatUrl = Image-Url $candidate $white $reference
                [void]$parts.Add("<div class='grid'><figure><figcaption>Reference</figcaption><div class='viewport'><img alt='$name $frameName reference' src='$referenceUrl'></div></figure><figure><figcaption>Candidate</figcaption><div class='viewport'><img alt='$name $frameName candidate' src='$candidateUrl'></div></figure><figure><figcaption>Absolute RGB difference / max threshold</figcaption><div class='viewport'><img alt='$name $frameName difference heatmap' src='$heatUrl'></div><div class='legend'></div><div class='legend-labels'><span>0</span><span>0.01×</span><span>0.1×</span><span>1×</span><span>10×</span><span>100×</span><span>1000×</span></div></figure></div>")
                [void]$parts.Add("<div class='toolbar'><label>Wipe <input class='wipe-range' type='range' min='0' max='100' value='50'></label><div class='viewport wipe'><img alt='Reference and candidate wipe' src='$referenceUrl'><img class='overlay' alt='' src='$candidateUrl'></div></div>")
                $metric = $item.$frameName
                [void]$parts.Add((Metric-Line $metric))
            }
        } else {
            if (!$candidate.error) {
                $candidateUrl = Image-Url $candidate $white $null
                [void]$parts.Add("<figure><figcaption>Candidate only</figcaption><div class='viewport'><img alt='$name $frameName candidate' src='$candidateUrl'></div></figure>")
            }
            if ($report.mode -ne 'Record' -and !$reference.error) {
                $referenceUrl = Image-Url $reference $white $null
                [void]$parts.Add("<figure><figcaption>Reference only</figcaption><div class='viewport'><img alt='$name $frameName reference' src='$referenceUrl'></div></figure>")
            }
        }
        [void]$parts.Add('</div>')
    }
    [void]$parts.Add('</section>')
}
foreach ($relation in @($report.stageSensitivity)) {
    $bad = $relation.status -ne 'PASS'
    $class = if ($bad) { 'case bad' } else { 'case' }
    $fromName = Escape-Html $relation.from
    $toName = Escape-Html $relation.to
    $status = Escape-Html $relation.status
    $frameName = [string]$relation.frame
    if ($frameName -notin @('first','settled')) { $frameName = 'settled' }
    [void]$parts.Add("<section class='$class' data-name='$fromName $toName stage sensitivity'><div class='case-head'><h2>Stage sensitivity: $fromName → $toName</h2><span class='badge'>$status</span></div>")
    [void]$parts.Add("<p>$(Escape-Html $frameName) max |Δ|: <b>$(Escape-Html $relation.maxDifference)</b>. Required difference &gt; $(Escape-Html $relation.threshold) linear radiance.</p>")
    $from = Read-Frame $report.candidate $relation.from $frameName
    $to = Read-Frame $report.candidate $relation.to $frameName
    if ($from.error) { [void]$parts.Add("<p class='error'>From: $(Escape-Html $from.error)</p>") }
    if ($to.error) { [void]$parts.Add("<p class='error'>To: $(Escape-Html $to.error)</p>") }
    if (!$from.error -and !$to.error) {
        $white = Reference-White $from $null
        $fromUrl = Image-Url $from $white $null
        $toUrl = Image-Url $to $white $null
        $heatUrl = Image-Url $to $white $from ([math]::Max([double]$relation.threshold,1e-12))
        [void]$parts.Add("<p class='subtle'>Both previews use the from-stage display white point $([math]::Round($white,5)). Heat scale is relative to this relation's required difference.</p>")
        [void]$parts.Add("<div class='grid'><figure><figcaption>From stage</figcaption><div class='viewport'><img alt='$fromName $frameName stage' src='$fromUrl'></div></figure><figure><figcaption>To stage</figcaption><div class='viewport'><img alt='$toName $frameName stage' src='$toUrl'></div></figure><figure><figcaption>Absolute RGB difference / sensitivity threshold</figcaption><div class='viewport'><img alt='$fromName to $toName difference' src='$heatUrl'></div><div class='legend'></div><div class='legend-labels'><span>0</span><span>0.01×</span><span>0.1×</span><span>1×</span><span>10×</span><span>100×</span><span>1000×</span></div></figure></div>")
    }
    [void]$parts.Add('</section>')
}
[void]$parts.Add(@'
<script>
const search=document.getElementById('search'),failOnly=document.getElementById('failOnly');
function filter(){const q=search.value.toLowerCase();document.querySelectorAll('.case').forEach(c=>c.hidden=!(c.dataset.name.toLowerCase().includes(q))||(failOnly.checked&&!c.classList.contains('bad')))}
search.addEventListener('input',filter);failOnly.addEventListener('change',filter);
document.querySelectorAll('.wipe-range').forEach(r=>r.addEventListener('input',()=>{r.parentElement.nextElementSibling.querySelector('.overlay').style.clipPath='inset(0 '+(100-r.value)+'% 0 0)'}));
</script></body></html>
'@)
$htmlPath = Join-Path $run 'report.html'
[IO.File]::WriteAllText($htmlPath,($parts -join [Environment]::NewLine),[Text.UTF8Encoding]::new($false))
Write-Host "Visual report: $htmlPath"
