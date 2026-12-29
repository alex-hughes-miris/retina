"""ref_quad.py <out folder> <size> <supersample> <file.mtlx>::<element> ...
Reference for pattern graphs: MaterialX's GLSL renderer draws the test quad of mx_host.c with an orthographic camera
that looks straight at it, so pixel (i, j) covers the same object-space points and UVs as in Retina. Unlit.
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
centre = O + L * .5 * (a + b); eye = centre + 5. * c
cam = mr.Camera.create()
cam.setWorldMatrix(mx.Matrix44.IDENTITY)
cam.setViewMatrix(mr.Camera.createViewMatrix(mx.Vector3(*eye), mx.Vector3(*centre), mx.Vector3(*b)))
h = .9 * L / 2   # the frame shows the middle 90 % of the quad, so no pixel sees past its edge
cam.setProjectionMatrix(mr.Camera.createOrthographicMatrix(-h, h, -h, h, .1, 20.))
renderer.setCamera(cam)
gen = gg.GlslShaderGenerator.create(); ctx = gs.GenContext(gen); ctx.registerSourceCodeSearchPath(search)
cms = gs.DefaultColorManagementSystem.create(gen.getTarget()); cms.loadLibrary(stdlib); gen.setColorManagementSystem(cms)
ctx.getOptions().targetColorSpaceOverride = 'lin_rec709'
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
        renderer.setLightHandler(None)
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
