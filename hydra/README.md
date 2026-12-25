# hdRetina: Retina as a Hydra render delegate

A C++ plugin that lets Hydra render USD stages with Retina, on top of the engine's C API
(`src/motor/c_api.blood`, built as `libretina.so`).

Status: early. So far it has only been driven by the test program in this folder (`render_usd`), on
Mesa's CPU Vulkan driver. usdview, usdrecord and `UsdImagingGL.Engine` have not been tried: they go
through Hydra's task controller, which this delegate has not met yet.

## Build

Needs Blood 0.0.22 (0.0.21, the other release with a Windows compiler, was not tried), a C compiler, `glslang`, CMake and an OpenUSD build with imaging (developed against 26.03).

```sh
./c_api/build.sh                                   # libretina.so, retina.h, shaders -> salida/c_api
cmake -S hydra -B build -Dpxr_DIR=$USD -DCMAKE_PREFIX_PATH=$USD   # add -DCMAKE_NO_SYSTEM_FROM_IMPORTED=ON if
                                                                 # system headers such as stdlib.h go missing
cmake --build build -j
cmake --install build --prefix $WHERE
export PXR_PLUGINPATH_NAME=$WHERE/plugin/usd       # the renderer is then listed as "Retina"
```

`$WHERE/bin/render_usd <stage> <out.ppm> [width height] [camera path]` renders through Hydra without a
window or OpenGL. It is the test for this folder: it fails on an empty image and on any pixel that does
not match the `.expect` file next to the stage.

```sh
$WHERE/bin/render_usd hydra/test/assets/cubes.usda cubes.ppm 480 270
$WHERE/bin/render_usd hydra/test/assets/zup_cm.usda zup.ppm 480 270
$WHERE/bin/render_usd hydra/test/assets/textured.usda textured.ppm 480 270
$WHERE/bin/render_usd hydra/test/assets/lamps.usda lamps.ppm 480 360 /World/cam
$WHERE/bin/render_usd hydra/test/assets/compat.usda compat.ppm 480 360 /World/cam   # asks for retina:hdCyclesCompat itself
```

On Windows, with the tools where [`entorno.ps1`](../entorno.ps1) looks for them (`.tools\blood`, `.tools\llvm`,
`glslang.exe` in `.tools\vksdk\Bin`) and from a Visual Studio developer prompt:

```bat
powershell -File c_api\build.ps1                    &:: retina.dll, retina.lib, retina.h, shaders -> salida\c_api_win
cmake -S hydra -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -Dpxr_DIR=%USD% -DCMAKE_PREFIX_PATH=%USD%
cmake --build build
cmake --install build --prefix %WHERE%
set PXR_PLUGINPATH_NAME=%WHERE%\plugin\usd
set PATH=%USD%\bin;%USD%\lib;%PATH%
```

It was built there with MSVC 14.44 against OpenUSD 26.03 and run on an RTX 4070.

The engine needs Vulkan with ray queries. Without a GPU, Mesa's lavapipe (24.1 or newer) runs it on the CPU.
Set `HDRETINA_TIMING=1` to see which GPU and tracer it runs on and where the build time goes.

## What works

- Meshes: any polygons (triangulated), vertex or face-varying normals and texture coordinates, smooth normals
  when there are none, left-handed orientation, geometry subsets with their own material, skinned meshes
  (points that a computation produces). The coordinate set is the one the material's reader names (`st`, `st0`...).
- UsdPreviewSurface: diffuseColor, emissiveColor, roughness, metallic, opacity and normal as values or as
  UsdUVTexture files (channel, scale, bias, sourceColorSpace; 8-bit, 16-bit and float files), opacityThreshold,
  ior, clearcoat. Meshes without a material use `displayColor`, or 0.8 grey as in hdCycles.
  A texture with no `sourceColorSpace` on roughness, metallic or opacity is decoded as sRGB when its file is
  8-bit RGB, as UsdUVTexture's `auto` says. A normal map is always read as raw 2 x - 1, whatever its scale, bias
  and colour space say. That departs from UsdUVTexture for assets that leave them out (the default is scale 1,
  bias 0): hdCycles follows the text there and tilts every normal.
- The camera's near clipping plane: nothing nearer is seen, so a camera can stand behind a wall.
  Aperture offsets (lens shift).
