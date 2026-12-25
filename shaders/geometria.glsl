// De un choque del rayo a posición, normales, color y material.
// --- geometría ----------------------------------------------------------------------------------
mat3 base(vec3 n) {
  float s = n.z >= 0. ? 1. : -1., a = -1. / (s + n.z), b = n.x * n.y * a;
  return mat3(vec3(1. + s * n.x * n.x * a, s * b, -s * n.x), vec3(b, s + n.y * n.y * a, -n.y), n);
}
// Separa el origen de la superficie lo justo para no chocar con ella (Wächter y Binder)
vec3 aparta(vec3 p, vec3 n) {
  ivec3 o = ivec3(256. * n);
  vec3 q = intBitsToFloat(floatBitsToInt(p) + ivec3(p.x < 0. ? -o.x : o.x, p.y < 0. ? -o.y : o.y, p.z < 0. ? -o.z : o.z));
  return mix(q, p + n * 1.5258789e-5, lessThan(abs(p), vec3(.03125)));
}
vec3 coseno(vec2 u) { float r = sqrt(u.x), f = 2. * PI * u.y; return vec3(r * cos(f), r * sin(f), sqrt(max(0., 1. - u.x))); }

// Los bits de funciones() en render.blood permiten eliminar lo que la escena no utiliza.
layout(constant_id = 0) const uint OPCIONES = 0u;
const bool CON_TEXTURAS = (OPCIONES & 1u) != 0u;
const bool CON_ALFA = (OPCIONES & 2u) != 0u;
const bool CON_CORNEA = (OPCIONES & 4u) != 0u;
const bool CON_HUMO = (OPCIONES & 8u) != 0u;
const bool CON_SUELO = (OPCIONES & 16u) != 0u;   // patrones 13 en adelante: suelo, iris y mosca del corto
const bool CON_TELA = (OPCIONES & 32u) != 0u;
const bool CON_PELO = (OPCIONES & 64u) != 0u;
const bool CON_TUBOS = (OPCIONES & 128u) != 0u;
const bool CON_CAJAS = (OPCIONES & 256u) != 0u;   // volúmenes locales, sin contar la bruma lejana
const bool CON_CORNEA_MIXTA = (OPCIONES & 512u) != 0u;
const bool CON_PATRONES_BASE = (OPCIONES & 2048u) != 0u;
const bool CON_FINO_LLAMA = (OPCIONES & 4096u) != 0u;
const bool CON_EMISION_MAPA = (OPCIONES & 8192u) != 0u;
const bool CON_PELO_FINO = (OPCIONES & 262144u) != 0u;   // hebras de menos de un píxel, con `detalle` 2 o más
const bool CON_GRANOS = (OPCIONES & 131072u) != 0u;    // piel de granitos mojados (granos.glsl)
const bool CON_FAROLES = (OPCIONES & 65536u) != 0u;   // luces lejanas que se buscan a través de la lente (lente.glsl)
const int FAROL = -3;   // en Inst.luz
const float FAROL_MAYOR = 4.;   // lo que se agranda, a igual luz total, para reflejos y cristales. Igual que en instante.blood
const uint LAMPARAS = 0x10u;   // alumbran y salen en los reflejos, pero ni la cámara las ve ni dan sombra
const uint TODO = CON_FAROLES ? 0xE7u : 0xEFu;   // los faroles tienen su propia máscara (8)
const uint CARAS = CON_TUBOS ? gl_RayFlagsCullBackFacingTrianglesEXT : 0u;
bool g_detalle = false;  // solo lo que ve la cámara lleva el relieve fino; en los rebotes no se distingue
struct Golpe {
  vec3 p, ng, ns, pr, col, e1, e2, r1, r2; vec2 uv; uint mat; int luz; bool fuera; mat3 o2w;
  vec2 tex, dt1, dt2, huella_tex; // Coordenadas de imagen. uv conserva el uso del patrón.
  vec3 tinta; vec2 rug_metal; // Cuando los tres mapas comparten filtro, se leen junto a la normal.
};

void prepara_textura(inout Golpe g, vec3 d);

vec3 color_de(float u) { uint c = uint(u); vec3 x = vec3(c & 255u, (c >> 8) & 255u, (c >> 16) & 255u) / 255.; return x * x; }
Golpe detalle(rayQueryEXT q) {
  Golpe g;
  int i = rayQueryGetIntersectionInstanceCustomIndexEXT(q, true), k = rayQueryGetIntersectionPrimitiveIndexEXT(q, true);
  vec2 b = rayQueryGetIntersectionBarycentricsEXT(q, true);
  mat4x3 M = rayQueryGetIntersectionObjectToWorldEXT(q, true), W = rayQueryGetIntersectionWorldToObjectEXT(q, true);
  Inst I = Insts(T_.insts).d[i];
  Uints ix = Uints(I.indices);
  uvec3 t = uvec3(ix.d[3 * k], ix.d[3 * k + 1], ix.d[3 * k + 2]);
  Vert A = Verts(I.verts).d[t.x], B = Verts(I.verts).d[t.y], C = Verts(I.verts).d[t.z];
  float w = 1. - b.x - b.y;
  g.p = M * vec4(w * A.p + b.x * B.p + b.y * C.p, 1.);
  vec3 no = cross(B.p - A.p, C.p - A.p);
  g.ng = normalize(no * mat3(W));
  g.ns = normalize((w * A.n + b.x * B.n + b.y * C.n) * mat3(W));
  g.uv = w * vec2(A.u, A.v) + b.x * vec2(B.u, B.v) + b.y * vec2(C.u, C.v);
  g.pr = w * Verts(I.reposo).d[t.x].p + b.x * Verts(I.reposo).d[t.y].p + b.y * Verts(I.reposo).d[t.z].p;
  g.mat = I.mats != 0ul ? Uints(I.mats).d[k] : I.material;
  g.luz = I.luz < 0 ? I.luz : I.luz + k;
  g.o2w = mat3(M);
  uint pat = Mats(T_.mats).d[g.mat].patron;
  if (pat >= 11u) { g.e1 = mat3(M) * (B.p - A.p); g.e2 = mat3(M) * (C.p - A.p); vec3 ra = Verts(I.reposo).d[t.x].p; g.r1 = Verts(I.reposo).d[t.y].p - ra; g.r2 = Verts(I.reposo).d[t.z].p - ra; }
  if (pat >= 10u) g.col = w * color_de(A.u) + b.x * color_de(B.u) + b.y * color_de(C.u);
  if (CON_TEXTURAS && (Mats(T_.mats).d[g.mat].marcas & M_MAPAS) != 0u) {
    vec2 a = vec2(A.u, A.v), h = vec2(B.u, B.v), c = vec2(C.u, C.v);
    if (I.uv != 0ul) {
      Coordenadas uv = Coordenadas(I.uv);
      a = uv.d[t.x]; h = uv.d[t.y]; c = uv.d[t.z];
    }
    g.tex = w * a + b.x * h + b.y * c;
    g.dt1 = h - a; g.dt2 = c - a;
    // I.verts ya incluye huesos y expresiones. La tangente debe seguir el doblez.
    g.e1 = mat3(M) * (B.p - A.p); g.e2 = mat3(M) * (C.p - A.p);
    prepara_textura(g, rayQueryGetWorldRayDirectionEXT(q));
  }
  return g;
}
