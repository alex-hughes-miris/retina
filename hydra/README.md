# Render USD stages with hdRetina

hdRetina is an experimental C++ plugin for Hydra. A host such as `usdrecord` loads the plugin, which
sends the stage to Retina through [the C API](../src/motor/c_api.blood). The plugin is optional. Building
Retina on its own does not require OpenUSD.

## Build

Use the Blood version in the [main README](../README.md), a C compiler, `glslang`, a C++17 compiler,
CMake 3.20 or newer and OpenUSD with imaging and EXR support. The build below uses OpenUSD 26.03.
Start at the repository root. Set `USD` to your OpenUSD installation and `WHERE` to an empty install
directory. Build the library, header and shaders together from the same revision.

### Linux

```sh
./c_api/build.sh
cmake -S hydra -B build -DCMAKE_BUILD_TYPE=Release -Dpxr_DIR="$USD" -DCMAKE_PREFIX_PATH="$USD"
cmake --build build -j
cmake --install build --prefix "$WHERE"
export PXR_PLUGINPATH_NAME="$WHERE/plugin/usd"
```

If the compiler cannot find system headers such as `stdlib.h`, add `-DCMAKE_NO_SYSTEM_FROM_IMPORTED=ON`
to the configuration command. Match the compiler, C++ standard library and Python environment of
your OpenUSD build. For example, use GCC with a GCC build of OpenUSD on Linux. Mixing it with
Clang can lead to undefined references involving `TfHashMap` when linking `render_usd`.

### Windows

Use a Visual Studio developer prompt with the tools where [`entorno.ps1`](../entorno.ps1) expects them
(`.tools\blood`, `.tools\llvm` and `glslang.exe` in `.tools\vksdk\Bin`).

```bat
powershell -File c_api\build.ps1
cmake -S hydra -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -Dpxr_DIR="%USD%" -DCMAKE_PREFIX_PATH="%USD%"
cmake --build build
cmake --install build --prefix "%WHERE%"
set "PXR_PLUGINPATH_NAME=%WHERE%\plugin\usd"
set "PATH=%USD%\bin;%USD%\lib;%PATH%"
```

## Check the delegate

The `render_usd` test program uses Vulkan without opening a window. It takes a stage, a PPM output
path and optionally a width, height and camera path. It reads the stage units and up axis. It uses
the first camera by default and frames the stage if it has none.

```sh
"$WHERE/bin/render_usd" hydra/test/assets/cubes.usda cubes.ppm 480 270
"$WHERE/bin/render_usd" hydra/test/assets/lamps.usda lamps.ppm 480 360 /World/cam
python3 hydra/test/check.py "$WHERE/bin/render_usd" --tracer compute
```

On Windows use `python hydra\test\check.py "%WHERE%\bin\render_usd.exe" --tracer compute`.
The script uses the Python 3 standard library. Repeat with `--tracer rays` or `--tracer ser` on
devices that support them. Set `HDRETINA_TIMING=1` to see the device, tracer and timings.

The script runs the seven [example stages](test/assets) and generates eight more in a temporary
directory. They cover portrait framing, an overhead camera, reflected lights, emissive panels and
texture filtering with even and odd dimensions. The checks include sRGB samples, identifiers,
depth, normals and linear brightness. Two materials reuse the same EXR with slightly different
settings to catch accidental sharing of the final image.
It also reuses a single render pass while changing outputs, visibility, collections, UVs and settings.
The error cases check that a rejected request clears the old picture and a valid one recovers.
These tests run separately from the repository's Linux checks.

For a host with a display and OpenGL, try the same camera in `usdrecord`.

```sh
usdrecord --renderer Retina --camera /World/Camera --disableCameraLight --imageWidth 480 \
  --colorCorrectionMode sRGB hydra/test/assets/cubes.usda cubes.png
```

A Vulkan device with ray queries is required. The delegate declines a host's `--disableGpu` request
because it cannot guarantee CPU-only execution. For a machine without a display use `render_usd`.
The contributor also ran the original seven stages on Mesa's lavapipe CPU driver.

On Linux with OpenUSD 26.03, PySide6 and Xvfb we saw an HgiGL `invalid framebuffer` message when
closing `usdview`, with both Storm and Retina. If you see it, import PyOpenGL before starting the
viewer in the same Python process. This let both renderers release the window cleanly in our test.

```sh
python3 -c 'from OpenGL import GL
from OpenGL.GL.EXT.framebuffer_sRGB import GL_FRAMEBUFFER_SRGB_EXT
from pxr import Usdviewq
Usdviewq.Launcher().Run()' --renderer Retina --camera /World/Camera hydra/test/assets/cubes.usda
```

## What works

- The delegate triangulates polygons, handles left-handed winding, and reads vertex or face-varying
  normals and UVs. It generates smooth normals when they are missing and reads computed points from
  skinned meshes. Subsets can have their own materials but share one UV set per mesh (such as `st`
  or `st0`). A mesh without a material uses the first `displayColor` or a grey fallback.
- UsdPreviewSurface supports diffuseColor, emissiveColor, roughness, metallic and opacity as values
  or UsdUVTexture files, plus opacityThreshold, ior, clearcoat and normal maps.
  Set `sourceColorSpace` to `raw` or `sRGB` for explicit control. In `auto` the delegate treats 8-bit
  RGB and RGBA as sRGB and other inputs as linear. It does not interpret embedded colour profiles.
  Alpha stays linear. Normal maps always use raw 2 x − 1 and ignore scale and bias.
  The delegate keeps high-precision inputs in floating point through filtering, scale and bias.
  It filters in linear light, accounting for the full area of odd-sized images. The final engine
  textures are RGBA8 with a separate gain for bright emission. Very faint details can quantize to
  zero when a channel also contains an intense highlight.
