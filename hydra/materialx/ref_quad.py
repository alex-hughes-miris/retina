"""ref_quad.py <out folder> <size> <supersample> <file.mtlx>::<element> ...
Reference for pattern graphs: MaterialX's GLSL renderer draws the test quad of mx_host.c with an orthographic camera
that looks straight at it, so pixel (i, j) covers the same object-space points and UVs as in Retina. Unlit.
With REF_LIGHT=x,y,z (the direction to a distant light, in the world of mx_host.c) surfaces are lit by that light alone,
with no environment, through the same perspective camera as mx_host.c, so view and light directions agree per pixel.
The quad has the object-to-world transform of mx_host.c, so world-space nodes see the same numbers.
Saves <index>.npy (size x size x 3 float32, top row first), filtered down from size*supersample with Retina's pixel filter."""
import sys, os
import numpy as np
import MaterialX as mx
from MaterialX import PyMaterialXGenShader as gs, PyMaterialXGenGlsl as gg, PyMaterialXRender as mr, PyMaterialXRenderGlsl as mg
ROOT = os.environ.get('MATERIALX_ROOT') or os.path.join(os.path.dirname(os.path.abspath(__file__)), 'MaterialX-1.39.3')   # a MaterialX 1.39.3 source tree
out, size, ss, specs = sys.argv[1], int(sys.argv[2]), int(sys.argv[3]), sys.argv[4:]
os.makedirs(out, exist_ok=True)
O = np.array([.3, -.2, .5]); a = np.array([.8, .36, .48]); b = np.array([-.6, .48, .64]); c = np.array([0., -.8, .6]); L = 1.7
obj = os.path.join(out, 'quad.obj')
with open(obj, 'w') as f:
    for u, v in ((0, 0), (1, 0), (1, 1), (0, 1)):
        p = O + L * (u * a + v * b); f.write('v %.9g %.9g %.9g\n' % tuple(p))
    for u, v in ((0, 0), (1, 0), (1, 1), (0, 1)): f.write('vt %d %d\n' % (u, v))
    f.write('vn %.9g %.9g %.9g\n' % tuple(c)); f.write('f 1/1/1 2/2/1 3/3/1\nf 1/1/1 3/3/1 4/4/1\n')
search = mx.FileSearchPath(ROOT)
stdlib = mx.createDocument(); mx.loadLibraries(mx.getDefaultDataLibraryFolders(), search, stdlib)
N = size * ss
renderer = mg.GlslRenderer.create(N, N, mr.BaseType.FLOAT); renderer.initialize()
images = mg.GLTextureHandler.create(mr.StbImageLoader.create()); renderer.setImageHandler(images)
geom = renderer.getGeometryHandler(); geom.addLoader(mr.TinyObjLoader.create()); geom.loadGeometry(mx.FilePath(obj), False)
# The world of mx_host.c: the quad is the square from -1 to 1 at z = 0, seen from (0, 0, 10) with y up.
A = (2. / L) * np.array([a, b, c]); t0 = np.array([-1., -1., 0.]) - A @ O
world = mx.Matrix44(*[float(x) for x in np.concatenate([np.concatenate([A.T, np.zeros((3, 1))], axis=1), [[t0[0], t0[1], t0[2], 1.]]]).ravel()])
D = 10.
cam = mr.Camera.create()
cam.setWorldMatrix(world)
# REF_VIEW=x,y,z: the direction the quad is seen from (as MX_VIEW in mx_host.c). The frame narrows with the slant so that
# it still shows nothing but the quad.
eye = np.array([float(x) for x in os.environ.get('REF_VIEW', '0,0,1').split(',')]); eye /= np.linalg.norm(eye)
cam.setViewMatrix(mr.Camera.createViewMatrix(mx.Vector3(*(D * eye)), mx.Vector3(0, 0, 0), mx.Vector3(0, 1, 0)))
h = .9 if eye[2] > .999 else .8 * eye[2]   # the frame shows the middle of the quad, so no pixel sees past its edge
light = os.environ.get('REF_LIGHT')
if light:
    near = .1; k = h * near / D
    cam.setProjectionMatrix(mr.Camera.createPerspectiveMatrix(-k, k, -k, k, near, 40.))