- Rect, sphere, disk and cylinder lights (size, intensity, exposure, normalize, colour temperature, any
  transform). As in hdCycles the camera does not see them, mirrors do, they cast no shadow, and rect and disk
  lights shine from their front only. Within 1 to 3 % of hdCycles' brightness for each type.
  With 2 to 32 of them each point shares its light samples by power and distance, half of them evenly.
  A sphere light's radius follows its transform's scale and it shines outwards only. The hdCycles build this
  was measured against keeps the radius whatever the scale, so a light scaled by 0.15 is 45 times brighter
  there, and lights what is inside the sphere. `retina:hdCyclesCompat` switches to that reading. It is pinned
  to that build: the Cycles sources on its main branch scale the radius as hdRetina does and shape a cone
  only below 90 degrees.
  That build also changes a sphere light that has a shaping cone authored. Seen from outside its radius, a
  cone of 180 degrees leaves most of the scene with no light at all and a cone of 45 degrees lights a patch;
  from inside the radius a cone of 180 degrees changes little (about 0.86 of the light without it). hdRetina
  draws no cones, with or without the setting, so such lights do not match.
- One distant light (the engine's sun; intensity, exposure, angle and normalize; with several, the brightest) and dome lights as a sky of
  one colour or with a latitude-longitude picture (resampled to at most 2048 x 1024; not importance sampled,
  so a picture with a small bright sun is noisy). With no lights the engine's
  gradient sky lights the stage.
- Perspective cameras, including roll.
- AOVs: `color` (linear float), `depth`, `primId`, `elementId` (the face) and `instanceId`. `normal` is written
  but has no test yet. The picture refines until `retina:passes`
  passes are traced. They are traced in growing batches (1, 1, 2, 4, 8...) because reading the picture back
  from the GPU costs more than tracing a pass: 64 passes are read back 7 times. The last batch is half of
  the whole render, so an interactive host waits that long for its final picture.
- Z-up stages and stages not in metres, through the render settings below.

## Render settings

| Setting | Default | |
|---|---|---|
| `retina:samplesPerPass` | 4 | Paths per pixel in each pass |
| `retina:passes` | 16 | Passes until the picture counts as converged |
| `retina:bounces` | 6 | |
| `retina:upAxis` | `Y` | Set to `Z` for Z-up stages: Hydra does not tell a delegate |
| `retina:metersPerUnit` | 1.0 | The stage's value; the engine works in metres |
| `retina:domePole` | `Y` | Axis of a dome light's poles in its own space. UsdLux says Y; `Z` matches hdCycles, Blender and Omniverse |
| `retina:hdCyclesCompat` | off | Read two things as the hdCycles build this was measured against does: a sphere light keeps its radius whatever its scale and lights what is inside it; a normal map goes through its colour space, scale and bias as written (hdRetina otherwise always reads raw 2 x - 1). Not covered: shaping cones, and a constant `normal` input other than (0, 0, 1), which that hdCycles applies in a tangent frame of its own |
| `retina:tracer` | `auto` | `compute` (ray queries in a compute shader), `rays` (ray tracing pipeline), `ser` (the pipeline with shader execution reordering), or `auto` for the best the GPU offers |
| `retina:maxTextureSize` | 2048 | Larger pictures are halved until they fit (the engine's own limit is 4096) |

`HDRETINA_SHADER_DIR` overrides where the compiled shaders are read from.

## Not there yet

- Any scene change rebuilds the whole engine scene, and the engine cannot release GPU memory yet, so an
  interactive session leaks. Only the camera changes cheaply.
- Instancers, curves, points, volumes, subdivision surfaces.
- Alpha. Depth and ids treat cut-out materials as solid.
- More than one distant light or one dome light picture. Shaping (cone, focus, IES) of a light: it warns and
  shines evenly. Lights of no size (`treatAsPoint`, radius 0). The `diffuse` and `specular` multipliers.
- Textures on clearcoat, occlusion or specularColor. A texture on ior is folded into the metal and base colour
  pictures as a share of white mirror (the engine has one ior for a material): exact at the material's own ior and
  at 0, approximate between. The specular workflow; UsdTransform2d and wrap modes
  other than repeat; MaterialX.
- Depth of field, orthographic cameras, motion blur.
- The denoiser (it needs OIDN with CUDA; the delegate keeps it off).
- Light levels and materials were compared with Cycles (hdCycles, stock UsdLux units) on a chart of spheres and
  a handful of assets: most agree within a few percent. Known differences: very rough metals come out 10 to 20 %
  brighter here, and Cycles' Omniverse light mode has no equivalent.
- The `normal` AOV is in the engine's space (after the up-axis turn), not the stage's or the camera's.
