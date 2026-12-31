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
// La posición del impacto puede estar junto al origen aunque se haya
// calculado con vértices grandes. detalle() da el margen de esa cara.
float g_margen;
vec3 salida_cara(vec3 p, vec3 n) {
  return fma(vec3(g_margen), n, p);
}

vec3 coseno(vec2 u) { float r = sqrt(u.x), f = 2. * PI * u.y; return vec3(r * cos(f), r * sin(f), sqrt(max(0., 1. - u.x))); }

// Las dos palabras de funciones() en shaders.blood permiten eliminar lo que la escena no utiliza.
// La constante 1 es propia de cada programa (por ejemplo, las lámparas de Blender).
layout(constant_id = 0) const uint OPCIONES = 0u;
layout(constant_id = 2) const uint OPCIONES_2 = 0u;
const bool CON_METAL_RUGOSO = (OPCIONES_2 & 4u) != 0u;   // metal con más de 0,55 de rugosidad (`llano`, en reflejo.glsl). Los bits 1 y 2 están reservados
const bool CON_NORMALES_PLANAS = (OPCIONES & 536870912u) != 0u;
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
const bool CON_LAMPARAS = (OPCIONES & 524288u) != 0u;
const bool EXACTO = (OPCIONES & 1048576u) != 0u;
const bool CON_BARNIZ = (OPCIONES & 32768u) != 0u;
const bool CON_DENTRO = (OPCIONES & 2147483648u) != 0u;   // luz que entra en el material
const bool CON_FILTRO_PIXEL = (OPCIONES & 16777216u) != 0u;
const bool CON_GRANOS = (OPCIONES & 131072u) != 0u;    // piel de granitos mojados (granos.glsl)
const bool CON_HOJA = (OPCIONES & 8388608u) != 0u;   // láminas que dejan pasar luz difusa: hojas, pétalos, papel
const bool CON_GUIA = (OPCIONES & 33554432u) != 0u;   // el primer rebote aprende de dónde viene la luz (guia.glsl)
const bool CON_CACHE = !EXACTO && (OPCIONES & 67108864u) != 0u;   // los rebotes leen la luz ya encontrada por otros en el mismo sitio (cache.glsl)
const bool CON_PUNTOS = EXACTO && (OPCIONES & 67108864u) != 0u; // en exacto no hay caché, y ese bit dice que antes de limpiar se rebajan los puntos sueltos (puntos.glsl)
const bool CON_BUSCA_CIELO =(OPCIONES & 4194304u) != 0u;   // foto del cielo con partes que destacan: se buscan aparte (cielo.glsl)
const bool CON_FAROLES = (OPCIONES & 65536u) != 0u;   // luces lejanas que se buscan a través de la lente (lente.glsl)
const bool CON_MOV_CAM = (OPCIONES & 2097152u) != 0u; // interpolación continua de cámara dentro del obturador
const int FAROL = -3;   // en Inst.luz
const float FAROL_MAYOR = 4.;   // lo que se agranda, a igual luz total, para reflejos y cristales. Igual que en instante.blood
// Lo que ve un rayo que sale de la cámara y lo que puede tapar una luz directa. Igual que en instante.blood
const uint MASCARA_CAMARA = 16u, MASCARA_SOMBRA = 32u;
const uint TODO = CON_FAROLES ? 0xF7u : 0xFFu;   // los faroles tienen su propia máscara (8)
const uint CARAS = CON_TUBOS ? gl_RayFlagsCullBackFacingTrianglesEXT : 0u;
bool g_detalle = false;  // Con EXACTO se conserva el relieve fino también en los rebotes.
struct Golpe {
  vec3 p, ng, ns, pr, col, e1, e2, r1, r2; vec2 uv; uint mat; int luz; bool fuera; mat3 o2w;
  vec2 tex, dt1, dt2, huella_tex; // Coordenadas de imagen. uv conserva el uso del patrón.
  vec3 lisa; // Normal suave previa al relieve de Blender. Cero si no lo hay.
  vec3 barniz; // La del barniz con su propio relieve. Cero si es liso.
  vec3 tinta; vec2 rug_metal; // Cuando los tres mapas comparten filtro, se leen junto a la normal.
};

void prepara_textura(inout Golpe g, vec3 d);

