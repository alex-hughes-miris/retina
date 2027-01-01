# MaterialX in Retina (work in progress)

MaterialX graphs run inside Retina's tracer as MaterialX's own generated GLSL, rehosted:

1. `gen_retina` (`gen_retina.cpp`, built with the delegate from `hdRetina/mtlxGenerator.cpp`) runs MaterialX's
   Vulkan GLSL generator on each material and writes `mtlx_gen.glsl`:
   uniforms read the material's own numbers, geometry inputs read the hit record, image samplers read
   Retina's images. `programs.json` lists each program's inputs and images, and `inputs_<program>.f32` holds
   the numbers the document gives them. (`MX_BAKE=1` writes them into the code as constants instead: about
   a sixth faster to draw, and a new shader for every change of a value.)
2. The tracer is compiled with `-DMTLX -I<folder of mtlx_gen.glsl>` into its own shader folder,
   which is the one passed to `retina_open`. Without `-DMTLX` the shaders are byte-identical to before.
3. A material names its program in `RETINA_MATERIAL_PROGRAM` (from 1; 0 is none) and gives it its numbers
   and images with `retina_set_material_inputs`. Materials whose networks differ only in those run the same code.

Checking is against MaterialX itself: `ref_quad.py` draws the same quad as `mx_host.c` with MaterialX's
GLSL renderer, `cmp_slice.py` compares the two numerically. `expect_image.py` is an independent
calculation for the image node. Needs MaterialX 1.39.3 (the version OpenUSD 26.03 pins): `pip install
MaterialX==1.39.3` for the reference renderer, and its source tree in `MATERIALX_ROOT`.

State, against MaterialX's own test suite (resources/Materials/TestSuite):

- Patterns: 475 of the 576 pattern outputs match MaterialX's renderer within 0.005, 44 are close, 45 differ, 10 are
  not generated (vertex colours, a second or three-number UV set, the frame number, displacement, a boolean
  geometric property) and 2 need an `.hdr` reader in the harness. Most of what differs is images, where the two
  renderers filter differently: an independent calculation (`expect_image.py`, `expect_address.py`) puts Retina
  nearer to the exact answer than the reference is. Cell noise and checkerboards differ because the reference
  takes 4 samples a pixel across their edges (with 16 the difference falls to a third). The rest is screen-space
  derivatives (blur, heighttonormal), which a path tracer has to get another way. Baked constants and
  per-material inputs give the same result on every one of them, and inputs changed after the engine is open
  give the picture of a run that had them from the start (`after_open.py`).
- Values with a distance or angle unit are converted to the scene's (`MX_DISTANCE_UNIT`, metres by default).
  A named geometric property that is a pair of numbers reads the texture coordinates when its name is one of
  `MX_UV`; any other gives the default of its node, as the specification says for a property the geometry lacks.
- Surfaces: the generated shader's response replaces Retina's own at every place the tracer asks for one, and
  Retina's layers only choose the next direction. Lit by one distant light and nothing else (`MX_LIT` in
  `mx_host.c`, `REF_LIGHT` in `ref_quad.py`), 70 of the 95 surface outputs match MaterialX's renderer for two
  light directions, 21 are close (images again, and highlights a pixel wide), 3 differ (two need derivatives, one
  passes a zero-length normal), 1 lacks its image. A diffuse BSDF also matches Retina's matte to five digits in a
  full scene.
- Where the specification and MaterialX's renderer disagree the specification wins, and the answer is written
  down in `spec_expect.json` (round is floor(in + 0.5); an image that cannot be read gives the node's default,
  and so does a geometric property the geometry does not have).
- A difference is absolute up to a value of 1 and relative above it, so a highlight of brightness 100 is not held
  to five decimal places.

How surface programs are compiled matters, because the graphics driver compiles a copy of the response
code at each place the tracer evaluates a material (compute tracer, RTX 4070, first load; later loads
come from the pipeline cache in about a second):

- one standard_surface material, whole program per material: 57 s; four: 279 s (linear).
- the blocks that gather environment light and refraction removed (Retina traces those rays itself, and
  they only added zero): images identical bit for bit, load time less than half.
- programs split at their surface node, so each fills that node's arguments once per hit and the node's
  code is shared: four materials 38 s, seven (five of them standard_surface) 42 s.
