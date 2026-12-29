"""gen_retina.py <out folder> <file.mtlx>::<element path> ...
Turns MaterialX graphs into one GLSL file that Retina's tracer includes when it is compiled with -DMTLX.
Program k (counted from 0, in the order given) is called for materials whose RETINA_MATERIAL_PROGRAM is k + 1.
The node code is MaterialX's own (its Vulkan GLSL generator); this only rehosts it: uniforms become constants,
geometry inputs read Retina's hit record, image samplers read Retina's images.
Writes mtlx_gen.glsl and programs.json into the out folder."""
import sys, os, re, json
import MaterialX as mx
from MaterialX import PyMaterialXGenShader as gs, PyMaterialXGenGlsl as gg

ROOT = os.environ.get('MATERIALX_ROOT') or os.path.join(os.path.dirname(os.path.abspath(__file__)), 'MaterialX-1.39.3')   # a MaterialX 1.39.3 source tree

# Vertex data of MaterialX's generated shader -> expression over Retina's Golpe `g`.
GEOMETRY = {
    'positionObject': 'g.pr',
    'positionWorld': 'g.p',
    'normalWorld': 'g.ns',
    'normalObject': 'normalize(g.ns * g.o2w)',
    'tangentWorld': 'mx_retina_tangent(g, false)',
    'bitangentWorld': 'mx_retina_tangent(g, true)',
    'tangentObject': 'normalize(inverse(g.o2w) * mx_retina_tangent(g, false))',
    'bitangentObject': 'normalize(inverse(g.o2w) * mx_retina_tangent(g, true))',
    'texcoord_0': 'g.tex',
}
GLSL_TYPE = {'float': 'float', 'integer': 'int', 'boolean': 'bool', 'color3': 'vec3', 'color4': 'vec4', 'vector2': 'vec2',
             'vector3': 'vec3', 'vector4': 'vec4', 'matrix33': 'mat3', 'matrix44': 'mat4', 'string': 'int'}
GEOMETRY_TYPE = {n: ('vec2' if n == 'texcoord_0' else 'vec3') for n in GEOMETRY}
CLOSURE_ZERO = {'EDF': 'EDF(0.0)', 'BSDF': 'BSDF(vec3(0.0), vec3(1.0))', 'VDF': 'BSDF(vec3(0.0), vec3(1.0))'}   # unconnected closure inputs
SUPPLIED = {'u_viewPosition', 'u_numActiveLightSources', 'u_lightData', 'u_refractionTwoSided',
            'u_worldMatrix', 'u_worldInverseMatrix', 'u_worldTransposeMatrix', 'u_worldInverseTransposeMatrix'}
ADDRESS = {'periodic': 0, 'mirror': 2, 'clamp': 1, 'constant': 1}   # Retina: 0 repeats, 2 mirrors, others clamp
MAP_SLOTS = ['metal_rugosidad']   # the one slot whose texels Retina keeps as stored; more images need their own table


class Unsupported(Exception): pass


def split_items(src):
    """Top-level declarations of a GLSL source, in order. Comments stay attached to what follows them."""
    items, i, n, start, depth = [], 0, len(src), 0, 0
    def emit(end):
        nonlocal start
        t = src[start:end].strip('\n')
        if t.strip(): items.append(t)
        start = end
    while i < n:
        c = src[i]
        if src.startswith('//', i):
            i = src.find('\n', i); i = n if i < 0 else i; continue
        if src.startswith('/*', i):
            i = src.find('*/', i) + 2; continue
        if c == '#' and depth == 0 and src[start:i].strip() == '' or (c == '#' and depth == 0 and src[:i].rstrip(' \t').endswith('\n')):
            j = i
            while True:
                e = src.find('\n', j); e = n if e < 0 else e
                if src[e - 1] != '\\': break
                j = e + 1
            if src[start:i].strip() and not re.sub(r'//[^\n]*|/\*.*?\*/', '', src[start:i], flags=re.S).strip():
                pass   # comments before a directive stay with it
            elif src[start:i].strip():
                emit(i)
            i = e; emit(i); continue
        if c in '{(': depth += 1
        elif c in '})':
            depth -= 1
            if c == '}' and depth == 0:
                j = i + 1
                while j < n and src[j] in ' \t\r\n': j += 1
                if j >= n or src[j] != ';':
                    i += 1; emit(i); continue
        elif c == ';' and depth == 0:
            i += 1; emit(i); continue
        i += 1
    emit(n)
    return items