- Rect, disk and sphere lights use Retina lamps. Mirrors see them and the camera does not.
  These lamps cast no shadow. Rect and disk lamps emit from the front only. A sphere's radius
  follows its scale. A shaping cone below 90 degrees makes the sphere a spotlight.
  A cylinder light is a glowing tube hidden from the camera. It casts shadows from other lights.
- Distant lights support intensity, exposure, angle and normalization. Only the brightest is visible
  in the sky. A dome can be a single colour or a latitude-longitude image up to 2048 × 1024.
  A stage without lights gets the engine's gradient sky.
- Perspective cameras support roll, aperture offsets and near clipping. Light, shadows and reflections
  still use the whole stage. If you omit `clippingRange`, USD defaults to a near plane of one stage unit.
  Geometry beyond the far plane remains visible with depth clamped to 1.
- The outputs are `color` (linear), `depth`, `primId`, `elementId` (the face), `instanceId` and `normal`
  (the geometric normal of the first triangle in stage space). Use a common resolution and the
  delegate's default formats. The delegate reads back batches of 1, 1, 2, 4, 8… passes to limit
  transfers from the GPU. A 64-pass render updates the image seven times. The final update takes
  32 passes.
- In hosts other than `render_usd`, check `retina:upAxis` and `retina:metersPerUnit` against your stage.

## Render settings

| Setting | Default | Effect |
|---|---|---|
| `retina:samplesPerPass` | 4 | Paths per pixel in each pass |
| `retina:passes` | 16 | Passes until the picture counts as converged |
| `retina:bounces` | 6 | Maximum path bounces, from 0 to 1024 |
| `retina:upAxis` | `Y` | Set to `Z` for Z-up stages |
| `retina:metersPerUnit` | 1.0 | Metres per stage unit |
| `retina:domePole` | `Y` | Axis of a dome light's poles in its own space. `Z` matches hdCycles and Blender |
| `retina:tracer` | `auto` | `compute` (ray queries in a compute shader), `rays` (ray tracing pipeline), `ser` (the pipeline with shader execution reordering), or `auto` for the best the GPU offers |
| `retina:exact` | off | Disable tracer shortcuts for comparisons |
| `retina:maxTextureSize` | 2048 | The delegate halves larger images until they fit. This setting ranges from 16 to 4096 |

`HDRETINA_SHADER_DIR` overrides where the compiled shaders are read from.

## MaterialX (experimental)

Built against an OpenUSD that has MaterialX, the delegate can run MaterialX surface networks. It is off unless asked for:

| Variable | Effect |
|---|---|
| `HDRETINA_MATERIALX=1` | Ask Hydra for the `mtlx` network of each material. A material that has both a UsdPreviewSurface and a MaterialX network then uses the MaterialX one |
| `HDRETINA_GLSLANG` | The glslang that compiles the engine's tracers around the generated code. Defaults to `glslang` on `PATH`; `spirv-opt` is used too when it is there |
| `HDRETINA_SHADER_SOURCES` | The engine's shader sources. Defaults to the copy installed with the plugin |
| `HDRETINA_MATERIALX_CACHE` | Where the shaders made for a scene's networks are kept, one folder per distinct generated code. Defaults to a folder in the temporary directory |
| `HDRETINA_MATERIALX_DUMP` | A folder to write each material's MaterialX document to |
| `HDRETINA_MATERIALX_LOBES=0` | Run each surface for every light as MaterialX wrote it, not cut at its light loop. Slower; the response is the same, and it is there to compare the two |
| `HDRETINA_MATERIALX_FOLD=0` | Keep every input of a surface a number read from the material. By default an input that is zero in every material of the scene is a constant in the code, so the lobes it turns off (sheen, coat, subsurface, thin film) cost nothing; the first use of such an input compiles the shaders again |
| `HDRETINA_MATERIALX_HINTS=0` | Do not tell the engine what a MaterialX surface is like. The engine picks the directions of its bounces with its own layers; by default they get the colour, metal, roughness, index of refraction and coat the network has at each hit. Without, the picture converges to the same thing with about six times the noise at equal passes |

The first render of a new set of networks compiles the engine's tracer with their code, which takes from
tens of seconds to minutes; after that the set is read from the cache. `materialx/stage/mtlx.usda` is a
stage to try it on, and `materialx/README.md` says how the generated code is checked and what is missing.

## Limitations

- A scene edit rebuilds the engine scene. Camera-only edits reuse it.
- Instancers, curves, points, volumes and subdivision surfaces are unsupported.
- Backgrounds are opaque. Depth, identifiers and first-hit normals treat cut-out materials as solid.
- Only one dome texture is used. Light focus, IES profiles, shaping cones on rect, disk or cylinder
  lights, zero-radius point lights and separate `diffuse` and `specular` multipliers are unsupported.
- Constant normal inputs, textures on clearcoat, occlusion or specularColor, the specular workflow,
  UsdTransform2d and non-repeating wrap modes are unsupported. A textured index of
  refraction is approximated by adjusting metallic and base colour.
- The delegate requires square pixels. Orthographic cameras fall back to perspective. Depth of
  field and motion blur are unsupported.
- The delegate leaves denoising and the light cache off.
- A mesh with per-face materials can glow but the engine skips it when sampling emitters directly.
  Use a separate mesh for an area emitter.
- The contributor observed differences from hdCycles for very rough metals. Cycles' Omniverse light
  mode has no equivalent here.
