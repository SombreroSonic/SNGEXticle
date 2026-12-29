"""
Puts an H.264 stream into the PSP's movie container (PSMF, here ICON1.PMF): a 2048 byte header, then an MPEG
program stream of 2048 byte packs with one video stream. Written for SNGEXticle.
"""

import struct

SECTOR = 2048
MUXRATE = 25000                 # units of 50 bytes a second
TICKS = 3003                    # one frame at 29.97 Hz, in 90 kHz
FIRST = 90000                   # when the first frame is shown
STD = 251                       # the decoder's buffer, in KB


def stamp(prefix, t):
    return bytes([prefix << 4 | (t >> 29 & 0xE) | 1, t >> 22 & 0xFF, (t >> 14 & 0xFE) | 1, t >> 7 & 0xFF, (t << 1 & 0xFE) | 1])


def pack_header(scr27):
    base, ext = divmod(scr27, 300)
    v = (1 << 46) | ((base >> 30 & 7) << 43) | (1 << 42) | ((base >> 15 & 0x7FFF) << 27) | (1 << 26) | ((base & 0x7FFF) << 11) | (1 << 10) | (ext << 1) | 1
    return b'\0\0\1\xBA' + v.to_bytes(6, 'big') + (MUXRATE << 2 | 3).to_bytes(3, 'big') + b'\xF8'


def system_header():
    rate = (1 << 23 | MUXRATE << 1 | 1).to_bytes(3, 'big')
    body = rate + bytes([0x04, 0xE1, 0x7F])     # no audio, one video stream
    body += struct.pack('>BH', 0xE0, 0xC000 | 1 << 13 | STD)
    return b'\0\0\1\xBB' + struct.pack('>H', len(body)) + body


def frames(stream):
    """splits at the access unit delimiters"""
    at = []
    i = stream.find(b'\0\0\0\1\x09')
    while i >= 0:
        at.append(i)
        i = stream.find(b'\0\0\0\1\x09', i + 5)
    return [stream[a:b] for a, b in zip(at, at[1:] + [len(stream)])]


def mux(stream, width, height):
    units = frames(stream)
    starts, at = [], 0
    for unit in units:
        starts.append(at)
        at += len(unit)
    out = []
    # The stream runs through the packs without gaps. A packet carries the time of the first frame that starts
    # in it. A pack is sent up to half a second before that, but no faster than the rate
    clock, pos, n = 0, 0, 0
    while pos < len(stream):
        pack = pack_header(clock)
        if not out:
            pack += system_header()
        extra = b'\x1E' + struct.pack('>H', 0x4000 | 1 << 13 | STD) if not out else b''
        room = SECTOR - len(pack) - 9 - len(extra)
        head = b''
        if n < len(units) and starts[n] <= pos + room - 5 - 8:
            head = stamp(2, FIRST + n * TICKS)
            room -= 5
        flags = (0x80 if head else 0) | (1 if extra else 0)
        head += extra
        part = stream[pos:pos + room]
        for start in starts[n:n + 40]:
            if pos + room - 8 < start < pos + room and start > pos:
                part = stream[pos:start]        # the start code of a frame stays in one piece
        left = room - len(part)
        if 0 < left < 7:
            head += b'\xFF' * left               # too little for a padding packet
            left = 0
        pack += b'\0\0\1\xE0' + struct.pack('>HBBB', 3 + len(head) + len(part), 0x81, flags, len(head)) + head + part
        if left:
            pack += b'\0\0\1\xBE' + struct.pack('>H', left - 6) + b'\xFF' * (left - 6)
        assert len(pack) == SECTOR
        out.append(pack)
        pos += len(part)
        while n < len(units) and starts[n] < pos:
            n += 1
        clock = max(clock + SECTOR * 27000000 // (MUXRATE * 50), (n * TICKS + FIRST - 45000) * 300)
    data = b''.join(out)

    end = FIRST + len(units) * TICKS
    times = FIRST.to_bytes(6, 'big') + end.to_bytes(6, 'big')
    entry = struct.pack('>BBHIIBB2x', 0xE0, 0, 0x2000 | STD, 0, 0, width // 16, height // 16)
    streams = struct.pack('>H', 1) + entry
    group = struct.pack('>H', 1) + times + struct.pack('>I', len(streams)) + streams
    info = times + struct.pack('>IIBB', MUXRATE, FIRST, 2, 1) + struct.pack('>I', len(group)) + group
    header = b'PSMF0012' + struct.pack('>II', SECTOR, len(data))
    header = header.ljust(0x50, b'\0') + struct.pack('>I', len(info)) + info
    return header.ljust(SECTOR, b'\0') + data
