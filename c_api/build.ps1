# Builds retina.dll, retina.lib, retina.h, the shaders and the C example into .\salida\c_api_win.
# Needs the tools of entorno.ps1 (.tools\blood, .tools\llvm, glslang in .tools\vksdk\Bin). Run from anywhere.
$ErrorActionPreference = 'Stop'
. "$PSScriptRoot\..\entorno.ps1"
$raiz = Split-Path $PSScriptRoot
$sal = "$raiz\salida\c_api_win"
New-Item -ItemType Directory -Force "$sal\shaders" | Out-Null
function Paso { param([scriptblock]$orden) & $orden; if ($LASTEXITCODE) { throw "failed: $orden" } }
Push-Location $raiz
try {
    foreach ($s in 'trazador', 'piel', 'revelado', 'movimiento', 'estabiliza', 'primero') {
        Paso { glslang --quiet -V -g0 --target-env vulkan1.3 -Ishaders -o "$sal\shaders\$s.spv" "shaders\$s.comp" }
    }
    Paso { glslang --quiet -V -g0 --target-env vulkan1.3 -Ishaders -S rgen -DRAYOS -o "$sal\shaders\trazador_rayos.spv" shaders\trazador.comp }
    Paso { glslang --quiet -V -g0 --target-env vulkan1.3 -Ishaders -S rgen -DRAYOS -DSER -o "$sal\shaders\trazador_ser.spv" shaders\trazador.comp }
    Paso { blood pkg fetch }
    Paso { blood --color never build . --emit cdylib --emit-header "$sal\retina.h" -o "$sal\retina.dll" }
    if (-not (Test-Path "$sal\retina.lib")) { throw "blood left no import library next to retina.dll" }
    Paso { clang -O2 -Wall -Wextra "-I$sal" c_api\example.c "$sal\retina.lib" -o "$sal\example.exe" }
} finally { Pop-Location }
"built $sal; try: $sal\example.exe $sal\shaders $sal\out.ppm"
