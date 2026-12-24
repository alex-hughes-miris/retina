#!/bin/sh
# Builds libretina.so, retina.h, the shaders and the C example into ./salida/c_api.
# Needs blood 0.0.22, a C compiler and glslang on the PATH. Run from anywhere.
set -eu
raiz=$(cd "$(dirname "$0")/.." && pwd)
sal="$raiz/salida/c_api"
cc=${CC:-${BLOOD_CC:-clang}}
mkdir -p "$sal/shaders"
cd "$raiz"
for s in trazador piel revelado movimiento estabiliza primero; do
    glslang --quiet -V -g0 --target-env vulkan1.3 -Ishaders -o "$sal/shaders/$s.spv" "shaders/$s.comp"
done
glslang --quiet -V -g0 --target-env vulkan1.3 -Ishaders -S rgen -DRAYOS -o "$sal/shaders/trazador_rayos.spv" shaders/trazador.comp
glslang --quiet -V -g0 --target-env vulkan1.3 -Ishaders -S rgen -DRAYOS -DSER -o "$sal/shaders/trazador_ser.spv" shaders/trazador.comp
blood pkg fetch
blood build . --emit cdylib --emit-header "$sal/retina.h" -o "$sal/libretina.so"
"$cc" -O2 -Wall -Wextra -I"$sal" c_api/example.c -L"$sal" -lretina -Wl,-rpath,"$sal" -o "$sal/example"
echo "built $sal; try: $sal/example $sal/shaders $sal/out.ppm"
