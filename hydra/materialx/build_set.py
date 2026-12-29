"""build_set.py <folder>: the command hdRetina runs (HDRETINA_MATERIALX_BUILDER) to make the shaders of a scene's MaterialX networks.

Reads <folder>/specs.txt (one "<document>::<shader node>" a line) and writes <folder>/gen: the generated GLSL, programs.json and
each program's numbers. The engine's shaders, with the tracers compiled with that GLSL, go to a folder beside <folder> named
after the code, and <folder>/shaders.txt says which: networks that differ only in their numbers generate the same code, so
they share the compiled shaders and only the generator runs again. Needs the MaterialX Python module, and glslang and
spirv-val on PATH (spirv-opt too, for the photon shader).

  RETINA_SHADERS    the engine's shader sources; default: shaders/ of this repository
  RETINA_SPV        the engine's compiled shaders, copied first; default: salida/c_api_win/shaders or salida/c_api/shaders
"""
import hashlib, os, shutil, subprocess, sys, time

here = os.path.dirname(os.path.abspath(__file__))
root = os.path.normpath(os.path.join(here, '..', '..'))
folder = os.path.abspath(sys.argv[1])
sources = os.environ.get('RETINA_SHADERS') or os.path.join(root, 'shaders')
stock = os.environ.get('RETINA_SPV') or next((p for p in (os.path.join(root, 'salida', d, 'shaders') for d in ('c_api_win', 'c_api')) if os.path.isdir(p)), '')
if not os.path.isdir(stock): sys.exit('build_set: no compiled engine shaders; set RETINA_SPV')
gen = os.path.join(folder, 'gen')

def digest(paths):
    h = hashlib.sha256()
    for path in paths: h.update(open(path, 'rb').read())
    return h.hexdigest()[:16]

# hdRetina calls this for every scene it builds. What a folder holds stays good while the generator and the engine's shaders
# are the ones it was made with; then there is nothing to do.
engine = sorted(os.path.join(d, n) for d, _, names in os.walk(sources) for n in names) + sorted(os.path.join(stock, n) for n in os.listdir(stock) if n.endswith('.spv'))
stamp = digest([os.path.join(here, 'gen_retina.py'), os.path.abspath(__file__)] + engine)
made = os.path.join(folder, 'made.txt')
if os.path.isfile(made) and open(made).read().split('\n')[0] == stamp and os.path.isfile(os.path.join(open(made).read().split('\n')[1], 'done')): sys.exit(0)
log = open(os.path.join(folder, 'build.log'), 'w')

def run(args):
    start = time.time()
    p = subprocess.run(args, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    log.write('%s\nexit %d, %.1f s\n%s\n' % (' '.join(args), p.returncode, time.time() - start, p.stdout)); log.flush()
    return p.returncode == 0

if not run([sys.executable, os.path.join(here, 'gen_retina.py'), gen, '@' + os.path.join(folder, 'specs.txt')]): sys.exit('build_set: the generator failed; see build.log')
# The compiled shaders depend on the generated code and on the engine's own shaders, and on nothing else.
spv = os.path.join(os.path.dirname(folder), 'code-' + digest([os.path.join(gen, 'mtlx_gen.glsl')] + engine))
def done():
    open(os.path.join(folder, 'shaders.txt'), 'w').write(spv.replace('\\', '/'))
    open(made, 'w').write(stamp + '\n' + spv)
    sys.exit(0)
if os.path.isfile(os.path.join(spv, 'done')): done()
os.makedirs(spv, exist_ok=True)
for name in os.listdir(stock):
    if name.endswith('.spv'): shutil.copyfile(os.path.join(stock, name), os.path.join(spv, name))
# The shaders that run a material: the three tracers and the photon pass. As the engine's own build compiles them, plus MTLX.
# The tracers are left as glslang wrote them: spirv-opt runs out of ids on them.
for out, source, extra in (('trazador', 'trazador', []), ('trazador_rayos', 'trazador', ['-S', 'rgen', '-DRAYOS']),
                           ('trazador_ser', 'trazador', ['-S', 'rgen', '-DRAYOS', '-DSER']), ('fotones', 'fotones', [])):
    target = os.path.join(spv, out + '.spv')
    if not run(['glslang', '--quiet', '-V', '-g0', '--target-env', 'vulkan1.3', '-DMTLX', '-I' + sources, '-I' + gen] + extra +
               ['-o', target, os.path.join(sources, source + '.comp')]): sys.exit('build_set: %s did not compile; see build.log' % out)
    if source != 'trazador': run(['spirv-opt', '-O', target, '-o', target])   # when it cannot, the shader stays as it was
    if not run(['spirv-val', '--target-env', 'vulkan1.3', '--scalar-block-layout', target]): sys.exit('build_set: %s is not valid; see build.log' % out)
open(os.path.join(spv, 'done'), 'w').close()
done()
