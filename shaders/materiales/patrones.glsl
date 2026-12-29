// Dibujos calculados y reparto: `superficie` elige según el patrón del material.
float vetas(vec3 p) {
  p.x *= .18; p += .35 * vec3(fbm(p * 1.3, 3), fbm(p * 1.3 + 9., 3), fbm(p * 1.3 + 21., 3));
  float r = length(p.yz + vec2(.3, 1.7)) * 9.; float a = fract(r + .35 * fbm(p * 3., 3));
  return smoothstep(0., .75, a) * (1. - smoothstep(.8, 1., a));
}
float altura(uint pat, vec3 p) {
  if (pat == 1u) { float t = abs(fract(p.z * .8) - .5); return .35 * vetas(p) + .5 * fbm(vec3(p.x * 3., p.yz * 70.), 3) - 2.5 * smoothstep(.485, .5, t); }
  if (pat == 3u) return fbm(p * 2., 4) + .25 * ruido(p * 14.);
  if (pat == 4u) return fbm(p * 3., 3) + .15 * ruido(p * 40.);
  return fbm(p, 4);
}
#ifdef LUCES_BLENDER
// Coordenadas Reflection de Cycles (Apache-2.0, Copyright 2011-2022 Blender
// Foundation). Véase THIRD_PARTY.md. La ficha pasa de (X,Y,Z) a (X,Z,-Y).
// La imagen se lee como en Environment Texture: el centro es +X y hacia la derecha se va a -Y (de Blender).
vec2 direccion_emision(uint marcas, vec3 n, vec3 d) {
  vec3 r = (marcas & M_REFLEJO) != 0u ? reflect(d, n) : -d;
  float a = dot(r.xz, r.xz) > 0. ? atan(-r.z, r.x) : 0.;
  return vec2(.5 - a / (2. * PI), acos(clamp(r.y, -1., 1.)) / PI);
}
#endif
#ifdef MTLX
// Código que genera MaterialX para cada material de la escena: mtlx_superficie(s, g, d, programa).
#include "mtlx_gen.glsl"
#endif
Sup superficie(Golpe g, vec3 d) {
  Mat m = Mats(T_.mats).d[g.mat];
#ifdef MTLX
  g_mtlx_prog = 0u;
#endif
  Sup s; s.base = m.base; s.emision = m.emision; s.rug = m.rugosidad; s.metal = m.metal; s.trans = m.transmision; s.sss = m.sss;
  s.barniz = m.barniz; s.barniz_rug = m.barniz_rug; s.ior = m.ior; s.radio = m.sss_radio; s.n = g.ns; s.marcas = m.marcas; s.vista = m.a_la_vista; s.f0 = vec3(-1.); s.tela = CON_TELA ? m.tela : vec3(0.); s.tela_rug = m.tela_rug;
  s.hoja = 0.; if (CON_HOJA && (m.marcas & M_HOJA) != 0u) { s.hoja = m.sss; s.sss = 0.; }
  vec3 p = g.pr * m.escala;
  if (CON_PATRONES_BASE && m.patron == 1u) {            // madera
    float tabla = floor(p.z * .8), v = vetas(p + tabla * 7.3);
    float fibra = fbm(vec3(p.x * 2., p.yz * 60.), 3);
    s.base = mix(m.base, m.base2, clamp(.75 * v + .5 * (fibra - .4), 0., 1.)) * (.78 + .44 * a01(mezcla(uint(int(tabla) + 91))));
    s.rug = clamp(m.rugosidad + .25 * (fibra - .45), .05, 1.);
  } else if (CON_PATRONES_BASE && m.patron == 2u) {     // manchas
    s.base = mix(m.base, m.base2, smoothstep(.35, .65, fbm(p, 5)));
  } else if (CON_PATRONES_BASE && m.patron == 3u) {     // cera
    s.base = mix(m.base, m.base2, smoothstep(.4, .75, fbm(p * 1.5, 4)));
  } else if (CON_PATRONES_BASE && m.patron == 4u) {     // metal usado
    float f = fbm(p * 2., 5); s.base = mix(m.base, m.base2, smoothstep(.45, .7, f)); s.rug = clamp(m.rugosidad + .35 * (f - .45), .04, 1.);
  } else if (CON_PATRONES_BASE && m.patron == 5u) {     // ojo: mira hacia +Z en reposo
    vec3 e = normalize(g.pr); float a = acos(clamp(e.z, -1., 1.)), t = atan(e.y, e.x);
    float rayos = fbm(vec3(cos(t) * 5., sin(t) * 5., a * 4.), 4);
    vec3 iris = mix(m.base2 * .35, m.base2 * 1.5, clamp(rayos * 1.1 + smoothstep(.34, .55, a) * .3, 0., 1.)) * (1. - .75 * smoothstep(.52, .62, a));
    float en = 1. - smoothstep(.60, .635, a);
    s.base = mix(m.base, iris, en); s.base = mix(s.base, vec3(.004), 1. - smoothstep(.33, .36, a));
    if (a < .635) s.sss = 0.;
  } else if (CON_PATRONES_BASE && m.patron == 6u) {     // degradado a lo alto (v)
    s.base = mix(m.base, m.base2, g.uv.y);
  } else if (CON_PATRONES_BASE && m.patron == 8u) {     // cuadros
    ivec3 c = ivec3(floor(p + 1e-4)); s.base = ((c.x + c.y + c.z) & 1) == 0 ? m.base : m.base2;
  } else if (CON_FINO_LLAMA && m.patron == 9u) {        // llama: azul en la base, blanca en el centro, naranja arriba
    float v = g.uv.y, c = abs(dot(g.ns, d));
    vec3 k = mix(vec3(1., .42, .09), vec3(1., .78, .42), smoothstep(.95, .3, v)); k = mix(vec3(.12, .2, 1.) * .35, k, smoothstep(.02, .3, v));
    s.emision *= k * (.15 + 1.6 * c * c) * smoothstep(1.02, .6, v);
  }
  else if (m.patron == 10u) {      // color de los vértices
    s.base = m.base * g.col;
    if ((!CON_ALFA || (m.marcas & M_ALFA) == 0u) && g.uv.y >= 0.) s.rug = g.uv.y;
  }
  else if (m.patron == 11u || m.patron == 12u) piel(s, g, m.patron == 12u);
  else if (CON_GRANOS && m.patron == 17u) granos(s, g, m);
  else if (CON_SUELO && m.patron == 13u) suelo(s, g);
  else if (CON_SUELO && m.patron == 14u) iris(s, g, m.escala);
  else if (CON_SUELO && m.patron == 16u) ojo_mosca(s, g, d);
  if (CON_PATRONES_BASE && m.relieve > 0. && m.patron != 17u) {
    // Cuatro muestras en el mismo orden (centro, X, Y, Z). El bucle evita que el
    // compilador copie cuatro veces todas las funciones de ruido en el trazador.
    const float e = .004;
    vec4 h = vec4(0.);
    for (int i = 0; i < 4; i++) {
      vec3 delta = e * vec3(equal(ivec3(i), ivec3(1, 2, 3)));
      h = vec4(h.yzw, altura(m.patron, p + delta));
    }
    vec3 gr = (h.yzw - h.xxx) / e;
    gr = g.o2w * gr * m.relieve;
    s.n = normalize(s.n - (gr - s.n * dot(gr, s.n)));
  }
#ifdef MTLX
  if (m.patron >= PROGRAMA_0) { mtlx_superficie(s, g, d, m.patron - PROGRAMA_0); return s; }
#endif
  if (CON_TEXTURAS && (m.marcas & M_MAPAS) != 0u) {
#ifdef LUCES_BLENDER
    if (CON_EMISION_MAPA && (m.marcas & (M_REFLEJO | M_INCIDENTE)) != 0u) {
      // La dirección solo elige el color de la emisión. Los demás mapas siguen en sus UV.
      Mapas t = mapas_de(g.mat);
      if (t.emision != 0ul) s.emision *= emision_mapa(t, direccion_emision(m.marcas, g.ns, d), vec2(0.));
      t.emision = 0ul;
      aplica_mapas(s, t, g);
    } else
#endif
    aplica_mapas(s, mapas_de(g.mat), g);
  }
  if (CON_SUELO && m.patron == 15u) mosca(s, g, d);   // retoca lo que traen las imágenes
  return s;
}

