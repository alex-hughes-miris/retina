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

State: pattern outputs only (constant, image, noise checked numerically; 538 of the 673 pattern outputs of
MaterialX's own test suite generate and compile). Not yet: surface shaders and BSDFs, tangents, vertex
colours, second UV set, more than one image per material, screen-space derivatives, the Hydra side.
