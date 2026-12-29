#!/usr/bin/env python3
"""
Makes ICON1.PMF (video) and SND0.AT3 (sound) from a video file: what the PSP's menu plays while the cursor is
on SNGEXticle. Needs ffmpeg with libx264, and numpy.

    python3 mkxmb.py <video> <seconds> <output folder>     (the folder also gets some temporary files)

Both start again at the end, so they are cut to the same length. The PSP wants the two files together to
be no larger than 500 KB.
"""

import os
import subprocess
import sys

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import at3enc
import pmfmux

LIMIT = 500 * 1000
W, H = 144, 80


def main():
    source, seconds, folder = sys.argv[1], float(sys.argv[2]), sys.argv[3]
    count = round(seconds * 30000 / 1001)
    seconds = count * 1001 / 30000

    raw = subprocess.run(['ffmpeg', '-v', 'error', '-i', source, '-vn', '-ac', '2', '-ar', '44100', '-t', '%.6f' % seconds,
                          '-f', 'f32le', '-'], check=True, capture_output=True).stdout
    pcm = np.frombuffer(raw, dtype='<f4').reshape(-1, 2).astype(np.float64)
    pcm = pcm[:int(seconds * 44100)] * 0.7
    ramp = np.linspace(0, 1, 2205)[:, None]         # no click where it starts again
    pcm[:2205] *= ramp
    pcm[-2205:] *= ramp[::-1]
    sound = at3enc.Encoder(os.path.join(folder, 'at3enc.cache.npz')).encode(pcm, True)

    # what is left is for the video
    rate = (LIMIT - len(sound)) * 8 / seconds * 0.97
    while True:
        log = os.path.join(folder, 'x264pass')
        for step in (1, 2):
            args = ['ffmpeg', '-v', 'error', '-y', '-i', source, '-an', '-t', '%.6f' % seconds,
                    '-vf', 'fps=30000/1001,scale=%d:%d:flags=lanczos,setsar=1' % (W, H), '-frames:v', str(count),
                    '-c:v', 'libx264', '-preset', 'veryslow', '-profile:v', 'main', '-level', '2.1', '-pix_fmt', 'yuv420p',
                    '-b:v', '%d' % rate, '-maxrate', '%d' % (rate * 4), '-bufsize', '%d' % (rate * 4),
                    '-pass', str(step), '-passlogfile', log,
                    '-x264-params', 'aud=1:bframes=0:keyint=30:min-keyint=1:ref=2:slices=1:weightp=0:nal-hrd=vbr:open-gop=0',
                    '-f', 'h264']
            args += [os.devnull if step == 1 else os.path.join(folder, 'icon1.264')]
            subprocess.run(args, check=True)
        with open(os.path.join(folder, 'icon1.264'), 'rb') as f:
            movie = pmfmux.mux(f.read(), W, H)
        if len(movie) + len(sound) <= LIMIT:
            break
        rate *= 0.95

    for name, data in (('ICON1.PMF', movie), ('SND0.AT3', sound)):
        with open(os.path.join(folder, name), 'wb') as f:
            f.write(data)
        print('%s: %d bytes' % (name, len(data)))
    print('%.3f s, %d frames, video %.0f kbit/s' % (seconds, count, rate / 1000))


main()