STRIPPED = {'INDIRECT': 0, 'TRANSMISSION': 0}


def strip_environment(text):
    """Removes the blocks of a generated surface that gather environment light and environment refraction. Retina traces
    those rays itself, and the blocks would only add zero (the environment functions return zero here) at a large compile cost.
    MX_KEEP names the kinds to leave in place (INDIRECT, TRANSMISSION, separated by commas)."""
    keep = [k for k in os.environ.get('MX_KEEP', '').split(',') if k]
    if 'TRANSMISSION' not in keep:
        # This one is not a scope of its own: it runs from its comment to the line that adds its response.
        text, n = re.subn(r'[ \t]*// Calculate the BSDF transmission for viewing direction\n.*?\w+\.color \+= \w+\.response;\n', '', text, flags=re.S)
        STRIPPED['TRANSMISSION'] += n
    kinds = '|'.join(k for k in STRIPPED if k not in keep and k != 'TRANSMISSION')
    if not kinds: return text
    at = 0
    while True:
        m = re.compile(r'\{\s*ClosureData closureData = ClosureData\(CLOSURE_TYPE_(' + kinds + r')\b').search(text, at)
        if not m: return text
        depth, i = 0, m.start()
        while True:
            if text[i] == '{': depth += 1
            elif text[i] == '}':
                depth -= 1
                if depth == 0: break
            i += 1
        STRIPPED[m.group(1)] += 1
        text = text[:m.start()] + text[i + 1:]
        at = m.start()


def bare(item):
    return re.sub(r'//[^\n]*|/\*.*?\*/', '', item, flags=re.S).strip()


def literal(glsl_type, value):
    if value is None: return f'{glsl_type}(0)'
    v = value.getValueString()
    if glsl_type == 'bool': return 'true' if v.lower() == 'true' else 'false'
    if glsl_type == 'int':
        try: return str(int(v))
        except ValueError: return '0'   # a string input (a space, a property name): MaterialX reads it when it generates, the code does not
    parts = [repr(float(p)) for p in v.split(',')]
    return f'{glsl_type}({", ".join(parts)})'


UV_NAMES = [n for n in os.environ.get('MX_UV', 'st').split(',') if n]   # the primvars that are Retina's texture coordinates
BAKE = bool(os.environ.get('MX_BAKE'))   # inputs as constants in the code: fastest to draw, and a new shader for every change of a value
COUNT = {'float': 1, 'int': 1, 'bool': 1, 'vec2': 2, 'vec3': 3, 'vec4': 4, 'mat3': 9, 'mat4': 16}


def numbers(glsl_type, value):
    """The floats that carry a value in a material's block, or None for one that cannot change there."""
    if value is None: return [0.] * COUNT[glsl_type]
    v = value.getValueString()
    if glsl_type == 'bool': return [1. if v.lower() == 'true' else 0.]
    try: parts = [float(p) for p in v.split(',')]
    except ValueError: return None
    return parts if len(parts) == COUNT[glsl_type] else None


def read(glsl_type, at):
    """The expression that reads a value of that type from the block of the material, from float `at` on."""
    f = [f'mx_f({at + j}u)' for j in range(COUNT[glsl_type])]
    if glsl_type == 'float': return f[0]
    if glsl_type == 'int': return f'int({f[0]})'
    if glsl_type == 'bool': return f'({f[0]} != 0.)'
    return f'{glsl_type}({", ".join(f)})'


