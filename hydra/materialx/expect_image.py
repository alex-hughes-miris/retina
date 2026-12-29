import sys, numpy as np
from PIL import Image
im = Image.open(sys.argv[1]); print(im.mode, im.size, im.info.keys())
a = np.asarray(im.convert('RGBA'), dtype=np.float64)[..., :3] / 255.
size, ss = 256, 8; N = size * ss
def render(flip):
    c = (np.arange(N) + .5) / N
    u = .05 + .9 * c; v = .05 + .9 * (1 - c)          # row 0 is the top: v near 1
    if flip: v = 1 - v
    def axis(t, n):
        x = (t % 1.) * n - .5; i = np.floor(x).astype(int); f = x - i
        return i % n, (i + 1) % n, f
    x0, x1, fx = axis(u, a.shape[1]); y0, y1, fy = axis(v, a.shape[0])
    top = a[y0][:, x0] * (1 - fx)[None, :, None] + a[y0][:, x1] * fx[None, :, None]
    bot = a[y1][:, x0] * (1 - fx)[None, :, None] + a[y1][:, x1] * fx[None, :, None]
    s = top * (1 - fy)[:, None, None] + bot * fy[:, None, None]
    lin = np.where(s <= .04045, s / 12.92, ((s + .055) / 1.055) ** 2.4)
    cc = (np.arange(N) + .5) / ss; centres = np.arange(size) + .5
    w = np.exp(-.5 * ((centres[:, None] - cc[None, :]) / .42) ** 2); w /= w.sum(axis=1, keepdims=True)
    return np.einsum('jx,ixc->ijc', w, np.einsum('iy,yxc->ixc', w, lin))
r = np.load(sys.argv[2]).astype(np.float64); t = np.fromfile(sys.argv[3], dtype=np.float32).reshape(size, size, 3).astype(np.float64)
for flip in (False, True):
    e = render(flip)
    for name, x in (('reference', r), ('retina', t)):
        d = np.abs(x - e)[2:-2, 2:-2]; print('row 0 of image at v=%d' % (0 if flip else 1) if False else ('v flipped' if flip else 'v as is'), name, 'max %.6f mean %.6f' % (d.max(), d.mean()))