else:
    cam.setProjectionMatrix(mr.Camera.createOrthographicMatrix(-h, h, -h, h, .1, 20.))
renderer.setCamera(cam)
gen = gg.GlslShaderGenerator.create(); ctx = gs.GenContext(gen); ctx.registerSourceCodeSearchPath(search)
cms = gs.DefaultColorManagementSystem.create(gen.getTarget()); cms.loadLibrary(stdlib); gen.setColorManagementSystem(cms)
# Values that carry a unit are converted to the scene's: metres, unless MX_DISTANCE_UNIT says otherwise.
units = gs.UnitSystem.create(gen.getTarget()); registry = mx.UnitConverterRegistry.create()
for kind in ('distance', 'angle'):
    unit_type = stdlib.getUnitTypeDef(kind); registry.addUnitConverter(unit_type, mx.LinearUnitConverter.create(unit_type))
units.loadLibrary(stdlib); units.setUnitConverterRegistry(registry); gen.setUnitSystem(units)
ctx.getOptions().targetColorSpaceOverride = 'lin_rec709'
ctx.getOptions().targetDistanceUnit = os.environ.get('MX_DISTANCE_UNIT', 'meter')
handler = None
if light:
    to = np.array([float(x) for x in light.split(',')]); to /= np.linalg.norm(to)
    # The environment stays in the shader (without it MaterialX reads a uniform it does not declare) and is switched off below.
    ctx.getOptions().hwMaxActiveLightSources = 1
    rig = mx.createDocument(); rig.importLibrary(stdlib)
    lamp = rig.addNode('directional_light', 'the_light', 'lightshader')
    lamp.setInputValue('direction', mx.Vector3(*(-to))); lamp.setInputValue('color', mx.Color3(1, 1, 1)); lamp.setInputValue('intensity', 1.0)
    handler = mr.LightHandler.create(); handler.setLightSources([lamp]); handler.registerLights(rig, [lamp], ctx)
    handler.setDirectLighting(True); handler.setIndirectLighting(False)
import json
if specs[0].endswith('.json'):   # programs.json of gen_retina.py: the reference of each generated program, named by its number
    todo = [(r['program'], r['file'], r['element']) for r in json.load(open(specs[0])) if 'skipped' not in r]
else:
    todo = [(k + 1,) + tuple(s.split('::')) for k, s in enumerate(specs)]
for number, path, element in todo:
    try:
        doc = mx.createDocument(); mx.readFromXmlFile(doc, path, search); doc.importLibrary(stdlib)
        shader = gen.generate('r%d' % number, doc.getDescendant(element), ctx)
        sp = mx.FileSearchPath(os.path.dirname(os.path.abspath(path))); sp.append(os.path.join(ROOT, 'resources/Images')); sp.append(ROOT); images.setSearchPath(sp)
        renderer.setLightHandler(handler)
        renderer.createProgram(shader); renderer.validateInputs(); renderer.setSize(N, N); renderer.render()
        img = renderer.captureImage(None)
        px = np.array([[img.getTexelColor(x, y).asTuple()[:3] for x in range(N)] for y in range(N)], dtype=np.float64)[::-1]
        # Retina's pixel is a Gaussian of sigma 0.42 pixels around the centre (shaders/trazador.comp), not a box.
        c = (np.arange(N) + .5) / ss; centres = np.arange(size) + .5
        w = np.exp(-.5 * ((centres[:, None] - c[None, :]) / .42) ** 2); w /= w.sum(axis=1, keepdims=True)
        px = np.einsum('iy,yxc->ixc', w, px); px = np.einsum('jx,ixc->ijc', w, px).astype(np.float32)
        np.save(os.path.join(out, '%d.npy' % number), px)
        if len(todo) < 20: print(number, element, px.mean(axis=(0, 1)))
    except Exception as e:
        print('FAILED', number, element, str(e).split('\n')[0][:160])
        if os.environ.get('REF_WHY'): print(str(e)[:3000])
