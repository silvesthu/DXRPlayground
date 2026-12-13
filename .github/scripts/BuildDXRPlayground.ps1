$ErrorActionPreference = 'Stop'

& cmake -S . -B build-ci -G 'Visual Studio 17 2022' -A x64
if ($LASTEXITCODE -ne 0) { throw "CMake configure failed: $LASTEXITCODE" }

$project = Join-Path (Resolve-Path 'build-ci').Path 'DXRPlayground.vcxproj'
if (-not (Test-Path -LiteralPath $project -PathType Leaf)) {
    throw "Generated Visual Studio project is missing: $project"
}
$projectText = [IO.File]::ReadAllText($project)
foreach ($package in @('Microsoft.Direct3D.D3D12', 'Microsoft.Direct3D.DXC', 'WinPixEventRuntime')) {
    if (-not $projectText.Contains($package)) {
        throw "Generated project is missing NuGet PackageReference: $package"
    }
}

& cmake --build build-ci --config Debug --resolve-package-references=only
if ($LASTEXITCODE -ne 0) { throw "NuGet package restore failed: $LASTEXITCODE" }

$packageRoot = if ([string]::IsNullOrWhiteSpace($env:NUGET_PACKAGES)) {
    Join-Path $env:USERPROFILE '.nuget\packages'
} else {
    $env:NUGET_PACKAGES
}
$d3d12Headers = Join-Path $packageRoot 'microsoft.direct3d.d3d12\1.619.2\build\native\include'
$d3d12Include = Join-Path $d3d12Headers 'd3dx12'
$dxcHeaders = Join-Path $packageRoot 'microsoft.direct3d.dxc\1.9.2602.17\build\native\include'
$pixInclude = Join-Path $packageRoot 'winpixeventruntime\1.0.240308001\Include\WinPixEventRuntime'
foreach ($header in @(
    (Join-Path $d3d12Headers 'd3d12.h'),
    (Join-Path $d3d12Include 'd3dx12.h'),
    (Join-Path $dxcHeaders 'dxcapi.h'),
    (Join-Path $pixInclude 'pix3.h')
)) {
    if (-not (Test-Path -LiteralPath $header -PathType Leaf)) {
        throw "Required NuGet header is missing after restore: $header"
    }
}

$env:CL = '/EHsc /I"{0}" /I"{1}" /I"{2}" /I"{3}"' -f $d3d12Headers, $d3d12Include, $dxcHeaders, $pixInclude
& cmake --build build-ci --config Debug --resolve-package-references=off --parallel 4
if ($LASTEXITCODE -ne 0) { throw "CMake build failed: $LASTEXITCODE" }
