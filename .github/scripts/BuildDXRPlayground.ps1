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

$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
$msbuild = if (Test-Path -LiteralPath $vswhere -PathType Leaf) {
    & $vswhere -latest -products '*' -find 'MSBuild\Current\Bin\MSBuild.exe' | Select-Object -First 1
}
$msbuildRestoreSucceeded = $false
if (-not [string]::IsNullOrWhiteSpace($msbuild) -and (Test-Path -LiteralPath $msbuild -PathType Leaf)) {
    & $msbuild $project /t:Restore '/p:RestoreProjectStyle=PackageReference' '/p:NuGetTargetMoniker=native,Version=v0.0' /v:minimal
    $msbuildRestoreSucceeded = $LASTEXITCODE -eq 0
}

$packageRoot = if ([string]::IsNullOrWhiteSpace($env:NUGET_PACKAGES)) {
    Join-Path $env:USERPROFILE '.nuget\packages'
} else {
    $env:NUGET_PACKAGES
}
$d3d12Package = Join-Path $packageRoot 'microsoft.direct3d.d3d12\1.619.2'
$dxcPackage = Join-Path $packageRoot 'microsoft.direct3d.dxc\1.9.2602.17'
$pixPackage = Join-Path $packageRoot 'winpixeventruntime\1.0.240308001'
$d3d12Headers = Join-Path $d3d12Package 'build\native\include'
$d3d12Include = Join-Path $d3d12Headers 'd3dx12'
$dxcHeaders = Join-Path $dxcPackage 'build\native\include'
$dxcLib = Join-Path $dxcPackage 'build\native\lib\x64'
$dxcBin = Join-Path $dxcPackage 'build\native\bin\x64'
$pixInclude = Join-Path $pixPackage 'Include\WinPixEventRuntime'
$pixBin = Join-Path $pixPackage 'bin\x64'
$requiredHeaders = @(
    (Join-Path $d3d12Headers 'd3d12.h'),
    (Join-Path $d3d12Include 'd3dx12.h'),
    (Join-Path $dxcHeaders 'dxcapi.h'),
    (Join-Path $pixInclude 'pix3.h')
)
$restoreComplete = $msbuildRestoreSucceeded -and @($requiredHeaders | Where-Object { -not (Test-Path -LiteralPath $_ -PathType Leaf) }).Count -eq 0
if (-not $restoreComplete) {
    $restoreRoot = Join-Path $env:RUNNER_TEMP 'dxr-nuget-restore'
    [void][IO.Directory]::CreateDirectory($restoreRoot)
    $restoreProject = Join-Path $restoreRoot 'NativePackageRestore.csproj'
    $restoreText = @'
<Project Sdk="Microsoft.NET.Sdk">
  <PropertyGroup><TargetFramework>net8.0</TargetFramework></PropertyGroup>
  <ItemGroup>
    <PackageReference Include="Microsoft.Direct3D.D3D12" Version="1.619.2" />
    <PackageReference Include="Microsoft.Direct3D.DXC" Version="1.9.2602.17" />
    <PackageReference Include="WinPixEventRuntime" Version="1.0.240308001" />
  </ItemGroup>
</Project>
'@
    [IO.File]::WriteAllText($restoreProject, $restoreText)
    & dotnet restore $restoreProject --verbosity minimal
    if ($LASTEXITCODE -ne 0) { throw "Pinned NuGet package fallback restore failed: $LASTEXITCODE" }
}

foreach ($header in $requiredHeaders) {
    if (-not (Test-Path -LiteralPath $header -PathType Leaf)) {
        throw "Required NuGet header is missing after restore: $header"
    }
}
foreach ($library in @((Join-Path $dxcLib 'dxcompiler.lib'), (Join-Path $pixBin 'WinPixEventRuntime.lib'))) {
    if (-not (Test-Path -LiteralPath $library -PathType Leaf)) {
        throw "Required NuGet library is missing after restore: $library"
    }
}

$env:CL = '/EHsc /I"{0}" /I"{1}" /I"{2}" /I"{3}"' -f $d3d12Headers, $d3d12Include, $dxcHeaders, $pixInclude
$env:LINK = '/LIBPATH:"{0}" /LIBPATH:"{1}" dxcompiler.lib WinPixEventRuntime.lib' -f $dxcLib, $pixBin
& cmake --build build-ci --config Debug --resolve-package-references=off --parallel 4
if ($LASTEXITCODE -ne 0) { throw "CMake build failed: $LASTEXITCODE" }

$outputDir = Join-Path (Resolve-Path 'build-ci').Path 'Debug'
[void][IO.Directory]::CreateDirectory($outputDir)
$runtimeDlls = @(
    (Join-Path $d3d12Package 'build\native\bin\x64\D3D12Core.dll'),
    (Join-Path $d3d12Package 'build\native\bin\x64\d3d12SDKLayers.dll'),
    (Join-Path $d3d12Package 'build\native\bin\x64\D3D12StateObjectCompiler.dll'),
    (Join-Path $dxcBin 'dxcompiler.dll'),
    (Join-Path $dxcBin 'dxil.dll'),
    (Join-Path $pixBin 'WinPixEventRuntime.dll')
)
foreach ($dll in $runtimeDlls) {
    if (-not (Test-Path -LiteralPath $dll -PathType Leaf)) {
        throw "Required NuGet runtime DLL is missing: $dll"
    }
    Copy-Item -LiteralPath $dll -Destination $outputDir -Force
}
