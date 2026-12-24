<p align="center"><img src="docs/feria.webp" width="100%" alt="Ten seconds of the Fair benchmark: a candle with eyes, a glass marble, a fur ball, a scaly caterpillar, smoke and a string of lights"></p>

<h1 align="center">Retina</h1>

<p align="center"><b>The organ that turns light into images.</b><br>
A GPU path tracer for animated films, written in <a href="https://github.com/anomalyco/blood">Blood</a>. The first one, as far as we know.</p>

---

Retina follows light ray by ray, like the renderers used for film, and does it on the graphics card with hardware ray tracing. The engine, the scenes and the animation are Blood. It talks to Vulkan directly, with no graphics library in between.

Every frame above comes from one file: [`src/cortos/feria.blood`](src/cortos/feria.blood). No Blender, no imported models, no texture files.

| | |
|---|---|
| ![Fur](docs/fur.jpg) | ![Glass](docs/glass.jpg) |
| ![Candle](docs/candle.jpg) | ![Everything](docs/fair.jpg) |

## What it does

- **Materials**: glass, metal, coated paint, cloth, skin and wax that let light through, procedural scales.
- **Fur and hair**, smoke and fog, flames, thousands of small lights. Strands [thinner than a pixel](#fine-fur) keep most of their detail.
- **Real motion blur and depth of field**, traced, not faked afterwards.
- **Steady video**: each frame is merged with its neighbours to calm the flicker denoising leaves behind.
- **glTF (GLB)** import with textures, skinning and shape keys.

## Fine fur

Strands thinner than a pixel came out smeared, however many samples they got: the denoiser took them for noise. With `detalle: 2` Retina traces and cleans at twice the size, keeps the width and energy of each strand, and follows the fur as one object from frame to frame.

<p align="center"><img src="docs/fine_fur.jpg" width="100%" alt="The same crop of fur three times: before, with strands smeared; after, in the same time, with most strands visible; and the reference with 2,048 rays per pixel, still sharper"></p>

Fur shot of the Fair, 960 pixels wide, four frames against a reference with 2,048 rays per pixel, RTX 5070:

| Fur only | Before | Twice the rays | `detalle: 2` |
|---|---|---|---|
| Rays per pixel | 32 | 64 | 32 |
| Time per frame | 353 ms | 661 ms | 359 ms |
| Fine detail kept | 44 % | 48 % | **68 %** |
| Error (RMS, of 255) | 6.2 | 5.5 | 5.7 |
| Flicker | 5.9 | 5.3 | 5.3 |
| GPU memory | 259 MB | 259 MB | 595 MB |

The limits: it more than doubles the memory, and it only pays off when strands are thinner than a pixel. In the same shot at 1920 it takes 27 % longer and gains almost nothing, so it is off by default. The reference also uses `detalle: 2`. To repeat it:

```powershell
$env:FERIA_DETALLE=2; ./salida/cortos.feria.exe 92-99 960 8 1 salida/fur 3 8
```

## Built for agents

Most renderers were designed for a person looking at a window. Retina was designed for an agent in a loop: change something, get an answer it can read, go again.

<p align="center"><img src="docs/agent.webp" width="100%" alt="An agent turns a caterpillar into glass and a spinning top into brass; only those objects are traced again"></p>

```sh
./shaders.ps1; ./c.ps1 cortos.feria.main          # once, see "Run it"
node herramientas/retina.mjs open feria
node herramientas/retina.mjs set object.caterpillar.material=marble_glass
node herramientas/retina.mjs render frame=128 object=caterpillar out=a.png
```

- **The scene stays on the GPU.** It loads once. After that each try costs only the pixels it changes.
- **Re-render one object.** The rest of the frame is kept, and the answer says so when something outside may be out of date.
- **Answers are data.** One line of JSON: how much the picture changed, where, and how long it took. An agent knows whether its edit did anything before opening the image.
- **Flicker is a number.** A model that looks at stills cannot see a video shimmer. `strip` measures it, points to the worst regions and compares with the last try.
- **Mistakes are cheap.** A wrong field changes nothing and the error lists the valid ones. `undo` goes back.
- **Films are code.** Models, materials, animation and cuts live in one Blood file, with no binary project. Agents can write it, people can review the diff, and it recompiles in about two seconds.
- **Several agents, one GPU.** Jobs take turns, so nobody spoils anybody's timings.
- **MCP server included**, with the rendered picture inside the answer. No dependencies.

Point your agent at [AGENTS.md](AGENTS.md) and ask for a film.

## Against Cycles

This section used to open with a speed table. We took it down: each engine had been measured against its own reference image, on simplified materials, so it said nothing about whether both reach the same picture. Speed only counts once they do.

The comparison that should be here is on its way: the same `.blend` in both, and both measured against one Cycles render with 4,096 samples. Until it exists, **do not read Retina as a faster Cycles**. The old measurements, with their method and limits, stay in [`benchmark/RESULTADOS.md`](benchmark/RESULTADOS.md) (in Spanish).

The [Fair benchmark](benchmark/feria.py) measures time, error, flicker, memory and size for seven hard cases, so nobody has to trust a claim about an improvement:

```sh
python benchmark/feria.py corre before
python benchmark/feria.py compara before after
```

## Run it

You need Blood 0.0.22, Clang 16 or newer, the Vulkan SDK, [Open Image Denoise](https://www.openimagedenoise.org/) 2.5 and a GPU with ray tracing (`VK_KHR_ray_query`). It has only been tested on NVIDIA: an RTX 5070 on Windows and a Tesla T4 on Linux.

On Windows, put the tools in `.tools/blood`, `.tools/llvm`, `.tools/vksdk` and `.tools/oidn` (see [`entorno.ps1`](entorno.ps1)), then:

```powershell
./shaders.ps1                                             # GPU programs
./c.ps1 cortos.vela.main                                  # the candle short
./salida/cortos.vela.exe 0 371 1 1920 16 2 salida/candle  # first, last, step, width, instants, samples, folder
./video.ps1 salida/candle salida/candle.mp4
```

On Linux, [`herramientas/colab/prepara.sh`](herramientas/colab/prepara.sh) installs what is needed on a clean Ubuntu machine.

## State

This is days old, on top of a language that is itself pre-alpha. It makes finished shots, and it will break. **It cannot replace Cycles today.** What is missing, in the order we are working on it:

- **Materials**: only part of Blender's Principled BSDF is covered. Node graphs have to be baked to textures or rewritten.
- **Scenes**: they are written in code or brought in as GLB from code. A program that renders any GLB and a Blender add-on are being built.
- **Motion blur** is a set of discrete steps inside the shutter, not continuous.
- **Shortcuts**: the chameleon's scales skip their fine relief on bounced light. Anything like that will become optional and off by default.
- **Hardware**: only NVIDIA has been tried, and there is no user interface.

The rule from here on: quality and compatibility first, speed after.

The code and its comments are in Spanish. Issues and pull requests are welcome in English or Spanish.

## Contributing

Good places to start: a material that does not match Cycles, other GPUs, better light sampling, a scene of your own. See [CONTRIBUTING.md](CONTRIBUTING.md).

## What is not Blood

GPU programs are GLSL, because Blood does not generate GPU code. Noise removal is Intel's Open Image Denoise. Linux needs one small C file to load system libraries. Benchmark and export scripts are Python, JavaScript and shell.

[MIT](LICENSE)
