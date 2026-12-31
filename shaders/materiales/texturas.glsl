// Un índice constante por rama evita exigir indexado no uniforme de descriptores.
// Con el bit 1024, dir guarda ancho, alto y par vista/capa. En su ausencia
// contiene la dirección de la pirámide de siempre.
const bool CON_IMAGENES_VK = (OPCIONES & 1024u) != 0u;
layout(set = 0, binding = 0) uniform sampler2DArray fotos[9];
float nivel_nativo(uint64_t dir, vec2 huella) {
  vec2 tam = vec2(uint(dir >> 48), uint(dir >> 32) & 65535u);
  vec2 ancho = tam * huella;
  return log2(max(1., max(ancho.x, ancho.y)));
}

vec4 nativa(uint64_t dir, vec2 uv, float nivel) {
  vec3 p = vec3(uv, float((uint(dir) >> 8u) & 255u));
  switch (uint(dir) & 255u) {
    case 0u: return textureLod(fotos[0], p, nivel);
    case 1u: return textureLod(fotos[1], p, nivel);
    case 2u: return textureLod(fotos[2], p, nivel);
    case 3u: return textureLod(fotos[3], p, nivel);
    case 4u: return textureLod(fotos[4], p, nivel);
    case 5u: return textureLod(fotos[5], p, nivel);
    case 6u: return textureLod(fotos[6], p, nivel);
    case 7u: return textureLod(fotos[7], p, nivel);
    default: return textureLod(fotos[8], p, nivel);
  }
}

// Muestreo de imágenes por dirección. La cabecera y los niveles se preparan en motor/texturas.blood.
// Los centros de los texeles están en (i + 1/2) / tamaño. El vecino del último, al repetir,
// es el primero. En espejo y en el borde sujeto se duplica el texel extremo.
ivec2 eje(float t, int n, uint borde, out float f) {
  borde &= 3u;
  if (borde == 0u) t = fract(t);
  else if (borde == 2u) t = 1. - abs(2. * fract(.5 * t) - 1.);
  else t = clamp(t, 0., 1.);
  float x = t * float(n) - .5;
  int i = clamp(int(floor(x)), -1, n - 1); f = fract(x);
  if (borde == 0u) return ivec2(i < 0 ? n - 1 : i, i + 1 == n ? 0 : i + 1);
  return clamp(ivec2(i, i + 1), ivec2(0), ivec2(n - 1));
}

vec3 texel(Uints foto, uint inicio, int i, bool color) {
  if (!color) return unpackUnorm4x8(foto.d[inicio + uint(i)]).rgb;
  uint k = inicio + 2u * uint(i);
  return vec3(unpackUnorm2x16(foto.d[k]), unpackUnorm2x16(foto.d[k + 1u]).x);
}

struct Filtro { ivec4 indices; vec2 f; };

Filtro vecinos(ivec2 tam, uint nivel, uint bordes, vec2 uv) {
  ivec2 n = max(tam >> nivel, ivec2(1));
  float u, v;
  ivec2 x = eje(uv.x, n.x, bordes, u);
  ivec2 y = eje(uv.y, n.y, bordes >> 2, v) * n.x;
  return Filtro(x.xyxy + y.xxyy, vec2(u, v));
}

vec3 bilineal(Uints foto, uint nivel, Filtro q, bool color) {
  uint k = foto.d[3u + nivel];
  vec3 a = mix(texel(foto, k, q.indices.x, color), texel(foto, k, q.indices.y, color), q.f.x);
  vec3 b = mix(texel(foto, k, q.indices.z, color), texel(foto, k, q.indices.w, color), q.f.x);
  return mix(a, b, q.f.y);
}

float nivel_de(Uints foto, vec2 huella, out ivec2 tam) {
  tam = ivec2(foto.d[0], foto.d[1]);
  vec2 ancho = vec2(tam) * huella;
  return min(log2(max(1., max(ancho.x, ancho.y))), float(foto.d[2]));
}

