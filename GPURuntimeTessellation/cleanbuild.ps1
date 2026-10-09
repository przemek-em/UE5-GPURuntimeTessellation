param([switch]$SkipClean)
$ErrorActionPreference = 'Stop'
$pluginRoot = (Resolve-Path -LiteralPath $PSScriptRoot).Path
$engineRoot = (Resolve-Path -LiteralPath (Join-Path $pluginRoot '..\..\..\..')).Path
$expectedPluginRoot = Join-Path $engineRoot 'Engine\Plugins\Experimental\GPURuntimeTessellation'
if ($pluginRoot -ne $expectedPluginRoot -or -not (Test-Path -LiteralPath (Join-Path $engineRoot 'Engine\Build\BatchFiles\Build.bat'))) {
    throw 'Run this script from the GPURuntimeTessellation engine plugin directory.'
}
if (Get-Process -Name UnrealEditor,UnrealEditor-Cmd -ErrorAction SilentlyContinue) {
    throw 'Close Unreal Editor before rebuilding its loaded plugin DLL.'
}
if (-not $SkipClean) {
    # Module-only builds relink the DLL but do not recreate UnrealEditor.modules.
    # Retain Binaries so its engine BuildId manifest survives the clean.
    foreach ($folder in @('Intermediate')) {
        $cleanTarget = [System.IO.Path]::GetFullPath((Join-Path $pluginRoot $folder))
        if (-not $cleanTarget.StartsWith($pluginRoot + [System.IO.Path]::DirectorySeparatorChar, [System.StringComparison]::OrdinalIgnoreCase)) {
            throw 'Refusing to clean a path outside this plugin.'
        }
        if (Test-Path -LiteralPath $cleanTarget) { Remove-Item -LiteralPath $cleanTarget -Recurse -Force }
    }
}
Push-Location -LiteralPath $engineRoot
try {
    & '.\Engine\Build\BatchFiles\Build.bat' UnrealEditor Win64 Development `
        ('-Plugin=' + (Join-Path $pluginRoot 'GPURuntimeTessellation.uplugin')) `
        '-Module=GPURuntimeTessellation' '-NoHotReloadFromIDE' '-NoUBTMakefiles' '-NoUBA' '-NoUBALocal'
    if ($LASTEXITCODE -ne 0) { throw "Plugin build failed with exit code $LASTEXITCODE." }
    $pluginManifestPath = Join-Path $pluginRoot 'Binaries\Win64\UnrealEditor.modules'
    if (-not (Test-Path -LiteralPath $pluginManifestPath)) {
        # A first module-only build also needs a discovery manifest for this engine.
        $engineManifest = Get-Content -Raw -LiteralPath (Join-Path $engineRoot 'Engine\Binaries\Win64\UnrealEditor.modules') | ConvertFrom-Json
        $pluginManifest = [ordered]@{
            BuildId = $engineManifest.BuildId
            Modules = [ordered]@{ GPURuntimeTessellation = 'UnrealEditor-GPURuntimeTessellation.dll' }
        }
        $pluginManifest | ConvertTo-Json -Depth 3 | Set-Content -LiteralPath $pluginManifestPath -Encoding ASCII
    }
} finally {
    Pop-Location
}
