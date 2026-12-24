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
struct Capas { vec3 dif, f0, fd, mas; float a, ac, bz, pd, ps, pc, pt; Pelusa pelo; };
Capas capas(Sup s, float co) {
  Capas c; c.a = max(s.rug * s.rug, 1e-3); c.ac = max(s.barniz_rug * s.barniz_rug, 1e-3); c.bz = s.barniz;
  float r = (s.ior - 1.) / (s.ior + 1.); c.fd = vec3(r * r); c.f0 = mix(c.fd, s.base, s.metal); c.dif = s.base * (1. - s.metal); if (CON_SUELO && s.f0.x >= 0.) { c.f0 = s.f0; c.fd = s.f0; }
  float fa = falta(co, s.rug); c.mas = 1. + c.f0 * fa / (1. - fa);
  // el reflejo guarda siempre un mínimo de reparto: en un material negro del todo saldrían pesos disparatados
  float wc = c.bz * schlick(vec3(.04), co).x, ws = max(lum(schlick(c.f0, co)), 1e-3) * (1. - wc), wd = lum(c.dif) * (1. - wc);
  float t = max(wc + ws + wd, 1e-6), k = 1.; c.pt = 0.;
  if (CON_TELA) { c.pelo = pelusa(s.tela, s.tela_rug, co); c.pt = lum(c.pelo.color); c.pt /= max(c.pt + c.pelo.resto * t, 1e-6); k = 1. - c.pt; }
  c.pc = k * wc / t; c.ps = k * ws / t; c.pd = k * wd / t; return c;
}
// El difuso es la parte no metálica del material: el reflejo que le quita luz es el de un dieléctrico (`fd`), no el de la
// mezcla con el metal. Con metal a medias, como en glTF, sale la mezcla de un dieléctrico y un metal completos.
// Devuelve color*coseno; `pd` queda con la probabilidad de haber elegido esa dirección
vec3 evalua(Capas c, vec3 o, vec3 i, float sin_difuso, out float pdf) {
  pdf = 0.; if (i.z <= 0. || o.z <= 0.) return vec3(0.);
  vec3 h = normalize(o + i); float oh = max(dot(o, h), 0.);
  float lo = lam(o.z, c.a), D = D_ggx(h.z, c.a), G2 = 1. / (1. + lo + lam(i.z, c.a));
  vec3 F = schlick(c.f0, oh); float Fc = 0., bar = 0.;
  if (c.bz > 0.) {
    float lc = lam(o.z, c.ac), Dc = D_ggx(h.z, c.ac); Fc = c.bz * schlick(vec3(.04), oh).x;
    bar = Fc * Dc / (4. * o.z * (1. + lc + lam(i.z, c.ac))); pdf += c.pc * Dc / ((1. + lc) * 4. * o.z);
  }
  pdf += c.ps * D / ((1. + lo) * 4. * o.z) + c.pd * i.z / PI;
  vec3 f = vec3(bar) + (1. - Fc) * (F * c.mas * D * G2 / (4. * o.z) + c.dif * (1. - schlick(c.fd, oh)) * (1. - sin_difuso) * i.z / PI);
  if (CON_TELA && c.pt > 0.) { float r = peina(c.pelo, o, i); f = f * c.pelo.resto + c.pelo.color * r; pdf += c.pt * r; }
  return f;
}