vec3 muestra(uint64_t dir, uint bordes, vec2 uv, vec2 huella, bool color) {
  if (CON_IMAGENES_VK) return nativa(dir, uv, nivel_nativo(dir, huella)).rgb;
  Uints foto = Uints(dir); ivec2 tam;
  float nivel = nivel_de(foto, huella, tam);
  uint i = uint(nivel);
  vec3 a = bilineal(foto, i, vecinos(tam, i, bordes, uv), color);
  if (fract(nivel) == 0.) return a;
  vec3 b = bilineal(foto, i + 1u, vecinos(tam, i + 1u, bordes, uv), color);
  return mix(a, b, fract(nivel));
}

// Quien importa decide qué imágenes conserva Cycles en su espacio de
// entrada (Textura.texeles). En estas lecturas «dir» apunta a un solo nivel RGBA sin convertir.
const bool CON_ORIGINALES = (OPCIONES & 1073741824u) != 0u;
const bool CON_RELIEVE_BLENDER = EXACTO && (OPCIONES & 16384u) != 0u;

vec4 original_directo(uint64_t dir, uint bordes, vec2 uv) {
  Uints foto = Uints(dir);
  Filtro q = vecinos(ivec2(foto.d[0], foto.d[1]), 0u, bordes, uv);
  uvec4 k = 4u + uvec4(q.indices);
  vec4 a = mix(unpackUnorm4x8(foto.d[k.x]), unpackUnorm4x8(foto.d[k.y]), q.f.x);
  vec4 b = mix(unpackUnorm4x8(foto.d[k.z]), unpackUnorm4x8(foto.d[k.w]), q.f.x);
  return mix(a, b, q.f.y);
}

// Las fuentes que el PNG del glTF no representa conservan su propio nivel.
// La cabecera indica si cada texel ocupa dos enteros normalizados o cuatro reales.
vec4 texel_alta(Uints foto, uint i, uint bits) {
  if (bits == 16u) {
    uint k = 4u + 2u * i;
    return vec4(unpackUnorm2x16(foto.d[k]), unpackUnorm2x16(foto.d[k + 1u]));
  }
  uint k = 4u + 4u * i;
  return uintBitsToFloat(uvec4(foto.d[k], foto.d[k + 1u], foto.d[k + 2u], foto.d[k + 3u]));
}

vec4 alta_precision(uint64_t dir, uint bordes, vec2 uv) {
  Uints foto = Uints(dir);
  Filtro q = vecinos(ivec2(foto.d[0], foto.d[1]), 0u, bordes, uv);
  uvec4 k = uvec4(q.indices);
  uint bits = foto.d[3];
  vec4 a = mix(texel_alta(foto, k.x, bits), texel_alta(foto, k.y, bits), q.f.x);
  vec4 b = mix(texel_alta(foto, k.z, bits), texel_alta(foto, k.w, bits), q.f.x);
  return mix(a, b, q.f.y);
}

vec3 muestra_mapa(uint64_t dir, uint bordes, vec2 uv, vec2 h, bool color, uint modo) {
  if (!CON_ORIGINALES || (modo & 7u) == 0u) return muestra(dir, bordes, uv, h, color);
  bool alta = (modo & 1u) == 0u;
  vec4 v = alta ? alta_precision(dir, bordes, uv) :
           CON_IMAGENES_VK ? nativa(dir, uv, 0.) : original_directo(dir, bordes, uv);
  if ((modo & 4u) != 0u && v.a != 0. && v.a != 1.) v.rgb /= v.a;
  if (alta ? Uints(dir).d[2] == 0u : (modo & 2u) == 0u) return v.rgb;
  vec3 c = max(v.rgb, vec3(0.));
  return mix(pow((c + .055) * (1. / 1.055), vec3(2.4)),
             c * (1. / 12.92), lessThan(c, vec3(.04045)));
}

vec3 emision_mapa(Mapas t, vec2 uv, vec2 h) {
  return muestra_mapa(t.emision, t.bordes >> 12, uv, h, true, t.bordes >> 26);
}

// Los tres mapas suelen salir juntos del mismo horneado. Con las mismas dimensiones
// y bordes, basta calcular los vecinos y los pesos una vez por nivel (escribe_mapas).
bool filtro_comun(Mapas t) { return (t.bordes & 0x10000u) != 0u; }
struct Muestra { vec3 base, normal; vec2 rug_metal; };