def main():
    out = sys.argv[1]; os.makedirs(out, exist_ok=True)
    search = mx.FileSearchPath(ROOT) if os.path.isdir(ROOT) else mx.getDefaultDataSearchPath()   # else the libraries that come with the Python module
    stdlib = mx.createDocument(); mx.loadLibraries(mx.getDefaultDataLibraryFolders(), search, stdlib)
    gen = gg.VkShaderGenerator.create(); ctx = gs.GenContext(gen); ctx.registerSourceCodeSearchPath(search)
    cms = gs.DefaultColorManagementSystem.create(gen.getTarget()); cms.loadLibrary(stdlib); gen.setColorManagementSystem(cms)
    # Values that carry a unit are converted to the scene's: metres, unless MX_DISTANCE_UNIT says otherwise.
    units = gs.UnitSystem.create(gen.getTarget()); registry = mx.UnitConverterRegistry.create()
    for kind in ('distance', 'angle'):
        unit_type = stdlib.getUnitTypeDef(kind); registry.addUnitConverter(unit_type, mx.LinearUnitConverter.create(unit_type))
    units.loadLibrary(stdlib); units.setUnitConverterRegistry(registry); gen.setUnitSystem(units)
    ctx.getOptions().targetColorSpaceOverride = 'lin_rec709'
    ctx.getOptions().targetDistanceUnit = os.environ.get('MX_DISTANCE_UNIT', 'meter')
    # Surface shaders: one light whose direction Retina sets, no environment. The generated code is then f(V, L) cos + emission.
    ctx_surface = gs.GenContext(gen); ctx_surface.registerSourceCodeSearchPath(search)
    ctx_surface.getOptions().targetColorSpaceOverride = 'lin_rec709'
    ctx_surface.getOptions().targetDistanceUnit = os.environ.get('MX_DISTANCE_UNIT', 'meter')
    ctx_surface.getOptions().hwSpecularEnvironmentMethod = gs.HwSpecularEnvironmentMethod.SPECULAR_ENVIRONMENT_NONE
    ctx_surface.getOptions().hwMaxActiveLightSources = 1
    shared, seen, macros, programs, bodies, kinds = [], set(), [], [], [], []
    specs = sys.argv[2:]; geomprops = {}
    if specs and specs[0].startswith('@'): specs = open(specs[0][1:]).read().split()
    for k, spec in enumerate(specs):
      path, element = spec.split('::')
      try:
          doc = mx.createDocument(); mx.readFromXmlFile(doc, path, search); doc.importLibrary(stdlib)
          elem = doc.getDescendant(element)
          if elem is None: raise Unsupported(f'{spec}: no such element')
          surface = elem.getType() in ('surfaceshader', 'material')
          if not surface and elem.getType() not in GLSL_TYPE: raise Unsupported(f'{spec}: output of type {elem.getType()}; only patterns and surface shaders so far')
          shader = gen.generate(f'p{k}', elem, ctx_surface if surface else ctx)
          src = shader.getSourceCode('pixel').replace('\r\n', '\n')
          stage = shader.getStage('pixel')
          needs = ['derivatives'] if re.search(r'\b(dFdx|dFdy|fwidth)\s*\(', src) else []
          consts, samplers, private, inputs, defaults = [], [], [], [], []
          blocks = stage.getUniformBlocks()
          for bname in blocks:
              b = blocks[bname]
              for j in range(b.size()):
                  u = b[j]; t = u.getType().getName()
                  if t == 'filename':
                      samplers.append({'name': u.getVariable(), 'file': u.getValue().getValueString() if u.getValue() else '', 'path': u.getPath()})
                      continue
                  if bname != 'PublicUniforms': private.append(u.getVariable()); continue
                  if t in CLOSURE_ZERO: consts.append(f'  const {t} {u.getVariable()} = {CLOSURE_ZERO[t]};'); continue
                  glsl = GLSL_TYPE[t]
                  values = None if BAKE else numbers(glsl, u.getValue())
                  if values is None:      # baked in, or a string that only MaterialX's generator reads
                      consts.append(f'  const {glsl} {u.getVariable()} = {literal(glsl, u.getValue())};'); continue
                  inputs.append({'name': u.getVariable(), 'path': u.getPath(), 'type': t, 'offset': len(defaults), 'size': len(values)})
                  consts.append(f'  {glsl} {u.getVariable()} = {read(glsl, len(defaults))};')
                  defaults += values
          vd = stage.getInputBlock('VertexData'); geometry = []; used = []
          for j in range(vd.size()):
              name = vd[j].getVariable(); glsl = GLSL_TYPE[vd[j].getType().getName()]
              if name.startswith('i_geomprop_'):
                  # A named value of the geometry. Retina carries one set of texture coordinates, under the names in MX_UV; any other
                  # name is a value the geometry does not have, and the node then gives its default. programs.json says which was which.
                  prop = name[11:]
                  if geomprops.setdefault(name, glsl) != glsl: raise Unsupported(f'{spec}: geometry value {prop} is read as two types')
                  if glsl == 'vec2' and prop in UV_NAMES: value = 'g.tex'
                  else:
                      node = next((n for n in doc.traverseTree() if n.getCategory() == 'geompropvalue' and n.getInputValue('geomprop') == prop), None)
                      given = node.getInput('default') if node is not None else None; value = literal(glsl, given.getValue() if given is not None else None)
                  geometry.append(f'  vd.{name} = {value};'); used.append({'name': prop, 'type': vd[j].getType().getName(), 'supplied': value == 'g.tex'}); continue
              if name not in GEOMETRY: raise Unsupported(f'{spec}: needs geometry input {name}, which Retina does not supply yet')
              if GEOMETRY_TYPE[name] != glsl: raise Unsupported(f'{spec}: {name} is {glsl} here')
          body = None; result = None; mine = []; my_macros = []
          for item in split_items(src):
              b = bare(item)
              if b.startswith('#version') or b.startswith('#pragma'): continue
              if re.match(r'layout\s*\(', b):
                  m = re.search(r'\bout\s+(\w+)\s+(\w+)\s*;', b)
                  if m: result = (m.group(1), m.group(2))
                  continue
              if re.match(r'void\s+main\s*\(\s*\)', b):
                  body = b[b.index('{') + 1:b.rindex('}')]; continue
              if re.match(r'(int\s+numActiveLightSources|void\s+sampleLightSource)\s*\(', b): continue   # Retina's own, below
              key = re.sub(r'\s+', ' ', b)
              if key in seen: continue
              m = re.match(r'#define\s+(\w+)', b)
              if m: my_macros.append(m.group(1))
              mine.append((key, item))
          if body is None or result is None: raise Unsupported(f'{spec}: generated shader has no main or no output')
          if BAKE and len(samplers) > len(MAP_SLOTS): raise Unsupported(f'{spec}: {len(samplers)} images; with baked inputs a material carries {len(MAP_SLOTS)}')
          tex = []
          for j, s in enumerate(samplers):
              node = doc.getDescendant(s['path'].rsplit('/', 1)[0]) if s['path'] else None
              mode = lambda inp: ADDRESS.get(node.getInputValue(inp) if node is not None and node.getInputValue(inp) else 'periodic', 0)
              bordes = mode('uaddressmode') | (mode('vaddressmode') << 2)
              s['bordes'] = bordes
              if BAKE: s['slot'] = MAP_SLOTS[j]; tex.append(f'  MxTex {s["name"]} = MxTex(mapas_de(g.mat).{MAP_SLOTS[j]}, {bordes}u);')
              else: s['index'] = j; tex.append(f'  MxTex {s["name"]} = MxTex(mx_img({j}u), {bordes}u);')
          if not BAKE:      # in a material's block the images come first, two words each
              consts = [re.sub(r'mx_f\((\d+)u\)', lambda m: 'mx_f(%du)' % (int(m.group(1)) + 2 * len(samplers)), c) for c in consts]
          for name in private:
              if name not in SUPPLIED and len(re.findall(r'\b%s\b' % re.escape(name), src)) > 1: raise Unsupported(f'{spec}: needs {name}, which Retina does not supply yet')
          for key, item in mine:      # only a program that is accepted adds its declarations
              if key not in seen: seen.add(key); shared.append(item)
          macros += my_macros
          fn = [f'// Program {k}: {os.path.basename(path)} {element}', f'vec4 mtlx_p{k}(Golpe g) {{'] + geometry + consts + tex
          fn += [f'  {result[0]} {result[1]};', body.strip('\n'), f'  return vec4({result[1]});' if result[0] == 'vec4' else f'  return {result[1]};', '}']
          bodies.append('\n'.join(fn)); kinds.append('surface' if surface else 'pattern')
          programs.append({'kind': 'surface' if surface else 'pattern', 'program': k + 1, 'file': path, 'element': element, 'type': elem.getType(), 'images': samplers, 'needs': needs,
                           'inputs': inputs, 'defaults': defaults, 'geomprops': used})
      except Exception as e:
        reason = str(e).split('\n')[0][:200]
        bodies.append(f'// Program {k}: {os.path.basename(path)} {element}: not generated ({reason})\nvec4 mtlx_p{k}(Golpe g) {{ return vec4(1., 0., 1., 1.); }}'); kinds.append('none')
        programs.append({'program': k + 1, 'file': path, 'element': element, 'skipped': reason, 'error': type(e).__name__})
    text = ['// Generated by gen_retina.py from MaterialX %s. Do not edit.' % mx.getVersionString(),
            'struct MxTex { uint64_t dir; uint bordes; };',
            '// The inputs of the program of the material that was hit: its images (two words each), then its numbers.',
            'layout(buffer_reference, scalar, buffer_reference_align = 4) readonly buffer MxDatos { uint d[]; };',
            'uint64_t g_mx_dat = 0ul;',
            'float mx_f(uint k) { return g_mx_dat == 0ul ? 0. : uintBitsToFloat(MxDatos(g_mx_dat).d[k]); }',
            'uint64_t mx_img(uint j) { return g_mx_dat == 0ul ? 0ul : (uint64_t(MxDatos(g_mx_dat).d[2u * j + 1u]) << 32) | uint64_t(MxDatos(g_mx_dat).d[2u * j]); }',
            '// Tangent along u (or v) from the triangle edges and their UV steps, made perpendicular to the shading normal.',
            'vec3 mx_retina_tangent(Golpe g, bool v) {',
            '  float det = g.dt1.x * g.dt2.y - g.dt2.x * g.dt1.y;',
            '  vec3 t = v ? g.e2 * g.dt1.x - g.e1 * g.dt2.x : g.e1 * g.dt2.y - g.e2 * g.dt1.y;',
            '  t = (det < 0. ? -t : t); t -= g.ns * dot(t, g.ns);',
            '  return dot(t, t) > 0. ? normalize(t) : vec3(0.);', '}',
            '// What MaterialX calls the vertex data, filled from the hit before a program runs. Its node graphs read it as a global.',
            '// What a MaterialX surface shader reads from its renderer: where the eye is and how many lights there are.',
            'vec3 u_viewPosition; int u_numActiveLightSources = 0; const bool u_refractionTwoSided = false;',
            '// Object to world of the instance that was hit, for the nodes that change space.',
            'mat4 u_worldMatrix, u_worldInverseMatrix, u_worldTransposeMatrix, u_worldInverseTransposeMatrix;',
            'vec3 g_mtlx_L; mat3 g_mtlx_B; vec3 g_mtlx_emision; uint g_mtlx_prog = 0u; Golpe g_mtlx_g;',
            'struct MxVd { ' + ' '.join(f'{GEOMETRY_TYPE[n]} {n};' for n in GEOMETRY) + ''.join(f' {t} {n};' for n, t in geomprops.items()) + ' };', 'MxVd vd;',
            '// Texels as stored, filtered at the base level; the colour transform is MaterialX code that runs after, as in the reference.',
            'vec4 mx_retina_texture(MxTex t, vec2 uv) { return t.dir == 0ul ? vec4(0.) : vec4(muestra(t.dir, t.bordes, uv, vec2(0.), false), 1.); }', 'vec4 mx_retina_textureLod(MxTex t, vec2 uv, float lod) { return mx_retina_texture(t, uv); }',
            'ivec2 mx_retina_size(MxTex t) { return CON_IMAGENES_VK ? ivec2(uint(t.dir >> 48), uint(t.dir >> 32) & 65535u) : ivec2(Uints(t.dir).d[0], Uints(t.dir).d[1]); }',
            '// An image node: address modes are MaterialX\'s (0 constant, 1 clamp, 2 periodic, 3 mirror). Outside a constant edge, or with no image, the default.',
            '// The coordinate is folded here so that a repeating lookup reads the right texels, whichever way Retina holds its images.',
            'float mx_retina_eje(float t, int m, int n) {',
            '  if (m == 2) return t;',
            '  if (m == 3) t = 1. - abs(2. * fract(.5 * t) - 1.);',
            '  float h = .5 / float(n); return clamp(t, h, 1. - h);', '}',
            'vec4 mx_retina_image(MxTex t, vec2 uv, int ua, int va, vec4 d) {',
            '  if (t.dir == 0ul || (ua == 0 && (uv.x < 0. || uv.x > 1.)) || (va == 0 && (uv.y < 0. || uv.y > 1.))) return d;',
            '  ivec2 n = mx_retina_size(t); uv = vec2(mx_retina_eje(uv.x, ua, n.x), mx_retina_eje(uv.y, va, n.y));',
            '  return CON_IMAGENES_VK ? nativa(t.dir, uv, 0.) : vec4(muestra(t.dir, 0u, uv, vec2(0.), false), 1.);', '}',
            'ivec2 mx_retina_textureSize(MxTex t, int lod) { return t.dir == 0ul ? ivec2(1) : max(mx_retina_size(t) >> lod, ivec2(1)); }',
            '// A path tracer has no screen-space derivatives. These stand in until the hit record carries the footprint of each input.',
            'float mx_retina_dFdx(float x) { return 0.; } vec2 mx_retina_dFdx(vec2 x) { return vec2(0.); } vec3 mx_retina_dFdx(vec3 x) { return vec3(0.); }',
            'float mx_retina_dFdy(float x) { return 0.; } vec2 mx_retina_dFdy(vec2 x) { return vec2(0.); } vec3 mx_retina_dFdy(vec3 x) { return vec3(0.); }',
            '// The specification defines round as floor(in + 0.5). GLSL leaves the direction at one half to the driver.',
            'float mx_retina_round(float x) { return floor(x + .5); } vec2 mx_retina_round(vec2 x) { return floor(x + .5); } vec3 mx_retina_round(vec3 x) { return floor(x + .5); } vec4 mx_retina_round(vec4 x) { return floor(x + .5); }',
            'float mx_retina_fwidth(float x) { return 0.; } vec2 mx_retina_fwidth(vec2 x) { return vec2(0.); } vec3 mx_retina_fwidth(vec3 x) { return vec3(0.); }', '']
    lights = ['// The one light of a surface shader is the direction Retina asks about, with radiance 1.',
              'LightData u_lightData[1];',
              'int numActiveLightSources() { return u_numActiveLightSources; }',
              'void sampleLightSource(LightData light, vec3 position, out lightshader result) { result.intensity = vec3(1.); result.direction = g_mtlx_L; }']
    for j, item in enumerate(shared):      # right after the type they need, before any node graph that loops over lights
        if bare(item).startswith('struct LightData'): shared[j] = item + '\n\n' + '\n'.join(lights); break
    joined = '\n\n'.join(shared)
    joined = strip_environment(joined)
    joined = re.sub(r'\bsampler2D\b', 'MxTex', joined)
    joined = re.sub(r'\b(texture|textureLod|textureSize)\s*\(', r'mx_retina_\1(', joined)
    joined = re.sub(r'\b(dFdx|dFdy|fwidth)\s*\(', r'mx_retina_\1(', joined)
    joined = re.sub(r'\bround\s*\(', 'mx_retina_round(', joined)
    # The image nodes get their address modes and default colour as arguments, which the renderer of MaterialX's own GLSL
    # applies as sampler state. Here the lookup itself applies them.
    def image_node(m):
        kind = re.search(r'\b(float|vec2|vec3|vec4)\s+defaultval\b', m.group(0)).group(1)
        d = {'float': 'vec4(defaultval)', 'vec2': 'vec4(defaultval, 0., 1.)', 'vec3': 'vec4(defaultval, 1.)', 'vec4': 'defaultval'}[kind]
        return m.group(0).replace('mx_retina_texture(tex_sampler, uv)', f'mx_retina_image(tex_sampler, uv, uaddressmode, vaddressmode, {d})')
    joined = re.sub(r'void mx_image_\w+\([^)]*\)\s*\{[^}]*\}', image_node, joined)
    text += [joined, '']
    # A surface program that ends in one call of a surface node (standard_surface and the like) is split there: the program
    # only fills that call's arguments, once per hit, and the call itself is shared by every program that uses the node.
    # The driver compiles a copy of the response code at each place the tracer asks for it, so this keeps that cost per
    # node type and not per material. Other surface programs (their own closure graphs) are evaluated whole.
    PLAIN = {'float', 'int', 'bool', 'vec2', 'vec3', 'vec4', 'mat3', 'mat4'}
    signatures = {}
    for item in shared:
        m = re.match(r'void\s+(\w+)\s*\(([^)]*)\)', bare(item))
        if m: signatures[m.group(1)] = [q.strip() for q in m.group(2).split(',')]
    def arguments(s):
        parts, depth, start = [], 0, 0
        for i, c in enumerate(s):
            if c == '(': depth += 1
            elif c == ')': depth -= 1
            elif c == ',' and depth == 0: parts.append(s[start:i].strip()); start = i + 1
        return parts + [s[start:].strip()]
    types, type_of, nodes = [], {}, {}      # types: ('node', function) or ('whole', k)
    # Materials whose graphs differ only in the values of their inputs get the same code, and are compiled once.
    canon, same = {}, {}
    for k, body in enumerate(bodies):
        if kinds[k] != 'none': same[k] = canon.setdefault(re.sub(r'^// Program[^\n]*\n', '', body).replace(f'mtlx_p{k}(', 'mtlx_pX('), k)
    for k, body in enumerate(bodies):
        if same.get(k, k) != k:
            if kinds[k] == 'surface': type_of[k] = type_of[same[k]]
            bodies[k] = f'// Program {k}: the code of program {same[k]}'; programs[k]['same_as'] = same[k] + 1; continue
        body = re.sub(r'\b(dFdx|dFdy|fwidth)\s*\(', r'mx_retina_\1(', body)
        body = re.sub(r'\bround\s*\(', 'mx_retina_round(', body)
        body = strip_environment(body)
        if kinds[k] == 'surface':
            m = re.search(r'\n[ \t]*(\w+)\((.*), (\w+)\);\n[ \t]*\w+ = vec4\(\3\.color, 1\.0\);\n[ \t]*return vec4\(\w+\);\n\}$', body)
            sig = signatures.get(m.group(1)) if m else None
            params = [q.split() for q in sig[:-1]] if sig else []
            if sig and sig[-1].split()[:2] == ['out', 'surfaceshader'] and all(len(q) == 2 and q[0] in PLAIN for q in params) and len(arguments(m.group(2))) == len(params):
                f = m.group(1)
                if f not in nodes: nodes[f] = params; types.append(('node', f))
                type_of[k] = types.index(('node', f))
                body = body[:m.start()] + f'\n  g_mxa_{f} = MxA_{f}({m.group(2)});\n}}'
                body = body.replace(f'vec4 mtlx_p{k}(Golpe g)', f'void mtlx_p{k}(Golpe g)', 1)
                programs[k]['node'] = f
            else:
                types.append(('whole', k)); type_of[k] = len(types) - 1
        bodies[k] = body
    for f, params in nodes.items():
        text.append(f'struct MxA_{f} {{ ' + ' '.join(f'{q[0]} {q[1]};' for q in params) + f' }};\nMxA_{f} g_mxa_{f};')
    text += bodies + ['']
    text += ['// The response of the surface at this hit, for the view and light set in the globals. `t` is the kind of surface.', 'vec3 mtlx_surface(uint t) {', '  switch (t) {']
    for j, (what, x) in enumerate(types):
        if what == 'node':
            text.append(f'    case {j}u: {{ surfaceshader r = surfaceshader(vec3(0.0), vec3(0.0)); {x}(' + ', '.join(f'g_mxa_{x}.{q[1]}' for q in nodes[x]) + ', r); return r.color; }')
        else: text.append(f'    case {j}u: return mtlx_p{x}(g_mtlx_g).rgb;')
    text += ['  }', '  return vec3(0.);', '}']
    text.append('// A pattern program gives the base colour. A surface program gives the emission here and its response in mtlx_evalua.')
    text.append('void mtlx_superficie(inout Sup s, Golpe g, vec3 d, uint k) {')
    text.append('  vd = MxVd(' + ', '.join(list(GEOMETRY.values()) + [f'{t}(0)' for t in geomprops.values()]) + ');')
    text.append('  u_worldMatrix = mat4(g.o2w); u_worldMatrix[3] = vec4(g.p - g.o2w * g.pr, 1.); u_worldInverseMatrix = inverse(u_worldMatrix);')
    text.append('  u_worldTransposeMatrix = transpose(u_worldMatrix); u_worldInverseTransposeMatrix = transpose(u_worldInverseMatrix);')
    text.append('  u_viewPosition = g.p - d;   // where the ray came from: a pattern that asks for the view direction gets the ray\'s')
    text.append('  uint mx_donde = floatBitsToUint(T_._fin.x); g_mx_dat = 0ul;')
    text.append('  if (mx_donde != 0u) { uint64_t tabla = T_.mats + uint64_t(mx_donde); uint sitio = MxDatos(tabla).d[g.mat]; if (sitio != 0u) g_mx_dat = tabla + 4ul * uint64_t(sitio); }')
    text.append('  uint t = 0u;')
    text.append('  switch (k) {')
    for k, kind in enumerate(kinds):
        c = same.get(k, k)
        if kind != 'surface': text.append(f'    case {k}u: s.base = mtlx_p{c}(g).rgb; return;')
        elif types[type_of[k]][0] == 'node': text.append(f'    case {k}u: mtlx_p{c}(g); t = {type_of[k]}u; break;')
        else: text.append(f'    case {k}u: t = {type_of[k]}u; break;')
    text += ['    default: s.base = vec3(1., 0., 1.); return;', '  }',
             '  g_mtlx_g = g; g_mtlx_B = base(s.n); u_viewPosition = g.p - d; u_numActiveLightSources = 0;',
             '  g_mtlx_emision = mtlx_surface(t); s.emision = g_mtlx_emision; g_mtlx_prog = t + 1u;', '}',
             '// Response times cosine for a view `o` and a light `i` in the frame of the shading normal (z).',
             'vec3 mtlx_evalua(vec3 o, vec3 i) {',
             '  if (i.z <= 0. || o.z <= 0.) return vec3(0.);',
             '  g_mtlx_L = g_mtlx_B * i; u_viewPosition = vd.positionWorld + g_mtlx_B * o; u_numActiveLightSources = 1;',
             '  return max(mtlx_surface(g_mtlx_prog - 1u) - g_mtlx_emision, vec3(0.));', '}', '']
    text += [f'#undef {m}' for m in dict.fromkeys(macros)]
    open(os.path.join(out, 'mtlx_gen.glsl'), 'w', newline='\n').write('\n'.join(text) + '\n')
    json.dump(programs, open(os.path.join(out, 'programs.json'), 'w'), indent=1)
    import struct
    for p in programs:      # what a host passes to retina_set_material_inputs for the values the document gives
        if p.get('defaults'): open(os.path.join(out, 'inputs_%d.f32' % p['program']), 'wb').write(struct.pack('<%df' % len(p['defaults']), *p['defaults']))
    bad = [p for p in programs if 'skipped' in p]
    print(f'{len(bad)} not generated')
    print('stripped', STRIPPED)
    print(f'{len(types)} kinds of surface: ' + ', '.join(x if w == 'node' else f'program {x}' for w, x in types[:8]))
    print(f'{len(programs)} programs, {len(shared)} shared declarations, {sum(len(t) for t in text)} characters')


main()
