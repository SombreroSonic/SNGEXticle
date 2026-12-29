"""
A small ATRAC3 encoder, for the sound that the PSP plays while the cursor is on a game (SND0.AT3).

Written for SNGEXticle from the structure of the bit stream alone. The two things it needs to know in
numbers, the shape of each of the 1024 coefficients in time and the variable length codes, are measured:
probe files go through ffmpeg's decoder, and the result is kept in a cache file. Since the decoder's
transform is (very nearly) orthogonal, the shapes used to decode are also the ones to encode with.

It has no gain control and codes no tones separately, so it is simpler than Sony's encoder.
"""

import os
import struct
import subprocess
import tempfile

import numpy as np

FRAME = 1024
BANDS = [0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160, 176, 192, 224, 256, 288, 320, 352,
         384, 416, 448, 480, 512, 576, 640, 704, 768, 896, 1024]
STEPS = [0, 1.5, 2.5, 3.5, 4.5, 7.5, 15.5, 31.5]        # the largest value of each quantiser
LEVELS = [0, 1, 2, 3, 4, 7, 15, 31]
FIXED_BITS = [0, 4, 3, 3, 4, 4, 5, 6]                    # fixed length codes
SCALE = 2.0 ** ((np.arange(64) - 15) / 3.0)
SPAN = 4                                                 # frames that a coefficient reaches over
UNIT = 152                                               # bytes for one channel of a frame: 105 kbit/s


class Bits:
    def __init__(self):
        self.s = []

    def put(self, value, n):
        self.s.append(format(value & ((1 << n) - 1), '0%db' % n))

    def raw(self, text):
        self.s.append(text)

    def bytes(self, size):
        t = ''.join(self.s)
        assert len(t) <= size * 8, (len(t), size * 8)
        t = t.ljust(size * 8, '0')
        return int(t, 2).to_bytes(size, 'big')