Muestra tres_mapas(Mapas t, ivec2 tam, uint nivel, vec2 uv) {
  Filtro q = vecinos(tam, nivel, t.bordes, uv);
  return Muestra(bilineal(Uints(t.color), nivel, q, true),
                 bilineal(Uints(t.normal), nivel, q, false),
                 bilineal(Uints(t.metal_rugosidad), nivel, q, false).gb);
}

Muestra muestra_conjunta(Mapas t, vec2 uv, vec2 huella) {
  if (CON_IMAGENES_VK) {
    float lod = nivel_nativo(t.color, huella);
    return Muestra(nativa(t.color, uv, lod).rgb, nativa(t.normal, uv, lod).rgb,
                   nativa(t.metal_rugosidad, uv, lod).gb);
  }
  ivec2 tam;
  float nivel = nivel_de(Uints(t.color), huella, tam);
  uint i = uint(nivel);
  Muestra a = tres_mapas(t, tam, i, uv);
  float f = fract(nivel);
  if (f == 0.) return a;
  Muestra b = tres_mapas(t, tam, i + 1u, uv);
  return Muestra(mix(a.base, b.base, f), mix(a.normal, b.normal, f), mix(a.rug_metal, b.rug_metal, f));
}

// Proyectamos los dos bordes sobre el plano perpendicular al rayo. Las filas de la
// inversa llevan un desplazamiento de un píxel a UV, también al mirar de rasante.
vec2 huella_uv(Golpe g, vec3 d) {
  vec3 a = cross(g.e2, d), b = cross(d, g.e1);
  float area = abs(dot(a, g.e1));
  float pixel = length(g.p - T_.cam) * (2. * T_.tan_fov / float(T_.res.y));
  vec3 du = g.dt1.x * a + g.dt2.x * b, dv = g.dt1.y * a + g.dt2.y * b;
  return vec2(length(du), length(dv)) * (pixel / max(area, 1e-30));
}

// En glTF, V crece hacia abajo y el verde del mapa apunta hacia la primera fila.
// Orientamos la bitangente hacia -V también en islas e instancias reflejadas.
vec3 con_relieve(vec3 n, Golpe g, vec3 mapa, float escala, bool de_blender) {
  float det = g.dt1.x * g.dt2.y - g.dt1.y * g.dt2.x;
  if (abs(det) <= 1e-8 * length(g.dt1) * length(g.dt2)) return n;
  vec3 du = (g.e1 * g.dt2.y - g.e2 * g.dt1.y) * sign(det);
  vec3 dv = (g.e2 * g.dt1.x - g.e1 * g.dt2.x) * sign(det);
  vec3 t = du - n * dot(du, n);
  if (dot(t, t) < 1e-30) return n;
  t = normalize(t);
  vec3 b = cross(n, t);
  if (dot(b, dv) > 0.) b = -b;
  vec3 q = 2. * mapa - 1.;
  // Regla de intensidad adaptada de tex_coord.h de Cycles 5.3.1, Apache-2.0.
  // Copyright 2011-2022 Blender Foundation. Véase THIRD_PARTY.md.
  // El nodo Normal Map de Blender mezcla desde la normal plana hasta
  // la altura del texel. Por encima de uno solo crece la parte tangencial.
  if (de_blender) q.z = mix(1., q.z, clamp(escala, 0., 1.));
  vec3 r = escala * (q.x * t + q.y * b) + q.z * n;
  return dot(r, r) > 1e-20 ? normalize(r) : n;
}

// La tabla solo existe en tomas con texturas, justo detrás de los materiales.
Mapas mapas_de(uint mat) {
  return MapasDeMaterial(T_.mats + 112ul * T_.n_materiales).d[mat];
}

// El segundo par de canales de cada texel de color contiene azul y alfa lineales.
float alfa_nivel(Uints foto, ivec2 tam, uint nivel, uint bordes, vec2 uv) {
  Filtro q = vecinos(tam, nivel, bordes, uv);
  uvec4 k = foto.d[3u + nivel] + 1u + 2u * uvec4(q.indices);
  vec4 a = vec4(uvec4(foto.d[k.x], foto.d[k.y], foto.d[k.z], foto.d[k.w]) >> 16) / 65535.;
  vec2 filas = mix(a.xz, a.yw, q.f.x);
  return mix(filas.x, filas.y, q.f.y);
}