vec3 color_de(float u) { uint c = uint(u); vec3 x = vec3(c & 255u, (c >> 8) & 255u, (c >> 16) & 255u) / 255.; return x * x; }
// `d` es la dirección del rayo. Sirve igual para un choque confirmado que para uno que aún se está decidiendo.
Golpe detalle(int i, int k, vec2 b, mat4x3 M, mat4x3 W, vec3 d) {
  Golpe g;
  Inst I = Insts(T_.insts).d[i];
  Uints ix = Uints(I.indices);
  uvec3 t = uvec3(ix.d[3 * k], ix.d[3 * k + 1], ix.d[3 * k + 2]);
  Vert A = Verts(I.verts).d[t.x], B = Verts(I.verts).d[t.y], C = Verts(I.verts).d[t.z];
  float w = 1. - b.x - b.y;
  vec3 ab = B.p - A.p, ac = C.p - A.p;
  // Sumar A y la traslación al final reduce el error al cancelar términos grandes.
  vec3 v = A.p + fma(vec3(b.x), ab, b.y * ac);
  g.p = mat3(M) * v + M[3];
  vec3 no = cross(ab, ac);
  vec3 nw = no * mat3(W);
  float esc = inversesqrt(dot(nw, nw));
  g.ng = nw * esc;
  // Cota por componente, en metros. Se proyecta sobre la normal geométrica.
  // El último término cubre el error de intersección incluso si la cara
  // está a altura cero. esc * length(no) pasa esa distancia al mundo.
  // Se duplica solo ese término para no separar de más las sombras.
  vec3 caja = max(abs(A.p), max(abs(B.p), abs(C.p)));
  vec3 r = abs(M[0]) * caja.x + abs(M[1]) * caja.y + abs(M[2]) * caja.z;
  vec3 m = max(abs(g.p), r + abs(M[3]));
  float lado = max(caja.x, max(caja.y, caja.z));
  g_margen = 2.3841858e-7 * (dot(abs(g.ng), m) + (2. * esc) * length(no) * lado);
  // Sin NORMAL glTF pide normales planas. Usar los bordes actuales cubre
  // también huesos y formas sin duplicar todos los vértices de la malla.
  if (CON_NORMALES_PLANAS && all(equal(A.n, vec3(0.)))) g.ns = g.ng;
  else g.ns = normalize((w * A.n + b.x * B.n + b.y * C.n) * mat3(W));
  g.lisa = g.barniz = vec3(0.);
  g.uv = w * vec2(A.u, A.v) + b.x * vec2(B.u, B.v) + b.y * vec2(C.u, C.v);
  g.pr = w * Verts(I.reposo).d[t.x].p + b.x * Verts(I.reposo).d[t.y].p + b.y * Verts(I.reposo).d[t.z].p;
  g.mat = I.mats != 0ul ? Uints(I.mats).d[k] : I.material;
  g.luz = I.luz < 0 ? I.luz : I.luz + k;
  g.o2w = mat3(M);
  uint pat = Mats(T_.mats).d[g.mat].patron;
  if (pat >= 11u) { g.e1 = mat3(M) * (B.p - A.p); g.e2 = mat3(M) * (C.p - A.p); vec3 ra = Verts(I.reposo).d[t.x].p; g.r1 = Verts(I.reposo).d[t.y].p - ra; g.r2 = Verts(I.reposo).d[t.z].p - ra; }
  if (pat >= 10u) g.col = w * color_de(A.u) + b.x * color_de(B.u) + b.y * color_de(C.u);
#ifdef MTLX
  // Un programa de MaterialX lee las coordenadas y las tangentes aunque el material no lleve imágenes.
  if (pat >= PROGRAMA_0 || (CON_TEXTURAS && (Mats(T_.mats).d[g.mat].marcas & M_MAPAS) != 0u)) {
#else
  if (CON_TEXTURAS && (Mats(T_.mats).d[g.mat].marcas & M_MAPAS) != 0u) {
#endif
    vec2 a = vec2(A.u, A.v), h = vec2(B.u, B.v), c = vec2(C.u, C.v);
    if (I.uv != 0ul) {
      Coordenadas uv = Coordenadas(I.uv);
      a = uv.d[t.x]; h = uv.d[t.y]; c = uv.d[t.z];
    }
    g.tex = w * a + b.x * h + b.y * c;
    g.dt1 = h - a; g.dt2 = c - a;
    // I.verts ya incluye huesos y expresiones. La tangente debe seguir el doblez.
    g.e1 = mat3(M) * (B.p - A.p); g.e2 = mat3(M) * (C.p - A.p);
    prepara_textura(g, d);
  }
  return g;
}
Golpe detalle(rayQueryEXT q) {
  return detalle(rayQueryGetIntersectionInstanceCustomIndexEXT(q, true), rayQueryGetIntersectionPrimitiveIndexEXT(q, true),
                 rayQueryGetIntersectionBarycentricsEXT(q, true), rayQueryGetIntersectionObjectToWorldEXT(q, true),
                 rayQueryGetIntersectionWorldToObjectEXT(q, true), rayQueryGetWorldRayDirectionEXT(q));
}
