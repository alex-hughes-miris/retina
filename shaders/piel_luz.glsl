// Luz que entra en el material y sale por otro sitio.
// --- luz bajo la superficie: paseo al azar por dentro de la cera o la piel -----------------------
// Salida del paseo sin muestrear mapas de color ni metal/rugosidad ni levantar el Golpe entero.
// `lisa` es la normal de la malla, sin el relieve.
void salida_paseo(rayQueryEXT q, vec3 d, bool fino, out vec3 p, out vec3 ng, out vec3 ns, out vec3 lisa) {
  int i = rayQueryGetIntersectionInstanceCustomIndexEXT(q, true), k = rayQueryGetIntersectionPrimitiveIndexEXT(q, true);
  vec2 b = rayQueryGetIntersectionBarycentricsEXT(q, true);
  mat4x3 M = rayQueryGetIntersectionObjectToWorldEXT(q, true), W = rayQueryGetIntersectionWorldToObjectEXT(q, true);
  Inst I = Insts(T_.insts).d[i];
  Uints ix = Uints(I.indices);
  uvec3 t = uvec3(ix.d[3 * k], ix.d[3 * k + 1], ix.d[3 * k + 2]);
  Vert A = Verts(I.verts).d[t.x], B = Verts(I.verts).d[t.y], C = Verts(I.verts).d[t.z];
  float w = 1. - b.x - b.y;
  p = M * vec4(w * A.p + b.x * B.p + b.y * C.p, 1.);
  ng = normalize(cross(B.p - A.p, C.p - A.p) * mat3(W));
  ns = normalize((w * A.n + b.x * B.n + b.y * C.n) * mat3(W)); lisa = ns;
  bool de_blender = false;
  uint mat = I.mats != 0ul ? Uints(I.mats).d[k] : I.material;
  Mat m = Mats(T_.mats).d[mat];
  if (CON_TEXTURAS && (m.marcas & M_MAPAS) != 0u) {
    Mapas mapas = mapas_de(mat);
    if (mapas.normal != 0ul && mapas.escala_normal != 0.) {
      vec2 a = vec2(A.u, A.v), h = vec2(B.u, B.v), c = vec2(C.u, C.v);
      if (I.uv != 0ul) { Coordenadas uv = Coordenadas(I.uv); a = uv.d[t.x]; h = uv.d[t.y]; c = uv.d[t.z]; }
      Golpe g; g.p = p; g.e1 = mat3(M) * (B.p - A.p); g.e2 = mat3(M) * (C.p - A.p); g.dt1 = h - a; g.dt2 = c - a;
      vec3 normal = muestra_mapa(mapas.normal, mapas.bordes >> 8, w * a + b.x * h + b.y * c,
                                 huella_uv(g, d), false, mapas.bordes >> 23);
      de_blender = CON_RELIEVE_BLENDER && (mapas.bordes & (7u << 23)) != 0u;
      ns = con_relieve(ns, g, normal, mapas.escala_normal, de_blender);
    }
  }
  ng = dot(ng, d) > 0. ? ng : -ng;
  if (dot(lisa, ng) < 0.) lisa = -lisa;
  if (dot(ns, de_blender ? lisa : ng) < 0.) ns = -ns;
  if (de_blender) ns = normal_espejo(ns, ng, d);   // Cycles hace como si alguien mirara el punto de salida desde fuera, por donde sale el rayo
  else lisa = ns;
  if (fino && (m.patron == 11u || m.patron == 12u || (CON_GRANOS && m.patron == 17u))) {
    Golpe g; g.p = p;
    vec3 ra = Verts(I.reposo).d[t.x].p, rb = Verts(I.reposo).d[t.y].p, rc = Verts(I.reposo).d[t.z].p;
    g.pr = w * ra + b.x * rb + b.y * rc;
    g.e1 = mat3(M) * (B.p - A.p); g.e2 = mat3(M) * (C.p - A.p);
    g.r1 = rb - ra; g.r2 = rc - ra;
    g.uv = vec2(0., w * A.v + b.x * B.v + b.y * C.v);
    g.col = w * color_de(A.u) + b.x * color_de(B.u) + b.y * color_de(C.u);
    ns = CON_GRANOS && m.patron == 17u ? normal_granos(ns, g, m) : normal_piel(ns, g, m.patron == 12u);
  }
}

