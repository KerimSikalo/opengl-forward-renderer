# Downloads the source photo textures for the Erosion (PRS) scene from
# Poly Haven (https://polyhaven.com, all CC0) into build/erosion_texture_sources.
# The packed textures in assets/textures/erosion are made from them by
# pack_textures (see README.md next to this script). Only needed to rebuild
# the packed textures; the scene itself uses only assets/textures/erosion.
#
#   powershell -ExecutionPolicy Bypass -File tools/erosion_textures/download_sources.ps1 [-Resolution 4k]

param(
    [string]$Resolution = "4k",
    [string]$OutDir = ""
)

$ErrorActionPreference = "Stop"
$root = Resolve-Path (Join-Path $PSScriptRoot "..\..")
if (-not $OutDir) { $OutDir = Join-Path $root "build\erosion_texture_sources" }
New-Item -ItemType Directory -Force $OutDir | Out-Null

# Layer name -> Poly Haven asset id. Keep the order in sync with
# kLayers in pack_textures.cpp and ErosionTextures.cpp.
$layers = [ordered]@{
    grass  = "rocky_terrain_02"
    dirt   = "brown_mud_dry"
    rock   = "rock_wall_02"
    sand   = "coast_sand_01"
    snow   = "snow_02"
    gravel = "river_small_rocks"
}
# Poly Haven map name -> our file suffix.
$maps = [ordered]@{
    Diffuse      = "diff"
    nor_gl       = "nor"
    Rough        = "rough"
    Displacement = "disp"
    AO           = "ao"
}

foreach ($layer in $layers.Keys) {
    $id = $layers[$layer]
    $files = Invoke-RestMethod "https://api.polyhaven.com/files/$id"
    foreach ($map in $maps.Keys) {
        $entry = $files.$map.$Resolution.jpg
        if (-not $entry) { throw "$id has no $map $Resolution jpg" }
        $dst = Join-Path $OutDir ("{0}_{1}.jpg" -f $layer, $maps[$map])
        if ((Test-Path $dst) -and ((Get-Item $dst).Length -eq $entry.size)) {
            Write-Host "ok    $dst"
            continue
        }
        Write-Host ("get   {0} {1} ({2:N1} MB)" -f $id, $map, ($entry.size / 1MB))
        Invoke-WebRequest -UseBasicParsing $entry.url -OutFile $dst
    }
}
Write-Host "Sources in $OutDir"
