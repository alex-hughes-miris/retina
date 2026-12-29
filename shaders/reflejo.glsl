// Cómo devuelve la luz una superficie: difuso, reflejo y barniz.
float fresnel(float c, float e) {  // e = n_salida / n_entrada
  float g2 = e * e - 1. + c * c; if (g2 < 0.) return 1.;
  float g = sqrt(g2), a = (g - c) / (g + c), b = (c * (g + c) - 1.) / (c * (g - c) + 1.);
  return .5 * a * a * (1. + b * b);
}
vec3 schlick(vec3 f0, float c) { float k = 1. - c; float k2 = k * k; return f0 + (1. - f0) * k2 * k2 * k; }
float D_ggx(float nh, float a) { float a2 = a * a, d = nh * nh * (a2 - 1.) + 1.; return a2 / (PI * d * d); }
float lam(float c, float a) { float c2 = c * c; return .5 * (sqrt(1. + a * a * (1. - c2) / max(c2, 1e-8)) - 1.); }
vec3 microcara(vec3 wo, float a, vec2 u) {  // normales visibles (Heitz 2018 / Dupuy 2023)
  vec3 v = normalize(vec3(a * wo.xy, wo.z)); float f = 2. * PI * u.x, z = (1. - u.y) * (1. + v.z) - v.z, r = sqrt(clamp(1. - z * z, 0., 1.));
  vec3 h = vec3(r * cos(f), r * sin(f), z) + v; return normalize(vec3(a * h.xy, max(0., h.z)));
}

// Luz que se pierde al no seguir los rebotes entre microcaras (ajuste numérico, error máximo del 5 %)
float falta(float m, float r) { return clamp(r * r * ((4.5484 + m * (-14.7372 + m * (-4.3544 + m * (36.6339 + m * -22.3166)))) + r * ((-18.5726 + m * (95.4703 + m * (-94.5762 + m * (-25.8431 + m * 43.7039)))) + r * ((24.7141 + m * (-149.6453 + m * (215.8791 + m * (-71.4378 + m * -16.4274)))) + r * (-10.6595 + m * (71.2991 + m * (-121.4040 + m * (64.9681 + m * -6.5566))))))), 0., .7); }
// Ajustes de las integrales de GGX de pruebas/horno.py. u resuelve el cambio
// rápido a ras de superficie cuando el coseno es del orden de la rugosidad al cuadrado.
float energia_ggx(float r, float u) {
  float r2 = r*r, u2 = u*u;
  float p0 = 0.24321751 + u2*(0.80410446 + u*(-2.5893523 + u*1.5412265));
  float p1 = u2*(3.7876707 + u*(-8.7397552 + u*4.9967844));
  float p2 = -2.3319132 + u*(-3.234179 + u*(11.161163 + u*-6.0677389));
  float p3 = 12.167949 + u*-7.5224052;
  float p = p0 + r*(p1 + r*(p2 + r*(p3 + r*(-13.806341 + r*(7.4890079 + u*6.5576881)))));
  float q = 1. + 1.0776793*u2*u2*u2 + 3.4829511*r2*r2*r*u;
  return 1. - clamp(u*p/q, 0., .7);
}

// Media de (F - F0)/(1 - F0) con normales visibles. Las salidas bajo la
// superficie valen cero. El enmascaramiento se aplica aparte en energia_ggx.
float fresnel_medio(float x, float v, float t) {
  float t2 = t*t, t3 = t2*t, x2 = x*x;
  float p0 = 0.26262771 + t*(-16.103803 + t2*(142.84719 + t*(-202.35668 + t2*79.059439)))
           + v*(-6.7420953 + t*(13.219255 + t3*-29.807385) + v*(15.857637
           + v*(-20.517787 + v*(14.790275 + t2*-24.997532 + v*t*11.966026))));
  float p1 = t*(88.193735 + t*(-71.799007 + t*-95.925346)) + v*(62.91119 + v*(-37.975888 + v*v*v*-30.354891));
  float p2 = t3*191.76922 + v*(-63.32686 + v*(78.30631 + v*67.005871));
  float p = p0 + x*(p1 + x*(p2 + x*(120.43933 + x2*-62.177787)));
  float q = 1. + x2*(v*(12.543168*t + 75.909789*v) + x*(27.983789 + 63.738071*t + 32.700414*x));
  return clamp(x2*p/q, 0., 1.);
}