- a callable shader per program in the ray pipeline loads fast but renders about thirteen times slower,
  and telling the driver not to inline makes the build far slower. Neither is used.

What a surface costs to render, on a scene of five surfaces that each have a native and a MaterialX network
(2048 passes at 1280x720, RTX 4070, compute tracer / ray pipeline). The MaterialX networks are UsdPreviewSurface,
standard_surface or OpenPBR nodes with the same few inputs set:

| | UsdPreviewSurface | standard_surface | OpenPBR |
|---|---|---|---|
| native materials, stock shaders | 7.7 s / 6.3 s | | |
| MaterialX as hdRetina runs it | 12.0 s / 11.0 s | 11.9 s / 10.6 s | 13.0 s / 10.6 s |
| the same with `HDRETINA_MATERIALX_HINTS=0` | 9.6 s / 8.7 s | 9.4 s / 8.4 s | 10.1 s / 8.5 s |
| with `HDRETINA_MATERIALX_HINTS=0` and `HDRETINA_MATERIALX_FOLD=0` | 10.3 s / 9.9 s | 15.2 s / 14.3 s | 16.4 s / 15.3 s |
| each surface whole for every light (`HDRETINA_MATERIALX_LOBES=0`) | 11.6 s / 12.3 s | 30.0 s / 26.6 s | 51.8 s / 34.8 s |

Native materials in a scene that also has MaterialX ones take 9.0 s / 7.6 s: the tracer is larger.

A surface node as MaterialX writes it runs its whole graph for every light. The generator cuts it in two: once
per hit it works out the inputs, the emission, which BSDFs count, and the few values they read, with directions
already in the frame of the hit; for each light it runs only those BSDFs. When every BSDF of the surface has the
same normal (UsdPreviewSurface) the frame is made on that normal, which becomes the engine's shading normal. A
surface with several (a coat with its own normal, as in standard_surface and OpenPBR) keeps the engine's frame,
because a light can be under one normal and over another. Generalized Schlick, dielectric, conductor and
Oren-Nayar, which the surface models are made of, have a form here that shares the microfacet term and the albedo
of the roughness between lobes; every other BSDF is MaterialX's own function. The formulas are MaterialX's. The two
forms were compared picture by picture on the 95 lit surfaces of the suite under two lights, and from seven pairs
of view and light on the example materials, OpenPBR, glTF PBR and Disney surfaces, and surfaces with tilted,
mapped and away-facing normals, anisotropy, a thin film, sheen and subsurface: of 335 pictures none differs by more than 0.00001 on average. On this GPU the time
follows how many separate reads a hit makes and how much it keeps until its lights are evaluated, far more than the
arithmetic: a material's inputs are read four words at a time for that reason.

hdRetina also makes a constant of every input that is zero in all the materials of the scene. A standard surface
has some forty inputs and most scenes leave sheen, coat, subsurface, transmission, thin film and anisotropy at
zero: those lobes, and what a hit would keep for them, then leave the code, and when only one normal is left the
frame is made on it. On the same 335 pictures three then differ, by 0.00006 at most: a surface the suite gives a
normal of no length, which is undefined, and a normal read from an image seen at a grazing angle, where the shading
is now around that normal. The price is that the code depends on which inputs are zero, so
the first material that uses one of them compiles the shaders again. `gen_retina` does it with `MX_FOLD=1`; a
program made that way must not have those inputs changed afterwards.

The program gives the response of the surface; where a path goes next is still picked by Retina's own layers (a
diffuse one, a glossy one, a coat). At each hit a surface that was cut tells them what it is like, from the BSDFs
that count there and the share each has of the result through the mixes and layers: the colour and share of what
scatters wide, the colour and share of the metal (a conductor, or a Schlick lobe with nothing under it), the
roughness and index of refraction of the gloss, and the weight and roughness of a coat (one glossy lobe on top of
the whole, or under fuzz). The engine only keeps its coat layer in a scene where a material has a coat, so such a
program has `"coat": true` in `programs.json` and hdRetina gives its material one; another host must do the same.
The response is not touched, so this changes the noise, and the albedo the engine hands to a denoiser, which is now
that of the network. Measured as the root mean square distance of 16 passes from the converged picture:

| | with | `HDRETINA_MATERIALX_HINTS=0` | native materials |
|---|---|---|---|
| the scene of the table, each of the three surface models | 0.014 to 0.015 | 0.084 to 0.097 | 0.0147 |
| standard_surface with a coat of roughness 0.05 and sheen on two of the five | 0.082 | 0.24 | 0.078 |
| glTF PBR, Disney with sheen, a metal and a thin-filmed gloss of roughness 0 | 0.019 | 0.26 | |

A pass costs about a quarter more, in both tracers. The pictures of the comparisons above, which have one light
and no bounce, are the same to the last bit either way. With bounces, 4096 passes with and without differ only by
noise where the surface can be found without (averaged over blocks of 16 and of 80 pixels the difference falls by
16 and by 80), and the engine's exact mode gives the same picture as its default mode to 0.002. The default mode
clamps rare very bright paths after the first bounce, and a surface sampled badly has more of them: the coated scene
is 4% darker than the exact mode without hints and 1.3% with (native materials: none).

MaterialX lets the width of a gloss go down to 1e-8, a mirror in all but name, which no path can find: a metal of
roughness 0 was black between fireflies. Retina's gloss stops at 1e-3 (a roughness of 0.03), and the generated code
now stops MaterialX's there too, in both forms. On such a surface the microfacet term is also written the way the
engine writes the one it samples with, so the two round alike; a more exact form left rings.

Known difference: with the floor, a surface of roughness under 0.03 seen exactly along the mirror direction of a
distant light shows a small bright highlight where MaterialX's renderer shows none, as Retina's native materials
do. That is 16 of the 335 pictures (gold, car paint, the thin film tests and one node graph of the suite), which
were close to the reference and now differ. On the same pictures the cut form and the whole surface now differ in
six, by 0.004 at most, for the rounding just described.

Image address modes (constant, clamp, periodic, mirror) are applied in the lookup, world-space nodes get the
instance's transform, and the view direction a pattern asks for is that of the ray that arrived. A two-number
geometric property named in `MX_UV` (default `st`) is Retina's texture coordinates.

## From a USD stage

hdRetina, built against an OpenUSD that has MaterialX and run with `HDRETINA_MATERIALX=1`, takes each material's
MaterialX network from Hydra (hdMtlx makes the document). Before it opens the engine it generates the code of the
scene's networks itself (`hdRetina/mtlxGenerator.cpp`, on the MaterialX libraries OpenUSD already links), compiles
the tracers around it with glslang, and keeps the result by the hash of the generated code, so a scene whose
networks differ from an earlier one's only in their numbers (and not in which inputs are zero) reuses its shaders and its
compiled pipelines. It needs
glslang on `PATH` (or `HDRETINA_GLSLANG`) and nothing else: no Python. `stage/mtlx.usda` has a network written in
USD with an image, a material from a `.mtlx` file, a material with both kinds of network, and one that reads its
coordinates from another primvar; `stage/mtlx.usda.expect` holds what `render_usd` must see. Measured on it (four
networks, RTX 4070): about 20 s the first time, a second or two from the caches, and under a second more when
only a number changed.

A graph with two or more unit conversions can come out of MaterialX with them in a different order from one run
to the next. The pictures are the same, but the code is not, so such a scene may compile again after a change of
value.

Known difference: a surface whose normal comes from an image (`brick_normal.jpg` through `normalmap`) is 0.003 to
0.012 off the reference on a diffuse surface, and far more under a sharp anisotropic highlight. The same normal
given as a constant matches, so it is the image lookup: MaterialX's renderer filters images differently.

Opacity. MaterialX's surface multiplies its colour by its opacity, for a rasterizer that blends. Here the opacity
is taken out of the surface's code into a function of its own, made of only the lines the opacity comes from, and
the engine asks it wherever a ray may cross the surface, a shadow ray included, as it asks its own materials for
their alpha. A program whose opacity inputs are not all as their node leaves them has `"opacity": true` in
`programs.json`, and its material needs an alpha mode for the engine to ask (hdRetina sets it; `MX_OPACITY` in
`mx_host.c`). `opacity.mtlx` has a constant, an image, the blend and mask modes of glTF PBR and OpenPBR's: from
seven pairs of view and light all match MaterialX's renderer but the image one, which is close or 0.003 off as
images are. UsdPreviewSurface is not among them: MaterialX defines its opacity as transmission.