// Con `exacto`, el paseo de Cycles 5.2: la luz entra doblándose en una microcara, como al cruzar un cristal de rugosidad `rug` e
// índice `ior`, y el color por choque sale de «A Hitchhiker's Guide to Multiple Scattering» de Eugene d'Eon, ecuación 53.7.
// En el normal entra repartida en todas direcciones, que da menos ruido.
bool paseo(inout vec3 p, inout vec3 ng, inout vec3 ns, out vec3 lisa, inout vec3 T, vec3 A, vec3 radio, bool fino, vec3 wo, float rug, float ior) {
  lisa = ns;
  // Qué parte de la luz sobrevive a cada choque para que el conjunto se vea del color `A` (el ajuste de Cycles).
  // `radio` es, como en Cycles, lo que recorre la luz de media entre dos choques.
  A = clamp(A, 0.001, .999); vec3 k4 = sqrt(sqrt(A));
  vec3 al = min(mix(1.8260523782 * pow(atan(4.98511194385 * A), vec3(1.09686102424)), .496310210422 * pow(atan(4.23190299701 * A), vec3(2.40602999408)), k4), .999999);
  if (EXACTO) {
    vec3 s = 4.20863 * A - sqrt(9.59217 + 41.6808 * A + 17.7126 * A * A) + 4.09712;
    al = clamp(1. - s * s, vec3(0.), vec3(.999999));
    T *= min(al / .2, vec3(1.)); al = max(al, vec3(.2));   // un color muy oscuro casi nunca llegaría a salir
  }
  vec3 st = 1. / max(radio, vec3(1e-5)), ss = st * al, w = vec3(1.);
  vec3 o = aparta(p, -ng), d;
  bool doblada = EXACTO;
#ifdef MTLX
  if (g_mtlx_prog != 0u) doblada = false;
#endif
  if (doblada) {
    mat3 N = base(ns); vec3 lo = wo * N; if (lo.z <= 0.) return false;
    d = refract(-wo, N * microcara(lo, max(rug * rug, 1e-3), azar2()), 1. / clamp(ior, 1.01, 3.8));
    if (dot(d, ng) >= 0.) return false;
  } else { d = base(-ns) * coseno(azar2()); if (dot(d, ng) >= 0.) d = reflect(d, ng); }
  for (int k = 0; k < (EXACTO ? 512 : 160); k++) {   // a los 160 aún sigue vivo el 5 % de los paseos de un color muy claro
    vec3 pr = w * T; pr /= max(pr.x + pr.y + pr.z, 1e-20); float e = k == 0 ? azar1() : azar(); int c = e < pr.x ? 0 : e < pr.x + pr.y ? 1 : 2;
    float t = -log(1. - (k == 0 ? azar1() : azar())) / st[c];
    rayQueryEXT q; rayQueryInitializeEXT(q, accelerationStructureEXT(T_.acel), gl_RayFlagsOpaqueEXT, 0x02, o, 0., d, t); while (rayQueryProceedEXT(q)) {}
    if (rayQueryGetIntersectionTypeEXT(q, true) != gl_RayQueryCommittedIntersectionNoneEXT) {
      t = rayQueryGetIntersectionTEXT(q, true); vec3 tr = exp(-st * t); w *= tr / max(dot(pr, tr), 1e-20);
      T *= w; salida_paseo(q, d, fino, p, ng, ns, lisa);
      if (CON_FOTONES && pc.fotones != 0ul) { float area; g_celda_salida = celda_foton(q, area); }
      return true;
    }
    vec3 tr = exp(-st * t); w *= ss * tr / max(dot(pr, st * tr), 1e-20); o += d * t;
    float z = 1. - 2. * azar(), r = sqrt(max(0., 1. - z * z)), f = 2. * PI * azar(); d = vec3(r * cos(f), r * sin(f), z);
    if (k > 12) { float r1 = min(.98, max(w.x, max(w.y, w.z))); if (azar() > r1) return false; w /= r1; }
  }
  return false;
}