// La media de energia_ggx en todas las direcciones.
float media_ggx(float r) {
  float a = r*r;
  return 1. / (1. + a*a*(4.9632424 + r*(-9.1404337 + r*(8.3568218 + r*-2.7366586))));
}

// Principled neutro de Cycles 5.3.1. La primera componente es el albedo
// direccional de la capa. La segunda compensa los rebotes entre microcaras.
vec2 capa_dielectrica(float r, float m, float eta, float t) {
  float a = r*r, v = m + a, u = m/(v + .0001);
  float x = 1. - sqrt(v/(v + sqrt(t)*(1.-t)*(1.-t) + .0001));
  float E = energia_ggx(r, u);
  float S = fresnel_medio(x, 1. - u, t);
  float media = media_ggx(r);
  float f0 = t*t, f = max(f0, (eta - 1.) / (4.08567 + 1.00071*eta));
  float multiple = f*media / (1. - f*(1. - media));
  float total = E + (1. - E)*multiple;
  return vec2(mix(f0, 1., S)*total, total/E);
}

// Pelusilla de las telas: un coseno deformado (Zeltner, Burley y Chiang 2022, el «microfiber» de Blender),
// con los ajustes de MaterialX. `luz` es la parte de la luz que devuelve y `a`, `b`, la deformación.
struct Pelusa { vec3 color; float a, b, resto; };
Pelusa pelusa(vec3 color, float y, float x) {
  y = clamp(y, .01, 1.); Pelusa p;
  float s = y * (.0206607 + 1.58491 * y) / (.0379424 + y * (1.32227 + y)), m = y * (-.193854 + y * (-1.14885 + y * (1.7932 - .95943 * y * y))) / (.046391 + y);
  float o = y * (.000654023 + (-.0207818 + .119681 * y) * y) / (1.26264 + y * (-1.92021 + y)), z = (x - m) / s, luz = exp(-.5 * z * z) / (s * sqrt(2. * PI)) + o;
  p.a = max((2.58126 * x + .813703 * y) * y / (1. + .310327 * x * x + 2.60994 * x * y), 1e-4);
  p.b = sqrt(max(1. - x, 0.)) * (y - 1.) * y * y * y / (2.54053e-5 + 1.71228 * x - 1.71506 * x * y + 1.34174 * y * y);
  p.color = color * luz; p.resto = 1. - max(p.color.x, max(p.color.y, p.color.z)); return p;
}
// Reparto en la dirección `i` con el rayo llegando por `o`: ya lleva el coseno y suma 1
float peina(Pelusa p, vec3 o, vec3 i) {
  float l = length(o.xy); vec2 t = l > 1e-6 ? o.xy / l : vec2(1., 0.); vec3 w = vec3(dot(t, i.xy), t.x * i.y - t.y * i.x, i.z);
  vec3 q = vec3(p.a * w.x + p.b * w.z, p.a * w.y, w.z); float r = p.a / dot(q, q); return max(w.z, 0.) / PI * r * r;
}
vec3 toma_pelusa(Pelusa p, vec3 o, vec2 u) {
  float l = length(o.xy); vec2 t = l > 1e-6 ? o.xy / l : vec2(1., 0.); vec3 c = coseno(u), w = normalize(vec3(c.x - c.z * p.b, c.y, c.z * p.a));
  return vec3(t * w.x + vec2(-t.y, t.x) * w.y, w.z);
}
// Superficie opaca en su sistema local (n = z): pelusa + barniz + reflejo + difuso
struct Capas { vec3 lisa, espejo, barniz; vec3 dif, f0, fd, mas; float a, ac, bz, pd, ps, pc, pt; Pelusa pelo; vec3 pasa; float ph, eta, albedo, albedo_barniz, mas_barniz, llano; };   // pasa: color de la luz que cruza una lámina; ph: con qué frecuencia se sigue; llano: parte del reflejo que se sortea como si fuera mate
// `co` es el coseno de quien mira con la normal del reflejo y `cb`, con la del barniz
Capas capas(Sup s, float co, float cb) {
  Capas c; c.lisa = vec3(0., 0., 1.); c.espejo = c.barniz = c.lisa; c.a = max(s.rug * s.rug, 1e-3); c.ac = max(s.barniz_rug * s.barniz_rug, 1e-3); c.bz = CON_BARNIZ ? s.barniz : 0.;
  float r = (s.ior - 1.) / (s.ior + 1.); c.fd = vec3(r * r); c.f0 = mix(c.fd, s.base, s.metal); c.dif = s.base * (1. - s.metal); c.ph = 0.; if (CON_HOJA) { c.pasa = (s.marcas & M_HOJA_INDEPENDIENTE) != 0u ? s.hoja * s.radio : c.dif * s.hoja * s.radio; c.dif *= 1. - s.hoja; } if (CON_SUELO && s.f0.x >= 0.) { c.f0 = s.f0; c.fd = s.f0; }
  c.eta = 0.; c.albedo = 0.;
  // El reflejo cuenta también los rebotes entre microcaras (`mas`), que reparten la luz casi como algo mate. Sorteado solo con las
  // normales visibles, en un metal muy rugoso cada rebote pesa de 0 a 3, y en una sala de metal los pesos se multiplican. Con parte
  // de los rebotes por coseno, la varianza de uno baja de 0,96 a 0,11 con rugosidad 1. Por debajo de 0,55 no se gana nada.
  c.llano = CON_METAL_RUGOSO ? s.metal * .8 * smoothstep(.55, .9, s.rug) : 0.;
  c.mas_barniz = 1.; c.albedo_barniz = 0.;
  if (EXACTO && CON_BARNIZ && c.bz > 0.) { vec2 capa = capa_dielectrica(s.barniz_rug, cb, 1.5, .2); c.albedo_barniz = c.bz * capa.x; c.mas_barniz = capa.y; }
  float wc = !CON_BARNIZ ? 0. : EXACTO ? c.albedo_barniz : c.bz * schlick(vec3(.04), cb).x, ws, resto = 1.;
  if (s.metal == 0. && (EXACTO ? s.ior >= 1. : s.ior == 1.) && !(CON_SUELO && s.f0.x >= 0.)) {
    // A índice 1 no hay interfaz, ni siquiera de canto. Guardar ese índice
    // distingue el mate de un metal negro o de un brillo que no se sorteó.
    c.eta = s.ior;
    c.mas = vec3(1.);
    if (s.ior > 1.) {
      vec2 capa = capa_dielectrica(s.rug, co, s.ior, r);
      c.albedo = capa.x; c.mas = vec3(capa.y);
    }
    ws = c.albedo;
    resto = 1. - c.albedo;
  } else {
    float fa = falta(co, s.rug);
    vec3 varias = c.f0;
    if (s.metal > 0.) {
      // La luz que rebota varias veces entre las microcaras de un metal coge más color en cada rebote, como en Cycles.
      // Con un metal blanco, `varias` es 1 justo.
      float media = media_ggx(s.rug);
      vec3 f = c.f0 + (1. - c.f0) / 21.;
      varias = f * media / (1. - f + f * media);
      if (s.metal < 1. && !(CON_SUELO && s.f0.x >= 0.)) {
        // Con metal a medias cuenta cada parte por separado: la del metal entero y la del dieléctrico entero.
        vec3 fm = s.base + (1. - s.base) / 21., entero = fm * media / (1. - fm + fm * media);
        varias = (s.metal * s.base * entero + (1. - s.metal) * c.fd * c.fd) / max(c.f0, vec3(1e-6));
      }
    }
    c.mas = 1. + varias * fa / (1. - fa);
    ws = max(lum(schlick(c.f0, co)), 1e-3);
  }
  ws *= 1. - wc;
  float wd = lum(c.dif) * (1. - wc) * resto;
  float wh = CON_HOJA ? lum(c.pasa) * (1. - wc) * resto : 0.;
  float t = max(wc + ws + wd + wh, 1e-6), k = 1.; c.pt = 0.;
  if (CON_TELA) { c.pelo = pelusa(s.tela, s.tela_rug, co); c.pt = lum(c.pelo.color); c.pt /= max(c.pt + c.pelo.resto * t, 1e-6); k = 1. - c.pt; }
  c.pc = k * wc / t; c.ps = k * ws / t; c.pd = k * wd / t; if (CON_HOJA) c.ph = k * wh / t; return c;
}
// Lo que sobra de `e` después de elegir capa con él. Los tramos van en el orden en que los lee el trazador. El difuso empieza en
// `dentro`, porque lo de antes es la luz que entra en el material.
float sobrante_capa(Capas c, float e, float dentro) {
  float a = dentro, b = c.pd;
  if (e >= b) { a = b; b += c.ph; }       // el otro lado de una lámina
  if (e >= b) { a = b; b += c.ps; }       // reflejo
  if (e >= b) { a = b; b = 1. - c.pt; }   // barniz
  if (e >= b) { a = b; b = 1.; }          // pelusa
  return sobrante(e, a, b);
}
// Lo que el barniz quita a lo que tiene debajo. En Cycles depende de quien mira y de la normal del propio barniz.
float tapa_barniz(Capas c, float co) { return !CON_BARNIZ ? 0. : EXACTO ? c.albedo_barniz : c.bz * schlick(vec3(.04), co).x; }
// También lo usan la ruleta, las hojas y la dispersión bajo la piel.
vec3 reflejo_base(Capas c, float co) {
  if (c.eta > 0.) return vec3(c.albedo);
  return EXACTO && c.ps == 0. ? vec3(0.) : schlick(c.f0, co);
}
// Adaptación a la base local de bump_shadowing_term de Cycles 5.3.1 (bsdf.h).
// Copyright 2011-2022 Blender Foundation. Apache-2.0. Véase THIRD_PARTY.md.
// La Z local sigue el relieve. La normal lisa distingue una sombra
// rasante de la luz que llegaría por detrás de la cara opaca.
// El enmascaramiento GGX de Cycles solo suaviza la parte difusa.
float sombra_relieve(vec3 lisa, vec3 i) {
  float ci = dot(i, lisa);
  if (ci * lisa.z * i.z < 0.) return 0.;
  ci = abs(ci);
  if (ci >= 1. || abs(lisa.z) >= 1.) return 1.;
  if (ci < 1e-6) return 0.;
  float a2 = clamp(.125 * (1. / max(1e-20, lisa.z * lisa.z) - 1.), 0., 1.);
  return 2. / (1. + sqrt(1. + a2 * (1. / (ci * ci) - 1.)));
}

