$ErrorActionPreference = 'Stop'

$restoreRoot = Join-Path $env:RUNNER_TEMP 'dxr-d3d12-restore'
[void][IO.Directory]::CreateDirectory($restoreRoot)
$project = Join-Path $restoreRoot 'D3D12Restore.csproj'
$projectText = @'
<Project Sdk="Microsoft.NET.Sdk">
  <PropertyGroup><TargetFramework>net8.0</TargetFramework></PropertyGroup>
  <ItemGroup><PackageReference Include="Microsoft.Direct3D.D3D12" Version="1.619.2" /></ItemGroup>
</Project>
'@
[IO.File]::WriteAllText($project, $projectText)
& dotnet restore $project --verbosity minimal
if ($LASTEXITCODE -ne 0) { throw "D3D12 header package restore failed: $LASTEXITCODE" }

$packageRoot = if ([string]::IsNullOrWhiteSpace($env:NUGET_PACKAGES)) {
    Join-Path $env:USERPROFILE '.nuget\packages'
} else {
    $env:NUGET_PACKAGES
}
$d3d12Headers = Join-Path $packageRoot 'microsoft.direct3d.d3d12\1.619.2\build\native\include'
$d3d12Include = Join-Path $d3d12Headers 'd3dx12'
foreach ($header in @((Join-Path $d3d12Headers 'd3d12.h'), (Join-Path $d3d12Include 'd3dx12.h'))) {
    if (-not (Test-Path -LiteralPath $header -PathType Leaf)) {
        throw "D3D12 package header is missing: $header"
    }
}

# Use the package's matching D3D12 headers and avoid MSVC warnings promoted by /WX.
$env:CL = "/EHsc /I`"$d3d12Headers`" /I`"$d3d12Include`""
& cmake -S . -B build-ci -G 'Visual Studio 17 2022' -A x64
if ($LASTEXITCODE -ne 0) { throw "CMake configure failed: $LASTEXITCODE" }
& cmake --build build-ci --config Release --parallel 4
if ($LASTEXITCODE -ne 0) { throw "CMake build failed: $LASTEXITCODE" }
