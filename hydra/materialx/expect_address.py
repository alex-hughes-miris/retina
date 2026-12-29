"""expect_address.py <image> <u mode> <v mode> <uv scale> <reference.npy> <retina.f32> [srgb]
An independent calculation of an image node on the test quad, with MaterialX's address modes (constant with a red default,
clamp, periodic, mirror), compared with both renderers. Bilinear at the base level, then Retina's pixel filter."""
import sys, numpy as np
from PIL import Image
a = np.asarray(Image.open(sys.argv[1]).convert('RGBA'), dtype=np.float64)[..., :3] / 255.
um, vm, scale = sys.argv[2], sys.argv[3], float(sys.argv[4]); default = np.array([1., 0., 0.])
size, ss = 128, 8; N = size * ss
c = (np.arange(N) + .5) / N
u = (.05 + .9 * c) * scale; v = (.05 + .9 * (1 - c)) * scale          # row 0 is the top: v near 1
def axis(t, n, mode):
    outside = (t < 0) | (t > 1) if mode == 'constant' else np.zeros(t.shape, bool)
    if mode == 'periodic': t = t % 1.
    elif mode == 'mirror': t = 1. - np.abs(2. * ((.5 * t) % 1.) - 1.)
    else: t = np.clip(t, 0., 1.)
    x = t * n - .5; i = np.floor(x).astype(int); f = x - i
    if mode == 'periodic': return i % n, (i + 1) % n, f, outside
    return np.clip(i, 0, n - 1), np.clip(i + 1, 0, n - 1), f, outside
x0, x1, fx, ox = axis(u, a.shape[1], um); y0, y1, fy, oy = axis(v, a.shape[0], vm)
top = a[y0][:, x0] * (1 - fx)[None, :, None] + a[y0][:, x1] * fx[None, :, None]
bot = a[y1][:, x0] * (1 - fx)[None, :, None] + a[y1][:, x1] * fx[None, :, None]
s = top * (1 - fy)[:, None, None] + bot * fy[:, None, None]
if len(sys.argv) > 7: s = np.where(s <= .04045, s / 12.92, ((s + .055) / 1.055) ** 2.4)
s[oy[:, None] | ox[None, :]] = default
cc = (np.arange(N) + .5) / ss; centres = np.arange(size) + .5
w = np.exp(-.5 * ((centres[:, None] - cc[None, :]) / .42) ** 2); w /= w.sum(axis=1, keepdims=True)
e = np.einsum('jx,ixc->ijc', w, np.einsum('iy,yxc->ixc', w, s))
r = np.load(sys.argv[5]).astype(np.float64); t = np.fromfile(sys.argv[6], dtype=np.float32).reshape(size, size, 3).astype(np.float64)
for name, x in (('reference', r), ('retina', t)):
    d = np.abs(x - e)[2:-2, 2:-2]; print('%s %s %-9s max %.4f mean %.5f over 0.01: %d' % (um, vm, name, d.max(), d.mean(), (d.max(axis=2) > .01).sum()))