Refraction. MaterialX's GLSL has no ray to send through a surface, so a BSDF that refracts gives nothing there.
Here Retina's own glass does it: a surface that was cut tells the engine how much of it refracts (the share of that
BSDF through the mixes and layers, `Sup.trans`) and in what colour, and the engine takes its glass path that often,
reflection at the interface included. The program answers for the rest of the times, so what the interface
reflects (the lobe layered over the refracting one, or that BSDF itself when it does both) is taken out of its
answer and the answer raised to match: the two together are the surface. `transmission.mtlx` has standard_surface
at a half, whole and with metal, OpenPBR, glTF PBR, UsdPreviewSurface (whose opacity MaterialX defines as
transmission) and a bare dielectric that does both: lit by one light in front of black, where MaterialX's renderer
shows the same as a refraction that finds nothing, 45 of 49 pictures match it. UsdPreviewSurface is 0.02 to 0.03
off at grazing views, because its gloss is a Schlick lobe and the glass reflects as a true dielectric. Depth and
scattering inside the glass, dispersion and thin walls are not carried over, and photon caustics do not see such a
material; neither do the engine's extra samples for glass (`cristal`) nor what steadies reflections between frames,
which look at the glass value of the material and not at the program. The engine's usual mode dims bright light
that arrives after a bounce, so what is seen through glass is 4 to 10 % darker there than in exact mode. Its own
glass material does the same (4 to 20 % in the same scene).

Subsurface. MaterialX's GLSL answers for `subsurface_bsdf` at the point that was hit, as one more diffuse lobe. Here
the light goes in and comes out elsewhere, by Retina's own random walk: a surface that was cut (with
`HDRETINA_MATERIALX_HINTS` on) gives the engine that BSDF's colour and radius, and the BSDF answers nothing itself.
How much light the walk carries is what MaterialX's layers say: the program is asked for its answer with that BSDF
at its weight and without it (`mtlx_entra`), and the difference is the share of the BSDF times what every layer
over it lets through. The light goes in spread over all directions, in exact mode too (there the engine's own
material bends it at the surface by its roughness and index, which here are only what the engine samples with):
that way the colour of the BSDF is what a flat surface reflects, which is how the specification defines it. A
program with such a BSDF says `"subsurface": true` in `programs.json`, and its material needs a subsurface value
that is not zero (`RETINA_MATERIAL_SUBSURFACE`), because the engine leaves the walk out of a scene with none; the
flag is for every program of that kind of surface, so one whose subsurface is at zero may carry it too.

`subsurface.mtlx` has standard_surface alone, under gloss, under a coat, at a half over another colour, with metal,
with refraction, and OpenPBR, with a radius small against the surface, where the walk and the flat answer of
MaterialX's renderer must agree: under one light, from seven views, 36 of the 49 pictures match and 13 are close,
and the mean colour of each is within 0.001 of the reference. (`MX_SUBSURFACE` gives the test host the bounce the
walk comes out in, and a picture of such a program that differs pixel by pixel is judged again in blocks of 8
pixels, because the walk is noisy.) In a scene, a slab of it is within 2 % of the flat answer away from its edges,
where the walk loses the light that leaves the slab; the engine's two modes agree within 1 %; the noise at 16
passes is 0.026, as with Retina's own subsurface material (0.027) and against 0.094 for the flat answer with hints
off. Rendering that scene takes 1.5 times what it takes with Retina's own material (9.5 s against 6.3 s for 512
passes, start included), the same ratio as without subsurface (4.5 s against 3.0 s).

Known differences: the anisotropy of the BSDF is not carried over. A radius under about a thousandth of a scene
unit comes out darker (at 0.0002, 1 to 6 %), because the walk starts a fixed small step under the surface. A radius
as large as the object loses light a flat answer keeps, as it should. Retina's own subsurface material in exact
mode is 9 to 16 % darker than the same values through MaterialX, because of the bent entry. With hints off, or a
surface that was not cut, the flat answer stays.

Not yet: emission as a light source, vertex colours, second UV set, screen-space derivatives and displacement.