float alfa_mapa(Mapas t, vec2 uv, vec2 huella) {
  if (CON_ORIGINALES && (t.bordes & (7u << 17)) != 0u) {
    if ((t.bordes & (1u << 29)) != 0u) return 1.;
    if ((t.bordes & (1u << 17)) == 0u) return alta_precision(t.color, t.bordes, uv).a;
    return CON_IMAGENES_VK ? nativa(t.color, uv, 0.).a : original_directo(t.color, t.bordes, uv).a;
  }
  if (CON_IMAGENES_VK) return nativa(t.color, uv, nivel_nativo(t.color, huella)).a;
  Uints foto = Uints(t.color); ivec2 tam;
  float nivel = nivel_de(foto, huella, tam);
  uint i = uint(nivel);
  float a = alfa_nivel(foto, tam, i, t.bordes, uv);
  if (fract(nivel) == 0.) return a;
  return mix(a, alfa_nivel(foto, tam, i + 1u, t.bordes, uv), fract(nivel));
}

float recorta(uint mat, float a) {
  uint64_t inicio = T_.mats + (CON_TEXTURAS ? 168ul : 112ul) * T_.n_materiales;
  vec2 f = Alfas(inicio).d[mat];
  a = clamp(a * f.x, 0., 1.);
  return f.y < 0. ? a : step(f.y, a);
}

uvec3 indices_de(Inst I, uint k) {
  Uints ix = Uints(I.indices);
  return uvec3(ix.d[3u * k], ix.d[3u * k + 1u], ix.d[3u * k + 2u]);
}

float alfa_vertices(Inst I, uvec3 t, vec2 b) {
  Verts vs = Verts(I.verts);
  vec3 a = vec3(vs.d[t.x].v, vs.d[t.y].v, vs.d[t.z].v);
  a = mix(a, vec3(1.), lessThan(a, vec3(0.)));
  return dot(vec3(1. - b.x - b.y, b), a);
}

// Los rayos de sombra y del camino deciden sobre la misma cobertura. La normal y
// los demás canales solo se necesitan cuando se ha confirmado el impacto.
#ifdef MTLX
float mtlx_opacidad(Golpe g, vec3 d, uint k);
#endif
float opacidad(rayQueryEXT q, Inst I, uint k, uint mat, Mat m) {
  if ((m.marcas & M_ALFA) == 0u) return 1.;
#ifdef MTLX
  // La opacidad de un programa de MaterialX la calcula el programa, con el punto entero: puede salir de cualquier dato suyo.
  // detalle() anota el margen del choque que se está sombreando, y aquí se mira otro.
  if (m.patron >= PROGRAMA_0) {
    float margen = g_margen; vec3 d = rayQueryGetWorldRayDirectionEXT(q);
    Golpe g = detalle(rayQueryGetIntersectionInstanceCustomIndexEXT(q, false), int(k), rayQueryGetIntersectionBarycentricsEXT(q, false),
                      rayQueryGetIntersectionObjectToWorldEXT(q, false), rayQueryGetIntersectionWorldToObjectEXT(q, false), d);
    g_margen = margen;
    return recorta(mat, mtlx_opacidad(g, d, m.patron - PROGRAMA_0));
  }
#endif
  vec2 b = rayQueryGetIntersectionBarycentricsEXT(q, false);
  uvec3 t = indices_de(I, k);
#ifdef LUCES_BLENDER
  if ((m.marcas & M_UNA_CARA) != 0u) {
    Verts v = Verts(I.verts);
    vec3 p = v.d[t.x].p;
    vec3 n = cross(v.d[t.y].p - p, v.d[t.z].p - p);
    bool dorso = dot(n, rayQueryGetIntersectionObjectRayDirectionEXT(q, false)) > 0.;
    if (dorso != ((m.marcas & M_DORSO) != 0u)) return 0.;
  }
#endif
  float a = m.patron == 10u ? alfa_vertices(I, t, b) : 1.;
  if (CON_TEXTURAS && (m.marcas & M_MAPAS) != 0u) {
    Mapas mapas = mapas_de(mat);
    if (mapas.color != 0ul) {
      Verts vs = Verts(I.verts);
      Vert A = vs.d[t.x], B = vs.d[t.y], C = vs.d[t.z];
      vec2 u = vec2(A.u, A.v), v = vec2(B.u, B.v), w = vec2(C.u, C.v);
      if (I.uv != 0ul) {
        Coordenadas uv = Coordenadas(I.uv);
        u = uv.d[t.x]; v = uv.d[t.y]; w = uv.d[t.z];
      }
      vec3 d = rayQueryGetWorldRayDirectionEXT(q);
      mat3 M = mat3(rayQueryGetIntersectionObjectToWorldEXT(q, false));
      Golpe g;
      g.p = rayQueryGetWorldRayOriginEXT(q) + rayQueryGetIntersectionTEXT(q, false) * d;
      g.e1 = M * (B.p - A.p); g.e2 = M * (C.p - A.p);
      g.dt1 = v - u; g.dt2 = w - u;
      a *= alfa_mapa(mapas, (1. - b.x - b.y) * u + b.x * v + b.y * w, huella_uv(g, d));
    }
  }
  return recorta(mat, a);
}