// Adaptación GLSL de ensure_valid_specular_reflection de Cycles 5.3.1 (bsdf_util.h).
// Copyright 2009-2010 Sony Pictures Imageworks Inc., et al. All Rights Reserved.
// Copyright 2011-2022 Blender Foundation. BSD-3-Clause. Véase THIRD_PARTY.md.
// Eleva solo el reflejo que saldría por debajo de la cara. En el plano
// que forman n y ng se resuelve dot(ng, reflect(-wo, n')) = umbral.
// n' conserva la componente tangencial positiva y longitud unitaria.
vec3 normal_espejo(vec3 n, vec3 ng, vec3 wo) {
  float z = dot(wo, ng), umbral = min(.01, .9 * z);
  if (dot(ng, reflect(-wo, n)) >= umbral) return n;
  vec3 u = n - dot(n, ng) * ng;
  if (dot(u, u) <= 1e-20) return ng;
  u = normalize(u);
  float x = dot(wo, u), a = x * x + z * z;
  if (a <= 1e-20) return ng;
  float b = a + z * umbral, c = z + umbral;
  float raiz = sqrt(max(0., b * b - a * c * c));
  float h = clamp(.5 * (x < 0. ? b + raiz : b - raiz) / a, 0., 1.);
  return u * sqrt(1. - h) + ng * sqrt(h);
}

