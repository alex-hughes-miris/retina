"""lit_sum.py <lit folder>: one row per surface over both light directions of lit_bulk.sh; writes lit.json."""
import json, glob, sys, os, collections
rows = collections.OrderedDict()
for b in sorted(glob.glob(sys.argv[1] + '/b*')):
    for m in sorted(glob.glob(b + '/out_*/matrix.json')):
        for r in json.load(open(m)):
            k = r['file'] + '::' + r['element']; x = rows.setdefault(k, {'file': r['file'], 'element': r['element'], 'max': 0., 'mean': 0., 'status': []})
            x['max'] = max(x['max'], r.get('max', 0.)); x['mean'] = max(x['mean'], r.get('mean', 0.)); x['status'].append(r['status']); x['why'] = r.get('why', x.get('why', ''))
rank = ['match', 'close', 'differs', 'no reference', 'no image', 'render failed', 'error', 'not generated']
for x in rows.values(): x['status'] = max(x['status'], key=rank.index)
json.dump(list(rows.values()), open(sys.argv[1] + '/lit.json', 'w'), indent=1)
print(collections.Counter(x['status'] for x in rows.values()))
for x in rows.values():
    if x['status'] != 'match': print('%-9s %-28s %-44s max %.4f mean %.5f %s' % (x['status'], x['file'][:28], x['element'][:44], x['max'], x['mean'], (x.get('why') or '')[:50]))