// La fuente se escoge por su área total. Al muestrear su superficie hay que
// multiplicar la emisión por la parte cubierta, igual que al alcanzarla por azar.
float cobertura_luz(Inst I, uint luz, vec2 b, vec2 uv) {
  Mat m = Mats(T_.mats).d[I.material];
  float a = m.patron == 10u ? alfa_vertices(I, indices_de(I, luz - uint(I.luz)), b) : 1.;
  if (CON_TEXTURAS && (m.marcas & M_MAPAS) != 0u) {
    Mapas t = mapas_de(I.material);
    if (t.color != 0ul) a *= alfa_mapa(t, uv, vec2(0.));
  }
  return recorta(I.material, a);
}

// También la luz que sale de un material translúcido necesita la normal de relieve.
// En esa salida se llama a detalle() pero no se vuelve a evaluar toda la superficie.
void prepara_textura(inout Golpe g, vec3 d) {
  g.huella_tex = huella_uv(g, d);
#ifdef MTLX
  // Un programa de MaterialX llega aquí por sus coordenadas, lleve o no mapas; sin ellos la tabla no existe.
  if (!(CON_TEXTURAS && (Mats(T_.mats).d[g.mat].marcas & M_MAPAS) != 0u)) return;
#endif
  Mapas t = mapas_de(g.mat);
  if (CON_BARNIZ && CON_RELIEVE_BLENDER && t.normal_barniz != 0ul) {
    vec3 normal = muestra_mapa(t.normal_barniz, t.bordes_barniz, g.tex, g.huella_tex, false, t.bordes_barniz >> 4);
    g.lisa = g.ns;
    g.barniz = con_relieve(g.ns, g, normal, t.escala_barniz, true);
  }
  if (filtro_comun(t)) {
    Muestra m = muestra_conjunta(t, g.tex, g.huella_tex);
    g.tinta = m.base;
    g.rug_metal = m.rug_metal;
    if (t.escala_normal != 0.) g.ns = con_relieve(g.ns, g, m.normal, t.escala_normal, false);
  } else if (t.normal != 0ul && t.escala_normal != 0.) {
    vec3 normal = muestra_mapa(t.normal, t.bordes >> 8, g.tex, g.huella_tex, false, t.bordes >> 23);
    bool de_blender = CON_RELIEVE_BLENDER && (t.bordes & (7u << 23)) != 0u;
    if (de_blender) g.lisa = g.ns;
    g.ns = con_relieve(g.ns, g, normal, t.escala_normal, de_blender);
  }
}

void aplica_mapas(inout Sup s, Mapas t, Golpe g) {
  vec2 h = g.huella_tex;
  if (filtro_comun(t)) {
    s.base *= g.tinta;
    s.rug *= g.rug_metal.x;
    s.metal *= g.rug_metal.y;
  } else {
    if (t.color != 0ul) s.base *= muestra_mapa(t.color, t.bordes, g.tex, h, true, t.bordes >> 17);
    if (t.metal_rugosidad != 0ul) {
      vec3 datos = muestra_mapa(t.metal_rugosidad, t.bordes >> 4, g.tex, h, false, t.bordes >> 20);
      s.rug *= datos.g;
      s.metal *= datos.b;
    }
  }
  if (t.emision != 0ul) s.emision *= emision_mapa(t, g.tex, h);
}
