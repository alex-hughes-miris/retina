# MaterialX in Retina (work in progress)

MaterialX graphs run inside Retina's tracer as MaterialX's own generated GLSL, rehosted:

1. `gen_retina.py` runs MaterialX's Vulkan GLSL generator on each material and writes `mtlx_gen.glsl`:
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
MaterialX==1.39.3` and its source tree in `MATERIALX_ROOT`.

State, against MaterialX's own test suite (resources/Materials/TestSuite):

- Patterns: 468 of the 578 pattern outputs match MaterialX's renderer within 0.005, 44 are close, 54 differ, 10 are
  not generated (vertex colours, a second or three-number UV set, the frame number, displacement, a boolean
  geometric property) and 2 need an `.hdr` reader in the harness. Most of what differs is images, where the two
  renderers filter differently: an independent calculation (`expect_image.py`, `expect_address.py`) puts Retina
  nearer to the exact answer than the reference is. The rest is screen-space derivatives (blur, heighttonormal),
  which a path tracer has to get another way. Baked constants and per-material inputs give the same result on
  every one of them.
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

Image address modes (constant, clamp, periodic, mirror) are applied in the lookup, world-space nodes get the
instance's transform, and the view direction a pattern asks for is that of the ray that arrived. A two-number
geometric property named in `MX_UV` (default `st`) is Retina's texture coordinates.

## From a USD stage

hdRetina, built against an OpenUSD that has MaterialX and run with `HDRETINA_MATERIALX=1`, takes each material's
MaterialX network from Hydra (hdMtlx makes the document), and before it opens the engine has the shaders of the
scene's networks made by the command in `HDRETINA_MATERIALX_BUILDER`. `build_set.py` is that command: it runs
`gen_retina.py`, compiles the tracers with glslang, and keeps the result by the hash of the generated code, so a
scene whose networks differ from an earlier one's only in their numbers reuses its shaders and its compiled
pipelines. `stage/mtlx.usda` has a network written in USD with an image, a material from a `.mtlx` file, and a
material with both kinds of network. Measured on it (three networks, RTX 4070): 16 s to generate and compile,
36 s for the driver to build the pipelines, then under a second from the caches.

The generator is still this Python script, so the builder needs Python with MaterialX; moving it into the
delegate, on the MaterialX libraries OpenUSD already links, is the step after.

Not yet: refraction and subsurface (MaterialX's GLSL only approximates them; they have to go to Retina's
own glass and subsurface), emission as a light source, opacity, vertex colours, second UV set, screen-space
derivatives, displacement, the layers Retina samples with following the network (they are a plain surface now,
which is correct and noisier than it need be), and the generator inside the delegate.
