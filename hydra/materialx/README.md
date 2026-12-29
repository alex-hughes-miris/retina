# MaterialX in Retina (work in progress)

MaterialX graphs run inside Retina's tracer as MaterialX's own generated GLSL, rehosted:

1. `gen_retina.py` runs MaterialX's Vulkan GLSL generator on each material and writes `mtlx_gen.glsl`:
   uniforms become constants, geometry inputs read the hit record, image samplers read Retina's images.
2. The tracer is compiled with `-DMTLX -I<folder of mtlx_gen.glsl>` into its own shader folder,
   which is the one passed to `retina_open`. Without `-DMTLX` the shaders are byte-identical to before.
3. A material names its program in `RETINA_MATERIAL_PROGRAM` (from 1; 0 is none).

Checking is against MaterialX itself: `ref_quad.py` draws the same quad as `mx_host.c` with MaterialX's
GLSL renderer, `cmp_slice.py` compares the two numerically. `expect_image.py` is an independent
calculation for the image node. Needs MaterialX 1.39.3 (the version OpenUSD 26.03 pins): `pip install
MaterialX==1.39.3` and its source tree in `MATERIALX_ROOT`.

State: pattern outputs (440 of the 673 outputs of MaterialX's own test suite match its renderer within
0.005; 642 generate) and surface shaders, where the generated shader's response replaces Retina's own at
every place the tracer asks for one and Retina's layers only choose the next direction. A diffuse BSDF
matches Retina's matte to five digits. No surface test is compared with a lit reference yet.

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

Not yet: refraction and subsurface (MaterialX's GLSL only approximates them; they have to go to Retina's
own glass and subsurface), emission as a light source, opacity, vertex colours, second UV set, more than
one image per material, screen-space derivatives, per-material parameters without recompiling, the Hydra
side.
