$ErrorActionPreference = 'Stop'

$repo = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$tempRoot = $env:RUNNER_TEMP
if ([string]::IsNullOrWhiteSpace($tempRoot)) {
    throw 'RUNNER_TEMP is required.'
}
New-Item -ItemType Directory -Force -Path $tempRoot | Out-Null

$dxc = $env:DXC_PATH
if ([string]::IsNullOrWhiteSpace($dxc)) {
    $restoreRoot = Join-Path $tempRoot 'dxr-dxc-restore'
    $packages = Join-Path $tempRoot 'dxr-nuget-packages'
    New-Item -ItemType Directory -Force -Path $restoreRoot, $packages | Out-Null
    $project = Join-Path $restoreRoot 'DxcRestore.csproj'
    $projectText = @'
<Project Sdk="Microsoft.NET.Sdk">
  <PropertyGroup><TargetFramework>net8.0</TargetFramework></PropertyGroup>
  <ItemGroup><PackageReference Include="Microsoft.Direct3D.DXC" Version="1.9.2602.17" /></ItemGroup>
</Project>
'@
    [System.IO.File]::WriteAllText($project, $projectText)
    & dotnet restore $project --packages $packages --verbosity minimal
    if ($LASTEXITCODE -ne 0) { throw "DXC package restore failed: $LASTEXITCODE" }

    $dxc = Join-Path $packages 'microsoft.direct3d.dxc\1.9.2602.17\build\native\bin\x64\dxc.exe'
}
if (-not (Test-Path -LiteralPath $dxc)) { throw "DXC executable missing: $dxc" }

$shaders = [ordered]@{
    RayQueryCS = 'Shader\Renderer\RayQuery.hpp'
    MitsubaRayQueryCS = 'Shader\Renderer\RayQuery.hpp'
    ReservoirInitializeCS = 'Shader\Renderer\RayQuery.hpp'
    ReservoirTemporalCS = 'Shader\Renderer\RayQuery.hpp'
    ReservoirSpatialCS = 'Shader\Renderer\RayQuery.hpp'
    NanoVDBVisualizeCS = 'Shader\Features\Volume\NanoVDBVisualize.hpp'
    BRDFSliceCS = 'Shader\Features\BRDFExplorer\BRDFSlice.hpp'
    SeedCS = 'Shader\Features\Fluid\Fluid.hpp'
    AddSourcesCS = 'Shader\Features\Fluid\Fluid.hpp'
    DiffuseCS = 'Shader\Features\Fluid\Fluid.hpp'
    DivergenceCS = 'Shader\Features\Fluid\Fluid.hpp'
    PressureCS = 'Shader\Features\Fluid\Fluid.hpp'
    ProjectCS = 'Shader\Features\Fluid\Fluid.hpp'
    AdvectVelocityCS = 'Shader\Features\Fluid\Fluid.hpp'
    AdvectDyeCS = 'Shader\Features\Fluid\Fluid.hpp'
    DisplayCS = 'Shader\Features\Fluid\Fluid.hpp'
}
$outputRoot = Join-Path $tempRoot ('dxr-shader-check-' + [guid]::NewGuid().ToString('N'))
[void][IO.Directory]::CreateDirectory($outputRoot)
$includes = @(
    (Join-Path $repo 'Shader'),
    (Join-Path $repo 'Source\Thirdparty'),
    (Join-Path $repo 'Source\Thirdparty\openvdb')
)
$arguments = @(
    '-T', 'cs_6_9', '-HV', '2021', '-WX',
    '-all_resources_bound', '-disable-payload-qualifiers', '-enable-16bit-types'
)
foreach ($include in $includes) { $arguments += @('-I', $include) }
$defines = @(
    'SHADER_PROFILE_LIB=0', 'SHADER_PROFILE_CS=1', 'SHADER_PROFILE_PS=0', 'SHADER_PROFILE_VS=0',
    'SHADER_DEBUG=0', 'USE_TEXTURE=1', 'NVAPI_SER=0', 'NVAPI_LSS=0', 'NVAPI_CLUSTERS=0',
    'NANOVDB_USE_TEXTURE=0',
    'USE_BSDF_Light=1', 'USE_BSDF_Diffuse=1', 'USE_BSDF_Conductor=1',
    'USE_BSDF_RoughConductor=1', 'USE_BSDF_Dielectric=1', 'USE_BSDF_ThinDielectric=1',
    'USE_BSDF_RoughDielectric=1', 'USE_BSDF_pbrMetallicRoughness=1',
    'USE_BSDF_pbrSpecularGlossiness=1', 'USE_BSDF_Explorer=1', 'USE_BSDF_Unsupported=1'
)
foreach ($define in $defines) { $arguments += @('-D', $define) }
$version = (Get-Item -LiteralPath $dxc).VersionInfo.FileVersion
foreach ($entry in $shaders.Keys) {
    $shader = Join-Path $repo $shaders[$entry]
    $output = Join-Path $outputRoot "$entry.dxil"
    $entryArguments = $arguments + @('-E', $entry, '-D', "ENTRY_POINT_${entry}=1", '-Fo', $output, $shader)
    Write-Host "Compiling $entry with DXC $version"
    & $dxc @entryArguments
    if ($LASTEXITCODE -ne 0) { throw "$entry compilation failed: $LASTEXITCODE" }
    if (!(Test-Path -LiteralPath $output -PathType Leaf) -or (Get-Item -LiteralPath $output).Length -eq 0) {
        throw "DXC reported success for $entry but produced no DXIL output."
    }
    Write-Host "Shader compile passed: $output"
}
