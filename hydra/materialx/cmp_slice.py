"""cmp_slice.py <ref folder> <retina prefix> <size> <index>...   Largest and mean absolute difference per program."""
import sys, numpy as np
ref, pre, size = sys.argv[1], sys.argv[2], int(sys.argv[3])
for k in sys.argv[4:]:
    r = np.load('%s/%s.npy' % (ref, k)).astype(np.float64)
    t = np.fromfile('%s%s.f32' % (pre, k), dtype=np.float32).reshape(size, size, 3).astype(np.float64)
    r, t = r[2:-2, 2:-2], t[2:-2, 2:-2]   # the pixel filter reaches past the frame, which the reference did not draw
    best = None
    for name, v in (('as is', t), ('flip v', t[::-1]), ('flip u', t[:, ::-1]), ('flip both', t[::-1, ::-1])):
        d = np.abs(v - r)
        if best is None or d.mean() < best[1].mean(): best = (name, d)
    d = best[1]
    print('%s: %s  max %.6f  mean %.6f  99.9%% %.6f  ref mean %s  retina mean %s' % (k, best[0], d.max(), d.mean(), np.quantile(d, .999), np.round(r.mean(axis=(0, 1)), 5), np.round(t.mean(axis=(0, 1)), 5)))
    i = np.unravel_index(d.max(axis=2).argmax(), d.shape[:2]); print('   worst pixel (row, col)', i, 'ref', r[i], 'retina', (t if best[0] == 'as is' else t)[i], ' pixels over 0.01:', int((d.max(axis=2) > .01).sum()))