def unit_header(b, bands, fixed):
    qmf = max(0, (BANDS[bands] - 1) // 256)
    b.put(0x28, 6)
    b.put(qmf, 2)
    for _ in range(qmf + 1):
        b.put(0, 3)                                      # no gain control
    b.put(0, 5)                                          # no separate tones
    b.put(bands - 1, 5)
    b.put(1 if fixed else 0, 1)


def coded_bands(n):
    """how many bands to announce so that n are decoded: decoders look at the start of the last one to see how
    many quarters of the spectrum there are, so that must not be where a quarter starts"""
    return n + 1 if BANDS[n - 1] % 256 == 0 else n


def silent_unit(size=UNIT):
    b = Bits()
    unit_header(b, 2, True)
    b.put(0, 6)
    return b.bytes(size)


def riff(units, samples, delay=0, loop=False, size=UNIT):
    """units: a list of (left, right)"""
    data = b''.join(l + r for l, r in units)
    fmt = struct.pack('<HHIIHHHHIHHHH', 0x270, 2, 44100, size * 2 * 44100 // FRAME, size * 2, 0, 14, 1, 0x1000, 0, 0, 1, 0)
    chunks = [(b'fmt ', fmt), (b'fact', struct.pack('<II', samples, delay))]
    if loop:
        chunks.append((b'smpl', struct.pack('<9I', 0, 0, 22676, 60, 0, 0, 0, 1, 0)
                       + struct.pack('<6I', 0, 0, delay, delay + samples - 1, 0, 0)))
    chunks.append((b'data', data))
    body = b'WAVE' + b''.join(n + struct.pack('<I', len(d)) + d for n, d in chunks)
    return b'RIFF' + struct.pack('<I', len(body)) + body


def decode(units):
    with tempfile.NamedTemporaryFile(suffix='.at3') as f:
        f.write(riff(units, len(units) * FRAME))
        f.flush()
        raw = subprocess.run(['ffmpeg', '-v', 'error', '-c:a', 'atrac3', '-i', f.name, '-f', 'f32le', '-'],
                             check=True, capture_output=True).stdout
    x = np.frombuffer(raw, dtype='<f4').reshape(-1, 2).astype(np.float64)
    return x


def measure(cache):
    if os.path.exists(cache):
        d = np.load(cache, allow_pickle=True)
        return d['shapes'], d['codes'][()]
    quiet = (silent_unit(), silent_unit())

    # the shape of each coefficient: it alone, then silence
    units = [quiet] * 4
    for k in range(FRAME):
        band = next(i for i in range(32) if BANDS[i + 1] > k)
        b = Bits()
        count = coded_bands(band + 1)
        unit_header(b, count, True)
        for i in range(count):
            b.put(7 if i == band else 0, 3)
        b.put(30, 6)
        for i in range(BANDS[band], BANDS[band + 1]):
            b.put(31 if i == k else 0, 6)
        units += [(b.bytes(UNIT), quiet[1])] + [quiet] * (SPAN - 1)
    units += [quiet] * 4
    x = decode(units)[:, 0]
    # (some versions of the decoder drop the first frames: find where the first shape starts)
    start = len(x) - (FRAME * SPAN + 4) * FRAME
    shapes = x[start:start + FRAME * SPAN * FRAME].reshape(FRAME, SPAN * FRAME) / (SCALE[30] * 31 / 31.5)

    # The codes: every 10 bit pattern as the first code of a band; the coefficient that comes out tells which
    # code the pattern starts with. (Quantiser 1 codes two coefficients at once.)
    codes = {}
    for q in range(1, 8):
        units = []
        n = 10
        for p in range(1 << n):
            b = Bits()
            unit_header(b, 2, False)
            b.put(q, 3)
            b.put(0, 3)
            b.put(30, 6)
            b.put(p, n)
            units += [(b.bytes(UNIT), quiet[1])] + [quiet] * (SPAN - 1)
        units += [quiet] * 4
        x = decode(units)[:, 0]
        x = x[len(x) - ((SPAN << n) + 4) * FRAME:][:(SPAN << n) * FRAME].reshape(1 << n, SPAN * FRAME)
        v = (x @ np.linalg.pinv(shapes[:8]))[:, :2] / (SCALE[30] / STEPS[q])
        v = np.rint(v).astype(int)
        keys = [tuple(r) for r in v] if q == 1 else [int(r[0]) for r in v]
        table = {}

        def split(lo, bits):
            size = 1 << (n - bits)
            if len(set(keys[lo:lo + size])) == 1:
                table.setdefault(keys[lo], format(lo >> (n - bits), '0%db' % bits))
            else:
                split(lo, bits + 1)
                split(lo + size // 2, bits + 1)
        split(0, 0)
        assert len(table) == (9 if q == 1 else 2 * LEVELS[q] + 1), (q, len(table))
        codes[q] = table
    np.savez(cache, shapes=shapes, codes=np.array(codes, dtype=object))
    return shapes, codes


class Encoder:
    def __init__(self, cache):
        self.shapes, self.codes = measure(cache)
        self.norm = (self.shapes ** 2).sum(1)
        self.cost = {q: {v: len(c) for v, c in t.items()} for q, t in self.codes.items()}
        # how loud noise may be in each band: rises with the ear's threshold at both ends
        f = np.array([(BANDS[i] + BANDS[i + 1]) / 2 for i in range(32)]) * 22050 / 1024 / 1000
        f = np.maximum(f, 0.05)
        ath = 3.64 * f ** -0.8 - 6.5 * np.exp(-0.6 * (f - 3.3) ** 2) + 1e-3 * f ** 4
        self.tilt = np.clip(ath, -6, 60) * 0.5

    def synth(self, c):
        out = np.zeros((len(c) + SPAN) * FRAME)
        blocks = c @ self.shapes
        for j in range(SPAN):
            part = blocks[:, j * FRAME:(j + 1) * FRAME].reshape(-1)
            out[j * FRAME:j * FRAME + len(part)] += part
        return out

    def analyse(self, x):
        frames = len(x) // FRAME - SPAN + 1
        def project(y):
            c = np.zeros((frames, FRAME))
            for j in range(SPAN):
                c += y[j * FRAME:(j + frames) * FRAME].reshape(frames, FRAME) @ self.shapes[:, j * FRAME:(j + 1) * FRAME].T
            return c / self.norm
        c = project(x)
        for _ in range(3):
            y = self.synth(c)
            c += project(x - y[:len(x)])
        return c

    def band_text(self, q, v):
        t = self.codes[q]
        if q == 1:
            return ''.join(t[(int(v[i]), int(v[i + 1]))] for i in range(0, len(v), 2))
        return ''.join(t[int(a)] for a in v)

    def band_cost(self, q, v):
        t = self.cost[q]
        if q == 1:
            return sum(t[p] for p in zip(v[::2].tolist(), v[1::2].tolist()))
        return sum(t[a] for a in v.tolist())

    def unit(self, c):
        peak = np.array([np.abs(c[BANDS[i]:BANDS[i + 1]]).max() for i in range(32)])
        power = np.array([(c[BANDS[i]:BANDS[i + 1]] ** 2).mean() for i in range(32)])
        sf = np.searchsorted(SCALE, peak * 0.985)
        sf = np.clip(sf, 0, 63)
        level = 10 * np.log10(power + 1e-20)
        # some of the noise hides under louder sound next to it
        mask = level.copy()
        for i in range(1, 32):
            mask[i] = max(mask[i], mask[i - 1] - 9)
        for i in range(30, -1, -1):
            mask[i] = max(mask[i], mask[i + 1] - 18)
        base = 0.62 * mask + self.tilt
        memo = {}

        def plan(offset):
            choice, bits = [], 0
            for i in range(32):
                noise = 10 ** ((base[i] + offset) / 10)
                best = 0
                if power[i] > noise and peak[i] > SCALE[0] * 0.02:
                    for q in range(1, 8):
                        best = q
                        if (SCALE[sf[i]] / STEPS[q]) ** 2 / 12 <= noise:
                            break
                if best:
                    key = (i, best)
                    if key not in memo:
                        v = np.rint(c[BANDS[i]:BANDS[i + 1]] * STEPS[best] / SCALE[sf[i]]).astype(int)
                        v = np.clip(v, -LEVELS[best], LEVELS[best])
                        memo[key] = (v, self.band_cost(best, v)) if v.any() else (v, -1)
                    v, n = memo[key]
                    if n < 0:
                        best = 0
                    else:
                        bits += 6 + n
                choice.append(best)
            used = coded_bands(max([i + 1 for i in range(32) if choice[i]] or [1]))
            return choice, used, bits + 3 * used + 8 + 3 * ((BANDS[used] - 1) // 256 + 1) + 11

        lo, hi = -120.0, 120.0
        for _ in range(14):
            mid = (lo + hi) / 2
            if plan(mid)[2] <= UNIT * 8:
                hi = mid
            else:
                lo = mid
        choice, used, bits = plan(hi)
        b = Bits()
        unit_header(b, used, False)
        for q in choice[:used]:
            b.put(q, 3)
        for i in range(used):
            if choice[i]:
                b.put(int(sf[i]), 6)
        for i in range(used):
            if choice[i]:
                b.raw(self.band_text(choice[i], memo[(i, choice[i])][0]))
        return b.bytes(UNIT)

    def encode(self, pcm, loop):
        """pcm: (samples, 2), -1..1. Returns the file"""
        n = len(pcm)
        # the first frame decodes to the run-in of the transform only
        padded = np.vstack([np.zeros((FRAME, 2)), pcm, np.zeros((FRAME * (SPAN + 1) - n % FRAME, 2))])
        left, right = (self.analyse(padded[:, k]) for k in range(2))
        units = [(self.unit(l), self.unit(r)) for l, r in zip(left, right)]
        return riff(units, n, FRAME, loop)
