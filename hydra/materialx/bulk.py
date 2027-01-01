"""SPEC_EXPECT: a JSON file of answers fixed by the specification, {"file.mtlx::element": {"value": [r, g, b], "why": ...}}.
bulk.py <programs.json> <spv folder> <ref folder> <out folder> <size> <samples> <mx_host.exe> <MaterialX root>
Draws every generated program in Retina, compares with the reference of the same number, writes matrix.json.
A difference is absolute up to a value of 1 and relative above it."""
import sys, os, json, struct, subprocess
import numpy as np
from PIL import Image
progs, spv, ref, out, size, spp, host, root = sys.argv[1:9]; size = int(size)
os.makedirs(out, exist_ok=True); rows = []; cache = {}
# REF_ORDER: the spec list the references were numbered by, when it is not the list these programs came from.
order = {s: k + 1 for k, s in enumerate(open(os.environ['REF_ORDER']).read().split())} if os.environ.get('REF_ORDER') else {}
expect = json.load(open(os.environ['SPEC_EXPECT'])) if os.environ.get('SPEC_EXPECT') else {}
def rgba(path):
    if path not in cache:
        dst = os.path.join(out, 'img_%d.rgba' % len(cache)); im = Image.open(path).convert('RGBA')
        open(dst, 'wb').write(struct.pack('<II', *im.size) + im.tobytes()); cache[path] = dst
    return cache[path]
for r in json.load(open(progs)):
    row = {'program': r['program'], 'file': os.path.basename(r['file']), 'element': r['element']}
    rows.append(row)
    key = row['file'] + '::' + r['element']
    if 'skipped' in r: row['status'] = 'not generated'; row['why'] = r['skipped'].split(': ', 1)[-1]; continue
    row['needs'] = r.get('needs', [])
    args = [host, spv, os.path.join(out, '%d.f32' % r['program']), str(r['program']), str(size), spp, '1']
    try:
        missing = None
        for im in r['images']:
            name = im['file']
            found = [p for p in (os.path.join(os.path.dirname(r['file']), name), os.path.join(root, 'resources', 'Images', name), os.path.join(root, name)) if os.path.isfile(p)]
            if found: args.append(rgba(found[0]))
            elif 'index' in im: args.append('-'); missing = name   # a program that reads its inputs gets an empty slot there, and draws the default
            else: missing = name; break
        if missing and key not in expect: row['status'] = 'no image'; row['why'] = missing; continue
        env = dict(os.environ)
        if any('index' in im for im in r['images']) or r.get('inputs'): env['MX_INPUTS'] = os.path.join(os.path.dirname(progs), 'inputs_%d.f32' % r['program'])
        if r.get('opacity'): env['MX_OPACITY'] = '1'
        if r.get('subsurface'): env['MX_SUBSURFACE'] = '1'
        p = subprocess.run(args, capture_output=True, text=True, env=env, timeout=int(os.environ.get("BULK_TIMEOUT", "600")))
        if p.returncode: row['status'] = 'render failed'; row['why'] = (p.stderr or p.stdout)[-200:]; continue
        t = np.fromfile(args[2], dtype=np.float32).reshape(size, size, 3).astype(np.float64)[2:-2, 2:-2]
        if not os.environ.get('BULK_KEEP'): os.remove(args[2])   # BULK_KEEP: leave Retina's pictures, to compare two runs
        if key in expect:   # the answer the specification gives, where MaterialX's own renderer is not the authority
            d = np.abs(t - np.array(expect[key]['value'], dtype=np.float64)); row['by'] = 'specification: ' + expect[key]['why']
            row['max'] = float(d.max()); row['mean'] = float(d.mean()); row['status'] = 'match' if d.max() < .005 else 'differs'; continue
        rp = os.path.join(ref, '%d.npy' % order.get(r['file'] + '::' + r['element'], r['program']))
        if not os.path.isfile(rp): row['status'] = 'no reference'; continue
        want = np.load(rp).astype(np.float64)[2:-2, 2:-2]
        d = np.abs(t - want) / np.maximum(1., np.abs(want))   # relative where the picture is brighter than 1 (highlights)
        row['max'] = float(d.max()); row['mean'] = float(d.mean()); row['over_0.01'] = int((d.max(axis=2) > .01).sum())
        row['status'] = 'match' if d.max() < .005 else ('close' if d.mean() < .002 else 'differs')
        if row['status'] == 'differs' and r.get('subsurface'):   # a walk under the surface is noisy pixel by pixel: blocks of 8 by 8 say
            k = 8; h, w = (t.shape[0] // k) * k, (t.shape[1] // k) * k
            t, want = (x[:h, :w].reshape(h // k, k, w // k, k, 3).mean(axis=(1, 3)) for x in (t, want))
            d = np.abs(t - want) / np.maximum(1., np.abs(want))
            if d.max() < .005 or d.mean() < .002:
                row['max'] = float(d.max()); row['mean'] = float(d.mean()); row['by'] = 'blocks of 8 pixels'
                row['status'] = 'match' if d.max() < .005 else 'close'
    except Exception as e:
        row['status'] = 'error'; row['why'] = str(e)[:200]
json.dump(rows, open(os.path.join(out, 'matrix.json'), 'w'), indent=1)
import collections; print(collections.Counter(r['status'] for r in rows))