// Emisión directa de una fuente sin levantar Golpe ni Sup en luz_directa.
vec3 emision_fuente(uint mat, vec2 uv, vec3 nl, vec3 d) {
  mat &= ~MUESTRA_LUZ;
  Mat m = Mats(T_.mats).d[mat];
#ifdef LUCES_BLENDER
  if (CON_ALFA && (m.marcas & M_UNA_CARA) != 0u &&
      (dot(nl, d) > 0.) != ((m.marcas & M_DORSO) != 0u)) return vec3(0.);
#endif
  vec3 E = m.emision;
  if (CON_FINO_LLAMA && m.patron == 9u) {
    float v = uv.y, c = abs(dot(nl, d));
    vec3 k = mix(vec3(1., .42, .09), vec3(1., .78, .42), smoothstep(.95, .3, v));
    k = mix(vec3(.12, .2, 1.) * .35, k, smoothstep(.02, .3, v));
    E *= k * (.15 + 1.6 * c * c) * smoothstep(1.02, .6, v);
  }
  if (CON_EMISION_MAPA && CON_TEXTURAS && (m.marcas & M_MAPAS) != 0u) {
    Mapas t = mapas_de(mat);
#ifdef LUCES_BLENDER
    if ((m.marcas & (M_REFLEJO | M_INCIDENTE)) != 0u) uv = direccion_emision(m.marcas, nl, d);
#endif
    if (t.emision != 0ul) E *= emision_mapa(t, uv, vec2(0.));
  }
  return E;
}