// Devuelve color por coseno y la densidad de la mezcla de todos los lóbulos.
vec3 evalua_capas(Capas c, vec3 o, vec3 i, float sin_difuso, bool del_espejo, out float pdf) {
  pdf = 0.;
  // Al otro lado de una lámina solo llega lo difuso. Lo que se refleja al entrar no cruza.
  if (CON_HOJA && c.ph > 0. && i.z < 0. && o.z > 0.) { pdf = c.ph * -i.z / PI; return c.pasa * (1. - reflejo_base(c, o.z)) * (1. - tapa_barniz(c, o.z)) * -i.z / PI; }
  float oz = CON_RELIEVE_BLENDER ? dot(c.espejo, o) : o.z;
  float iz = CON_RELIEVE_BLENDER ? dot(c.espejo, i) : i.z;
  bool refleja = iz > 0. && oz > 0.;
  bool encima = i.z > 0. && o.z > 0., alumbra = CON_RELIEVE_BLENDER ? i.z > 0. : encima;
  float bo = CON_RELIEVE_BLENDER ? dot(c.barniz, o) : o.z, bi = CON_RELIEVE_BLENDER ? dot(c.barniz, i) : i.z;
  bool barniza = CON_BARNIZ && c.bz > 0. && (CON_RELIEVE_BLENDER ? bo > 0. && bi > 0. : encima);
  if (!alumbra && !refleja && !barniza) return vec3(0.);
  vec3 h = normalize(o + i); float oh = max(dot(o, h), 0.);
  float nh = CON_RELIEVE_BLENDER ? min(dot(c.espejo, h), 1.) : h.z;
  float lo = lam(oz, c.a), D = refleja ? D_ggx(nh, c.a) : 0.;
  float G2 = 1. / (1. + lo + lam(iz, c.a));
  // El reflejo usa la microcara. Al difuso le llega lo que deja pasar toda la capa.
  // El difuso es la parte no metálica del material: el reflejo que le quita luz es el de un dieléctrico (`fd`), no el de
  // la mezcla con el metal. Con metal a medias sale así la mezcla de un dieléctrico y un metal completos, como en Cycles.
  vec3 capa = reflejo_base(c, oh), sobre = c.eta > 0. || (EXACTO && c.ps == 0.) ? capa : schlick(c.fd, oh);
  vec3 F = EXACTO && c.eta > 1. ? max(c.f0, vec3(fresnel(min(oh, 1.), c.eta))) : capa;
  float Fc = EXACTO && CON_BARNIZ ? c.albedo_barniz : 0., bar = 0.;
  if (barniza) {
    float lc = lam(bo, c.ac), Dc = D_ggx(CON_RELIEVE_BLENDER ? min(dot(c.barniz, h), 1.) : h.z, c.ac), Fb = c.bz * (EXACTO ? max(.04, fresnel(min(oh, 1.), 1.5)) * c.mas_barniz : schlick(vec3(.04), oh).x);
    if (!EXACTO) Fc = Fb;
    bar = Fb * Dc / (4. * bo * (1. + lc + lam(bi, c.ac))); pdf += c.pc * Dc / ((1. + lc) * 4. * bo);
    if (CON_RELIEVE_BLENDER && dot(i, c.lisa) * dot(c.lisa, c.barniz) < 0.) bar = 0.;
  }
  float ci = alumbra ? i.z : 0.;
  float co = refleja ? oz : 1.;
  pdf += c.ps * D / ((1. + lo) * 4. * co) + c.pd * ci / PI;
  if (c.llano > 0. && refleja) pdf += c.ps * c.llano * (iz / PI - D / ((1. + lo) * 4. * co));
  if (CON_RELIEVE_BLENDER) {
    c.dif *= sombra_relieve(c.lisa, i);
    // Como en Cycles, la prueba del lado de la cara se aplica al evaluar
    // el brillo de otra dirección, no al rebote sorteado por el propio GGX.
    if (!del_espejo && dot(i, c.lisa) * dot(c.lisa, c.espejo) * iz < 0.) F = vec3(0.);
  }
  // `precise`: el controlador redondea igual esta suma en cada variante del trazador, y la imagen no cambia al adaptarlo.
  precise vec3 f = vec3(bar) + (1. - Fc) * (F * c.mas * D * G2 / (4. * co) + c.dif * (1. - sobre) * (1. - sin_difuso) * ci / PI);
#ifdef MTLX
  // Un programa de superficie de MaterialX da la respuesta. Las capas de Retina solo eligen por dónde se sigue (pdf).
  if (g_mtlx_prog != 0u) f = mtlx_evalua(o, i);
#endif
  if (CON_TELA && c.pt > 0.) { float r = peina(c.pelo, o, i); f = f * c.pelo.resto + c.pelo.color * r; pdf += c.pt * r; }
  return f;
}

// Si este rebote del reflejo se sortea por coseno. Deja `u` repartido otra vez entre 0 y 1. La densidad está en evalua_capas.
bool sortea_llano(Capas c, inout vec2 u) {
  if (c.llano <= 0.) return false;
  bool llano = u.x < c.llano; u.x = llano ? sobrante(u.x, 0., c.llano) : sobrante(u.x, c.llano, 1.);
  return llano;
}

vec3 evalua(Capas c, vec3 o, vec3 i, float sin_difuso, out float pdf) {
  return evalua_capas(c, o, i, sin_difuso, false, pdf);
}
