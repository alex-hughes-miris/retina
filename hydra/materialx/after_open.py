# after_open.py <batch folder> <mx_host> [count]: inputs changed after open must give the picture of a run that had them from the start.
import sys, os, json, struct, subprocess
b = sys.argv[1]; host = sys.argv[2]
progs = [p for p in json.load(open(b + '/gen/programs.json')) if p.get('inputs') and not p.get('images') and 'skipped' not in p]
os.makedirs(b + '/after', exist_ok=True); n = 0; worst = 0.0; moved = 0
for p in progs[:int(sys.argv[3]) if len(sys.argv) > 3 else 12]:
    real = b + '/gen/inputs_%d.f32' % p['program']; vals = open(real, 'rb').read(); k = len(vals) // 4
    other = b + '/after/first_%d.f32' % p['program']
    open(other, 'wb').write(struct.pack('<%df' % k, *[v * 0.5 + 0.37 for v in struct.unpack('<%df' % k, vals)]))
    outs = []
    for tag, extra in (('fresh', {}), ('after', {'MX_INPUTS_FIRST': other}), ('wrong', {'MX_INPUTS': other})):
        o = b + '/after/%s_%d.f32' % (tag, p['program'])
        env = dict(os.environ, MX_INPUTS=real); env.update(extra)
        r = subprocess.run([host, b + '/spv', o, str(p['program']), '64', '64', '1'], capture_output=True, text=True, env=env)
        if r.returncode: print('FAILED', p['element'], r.stderr[:200]); break
        d = open(o, 'rb').read(); outs.append(struct.unpack('<%df' % (len(d) // 4), d))
    else:
        d = max(abs(x - y) for x, y in zip(outs[0], outs[1])); w = max(abs(x - y) for x, y in zip(outs[0], outs[2]))
        n += 1; worst = max(worst, d); moved += w > 0.01
        if d > 1e-4: print('DIFFERS', p['element'], d)
print(n, 'programs; worst difference fresh vs changed after open', worst, '; of them', moved, 'whose picture the other values change')
