# Third-party notices

## Cycles in Blender 5.3.1

Retina uses its own GLSL implementations of the following parts of Cycles. The notices below apply to those parts. Keep this file and both license texts with the source, and with any binary distribution that includes them.

### Apache License 2.0

Copyright 2011–2022 Blender Foundation.

- [Bump shadowing](https://github.com/blender/blender/blob/v5.3.1/intern/cycles/kernel/closure/bsdf.h#L86-L140). Retina adapts the hemisphere check and the diffuse GGX shadow term to its local shading frame, in `sombra_relieve` and `evalua_capas` in [reflejo.glsl](shaders/reflejo.glsl).
- [Tangent normal strength](https://github.com/blender/blender/blob/v5.3.1/intern/cycles/kernel/svm/tex_coord.h#L278-L287). Retina applies the normal strength rule in [texturas.glsl](shaders/materiales/texturas.glsl), using the current triangle and its UVs for the tangent frame.
- [Color of the light inside a material](https://github.com/blender/blender/blob/v5.3.1/intern/cycles/kernel/integrator/subsurface_random_walk.h#L76-L131). Retina adapts the step from surface color to scattering color and its lower limit, in `paseo` in [piel_luz.glsl](shaders/piel_luz.glsl). The formula comes from [A Hitchhiker's Guide to Multiple Scattering](https://eugenedeon.com/hitchhikers) by Eugene d'Eon, v0.3.2, equation 53.7.
- [Normal where that light comes out](https://github.com/blender/blender/blob/v5.3.1/intern/cycles/kernel/integrator/subsurface.h#L205-L209). `salida_paseo` in the same file follows the rule of looking at that point from outside.
- [Reflection coordinates](https://github.com/blender/blender/blob/v5.3.1/intern/cycles/kernel/svm/tex_coord.h#L68-L76). `direccion_emision` in [patrones.glsl](shaders/materiales/patrones.glsl) adapts the axes and the view direction to look up an image of the whole sky.
- [Light falloff](https://github.com/blender/blender/blob/v5.3.1/intern/cycles/kernel/svm/light_path.h#L104-L138). `caida_lampara` in [lamparas_blender.glsl](shaders/lamparas_blender.glsl) adapts the quadratic, linear and constant falloff and their smoothing to the distance of the light sample.

The [Apache License 2.0](LICENSES/Apache-2.0.txt) applies to these upstream portions.

### BSD 3-Clause License

Copyright 2009–2010 Sony Pictures Imageworks Inc., et al. All Rights Reserved.

Copyright 2011–2022 Blender Foundation.

The [specular correction](https://github.com/blender/blender/blob/v5.3.1/intern/cycles/kernel/closure/bsdf_util.h#L292-L376) comes from a Cycles header that credits Open Shading Language. Retina adapts the quadratic solution to GLSL in `normal_espejo` in [reflejo.glsl](shaders/reflejo.glsl), with a reduced discriminant, explicit degenerate cases and a separate frame for glossy sampling.

The color that light picks up when it bounces several times inside a rough metal follows `microfacet_ggx_preserve_energy`, from [bsdf_microfacet.h](https://github.com/blender/blender/blob/v5.3.1/intern/cycles/kernel/closure/bsdf_microfacet.h), which is also adapted from Open Shading Language. Retina writes the formula in `capas` in [reflejo.glsl](shaders/reflejo.glsl).

The [BSD 3-Clause License](LICENSES/BSD-3-Clause.txt) applies to these upstream portions.

## MaterialX 1.39.3

Copyright Contributors to the MaterialX Project.

The MaterialX render delegate, hdRetina, generates shader code with the MaterialX libraries of the OpenUSD it is built against. For four BSDFs it writes its own form of MaterialX's GLSL, so that lobes of one surface share the microfacet term and the albedo of their roughness: `LEAN_LOBES` in [mtlxGenerator.cpp](hydra/hdRetina/mtlxGenerator.cpp) follows the reflection case of [mx_generalized_schlick_bsdf](https://github.com/AcademySoftwareFoundation/MaterialX/blob/v1.39.3/libraries/pbrlib/genglsl/mx_generalized_schlick_bsdf.glsl), [mx_dielectric_bsdf](https://github.com/AcademySoftwareFoundation/MaterialX/blob/v1.39.3/libraries/pbrlib/genglsl/mx_dielectric_bsdf.glsl), [mx_conductor_bsdf](https://github.com/AcademySoftwareFoundation/MaterialX/blob/v1.39.3/libraries/pbrlib/genglsl/mx_conductor_bsdf.glsl) and [mx_oren_nayar_diffuse_bsdf](https://github.com/AcademySoftwareFoundation/MaterialX/blob/v1.39.3/libraries/pbrlib/genglsl/mx_oren_nayar_diffuse_bsdf.glsl).

The [Apache License 2.0](LICENSES/Apache-2.0.txt) applies to these upstream portions.
