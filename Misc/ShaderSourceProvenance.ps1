function Get-DxrShaderSourceHashes([string]$WorkingDirectory) {
    $shaderRoot = Join-Path ([IO.Path]::GetFullPath($WorkingDirectory)) 'Shader'
    $hashes = [ordered]@{}
    if (!(Test-Path -LiteralPath $shaderRoot -PathType Container)) { return $hashes }

    # Enumerate both first-party sources and vendored includes from the actual runtime.
    # Opening each top-level directory explicitly supports shader and vendor junctions.
    $files = foreach ($item in Get-ChildItem -LiteralPath $shaderRoot -Force) {
        if ($item.PSIsContainer) {
            Get-ChildItem -LiteralPath $item.FullName -File -Recurse -Force
        } else {
            $item
        }
    }

    $prefix = $shaderRoot.TrimEnd('\', '/') + [IO.Path]::DirectorySeparatorChar
    $extensions = @('.h', '.hpp', '.hlsl', '.hlsli', '.slang', '.inl')
    foreach ($file in ($files | Where-Object { $_.Extension -in $extensions } | Sort-Object FullName)) {
        if (!$file.FullName.StartsWith($prefix, [StringComparison]::OrdinalIgnoreCase)) {
            throw "Shader path is outside the runtime Shader directory: $($file.FullName)"
        }
        $relative = 'Shader\' + $file.FullName.Substring($prefix.Length).Replace('/', '\')
        $hashes[$relative] = (Get-FileHash -LiteralPath $file.FullName -Algorithm SHA256).Hash
    }
    return $hashes
}
