"""porter/game_mods.py: the gfx_move operation moves the top-level PlaceObject2 at the given depths."""
import struct
import unittest

from porter.game_mods import _swf_font, _swf_move


def _bits(values):
    out = []
    for v, n in values: out.extend((v >> (n - 1 - k)) & 1 for k in range(n))
    out += [0] * (-len(out) % 8)
    return bytes(int(''.join(map(str, out[i:i + 8])), 2) for i in range(0, len(out), 8))


def _tag(code, t):
    return (struct.pack('<H', (code << 6) | 63) + struct.pack('<I', len(t)) if len(t) >= 63 else struct.pack('<H', (code << 6) | len(t))) + t


def _place(depth, tx, ty, scale=None):
    m = [(1 if scale else 0, 1)] + ([(17, 5), (scale & 0x1ffff, 17), (scale & 0x1ffff, 17)] if scale else []) + [(0, 1), (16, 5), (tx & 0xffff, 16), (ty & 0xffff, 16)]
    return _tag(26, bytes([0x06]) + struct.pack('<HH', depth, depth + 1) + _bits(m))


def _read_xy(body, depth):
    nb = body[0] >> 3; pos = (5 + 4 * nb + 7) // 8 + 4
    while pos < len(body):
        h = struct.unpack('<H', body[pos:pos + 2])[0]; code, L = h >> 6, h & 63; p = pos + 2
        if L == 63: L = struct.unpack('<I', body[p:p + 4])[0]; p += 4
        t = body[p:p + L]; pos = p + L
        if code == 26 and struct.unpack('<H', t[1:3])[0] == depth:
            bits = ''.join(f'{b:08b}' for b in t[5:]); i = 0
            if bits[i] == '1': n = int(bits[i + 1:i + 6], 2); i += 6 + 2 * n
            else: i += 1
            i += 1; n = int(bits[i:i + 5], 2); i += 5
            sg = lambda s: int(s, 2) - (1 << len(s)) if s[0] == '1' else int(s, 2)
            return sg(bits[i:i + n]), sg(bits[i + n:i + 2 * n])
        if code == 0: break


class GfxMove(unittest.TestCase):
    def test_moves_only_the_depths(self):
        head = _bits([(15, 5), (0, 15), (16000, 15), (0, 15), (11520, 15)]) + b'\x00\x1e\x01\x00'
        body = head + _place(1, 100, 200) + _place(400, 11440, 7900, 65536) + _place(420, -300, 50) + _tag(1, b'') + _tag(0, b'')
        out, moved = _swf_move(body, {400, 420}, -5620, -6400)
        self.assertEqual(moved, {400, 420})
        self.assertEqual(_read_xy(out, 1), (100, 200))
        self.assertEqual(_read_xy(out, 400), (11440 - 5620, 7900 - 6400))
        self.assertEqual(_read_xy(out, 420), (-300 - 5620, 50 - 6400))

    def test_missing_depth_reported(self):
        head = _bits([(15, 5), (0, 15), (16000, 15), (0, 15), (11520, 15)]) + b'\x00\x1e\x01\x00'
        body = head + _place(400, 0, 0) + _tag(0, b'')
        _, moved = _swf_move(body, {400, 394}, 10, 10)
        self.assertEqual(moved, {400})

    def test_letter_height_of_one_field(self):
        head = _bits([(15, 5), (0, 15), (16000, 15), (0, 15), (11520, 15)]) + b'\x00\x1e\x01\x00'
        field = lambda cid, height: _tag(37, struct.pack('<H', cid) + _bits([(8, 5), (0, 8), (100, 8), (0, 8), (90, 8)]) + b'\xed\x33' + struct.pack('<HH', 1, height) + b'\xff' * 4 + b'\0\0')
        body = head + field(2, 320) + field(7, 480) + _tag(0, b'')
        self.assertEqual(_swf_font(body, {'2': [320, 400]}), (head + field(2, 400) + field(7, 480) + _tag(0, b''), {'2'}))
        self.assertEqual(_swf_font(body, {'2': [300, 400]}), (body, set()))


if __name__ == '__main__':
    unittest.main()
