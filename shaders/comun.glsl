// Tipos y utilidades compartidas. Todo se lee por dirección de memoria: no hay descriptores.
#extension GL_EXT_buffer_reference2 : require
#extension GL_EXT_scalar_block_layout : require
#extension GL_EXT_shader_explicit_arithmetic_types_int64 : require

const float PI = 3.14159265358979;

struct Vert { vec3 p; float u; vec3 n; float v; };
struct Inst { uint64_t verts, reposo, indices, mats; uint material; int luz; uint64_t uv; };
struct Mat {
  vec3 base; float rugosidad;
  vec3 emision; float metal;
  vec3 sss_radio; float sss;
  vec3 base2; float transmision;
  float ior; float barniz; float barniz_rug; float relieve;
  uint patron; float escala; uint marcas; float a_la_vista;
  vec3 tela; float tela_rug;
};
const uint M_FINO = 1u;      // cristal de pared fina: no desvía la luz
const uint M_LLAMA = 2u;     // brilla y deja pasar los rayos
const uint M_SIN_SOMBRA = 4u;
const uint M_MAPAS = 8u;
const uint M_ALFA = 16u;
const uint M_UNA_CARA = 32u; // solo brilla por delante
const uint LUZ_ALFA = 0x40000000u; // el índice de objeto sustituye al de material en estas fuentes
// Las fuentes que llevan mapas pasan solo las UV interpoladas a superficie().
const uint MUESTRA_LUZ = 0x80000000u;
struct Mapas {
  uint64_t color, metal_rugosidad, normal, emision;
  float escala_normal; uint bordes;
};
struct Luz { vec3 p, e1, e2; vec2 t0, t1, t2; uint material; float prob; float acum; };
struct HumoG {
  vec3 centro; float densidad; vec3 medio; float adelante; vec3 color; uint forma;
  vec3 deriva; float escala; vec2 umbral; float tiempo; float radio; float alto; float ancho; vec2 estira;
};
struct FarolG { vec3 p; float r; vec3 luz; float _libre; };

layout(buffer_reference, scalar) readonly buffer Verts { Vert d[]; };
layout(buffer_reference, scalar) readonly buffer Uints { uint d[]; };
layout(buffer_reference, scalar) readonly buffer Insts { Inst d[]; };
layout(buffer_reference, scalar) readonly buffer Mats { Mat d[]; };
layout(buffer_reference, scalar) readonly buffer MapasDeMaterial { Mapas d[]; };
layout(buffer_reference, scalar) readonly buffer Coordenadas { vec2 d[]; };
layout(buffer_reference, scalar) readonly buffer Luces { Luz d[]; };
layout(buffer_reference, scalar) readonly buffer Humos { HumoG d[]; };
layout(buffer_reference, scalar) readonly buffer Faroles { FarolG d[]; };
layout(buffer_reference, scalar, buffer_reference_align = 8) readonly buffer Alfas { vec2 d[]; };
layout(buffer_reference, scalar) buffer Vec3s { vec3 d[]; };
layout(buffer_reference, scalar) buffer Pixeles { uint d[]; };

layout(buffer_reference, scalar) readonly buffer Toma {
  uint64_t acel, insts, mats, luces, color, albedo, normal, panorama;
  vec3 cam; float lente;
  vec3 cam_x; float foco;
  vec3 cam_y; float tan_fov;
  vec3 cam_z; float cerca;   // la cámara no ve lo que queda más cerca, medido sobre su eje
  uvec2 res; uint muestra; uint muestras;
  uint semilla; uint rebotes; uint n_luces; float tope;
  uint trozo; uint n_trozos; float tiempo; uint n_materiales;
  vec3 sol_dir; float sol_cos;
  vec3 sol_color; float estrellas;
  vec3 cenit; float curva;
  vec3 horizonte; uint pan_ancho;
  vec3 suelo; uint pan_alto;
  uint64_t humos; uint n_humos; vec3 bruma; float bruma_densidad; uint rebotes_humo;
  uint64_t faroles; uint n_faroles; float sol_cos_cristal; uint cristal; uint reparto; float blanco, fallo;
  vec2 desvio;   // desplazamiento de la lente, en tangentes
  uint64_t _relleno;
};

uint mezcla(uint x) { x ^= x >> 16; x *= 0x7feb352du; x ^= x >> 15; x *= 0x846ca68bu; x ^= x >> 16; return x; }
uint mezcla(uint a, uint b) { return mezcla(a ^ (b * 0x9e3779b9u + 0x7f4a7c15u + (a << 6) + (a >> 2))); }
float a01(uint x) { return min(float(x) * 2.3283064365386963e-10, 0.99999994); }

// --- ruido -------------------------------------------------------------------------------------
float azar3(ivec3 p) { return a01(mezcla(uint(p.x) * 73856093u ^ uint(p.y) * 19349663u ^ uint(p.z) * 83492791u)); }
float ruido(vec3 p) {
  ivec3 i = ivec3(floor(p)); vec3 f = fract(p); f = f * f * f * (f * (f * 6. - 15.) + 10.);
  float a = mix(mix(mix(azar3(i), azar3(i + ivec3(1, 0, 0)), f.x), mix(azar3(i + ivec3(0, 1, 0)), azar3(i + ivec3(1, 1, 0)), f.x), f.y),
                mix(mix(azar3(i + ivec3(0, 0, 1)), azar3(i + ivec3(1, 0, 1)), f.x), mix(azar3(i + ivec3(0, 1, 1)), azar3(i + ivec3(1, 1, 1)), f.x), f.y), f.z);
  return a;
}
float fbm(vec3 p, int n) {
  float s = 0., a = .5;
  for (int i = 0; i < n; i++) { s += a * ruido(p); p = p * 2.03 + 17.1; a *= .5; }
  return s;
}
float lum(vec3 c) { return dot(c, vec3(.2126, .7152, .0722)); }
