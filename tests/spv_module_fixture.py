"""The synthetic SPIR-V module bytes and the reflection record the translator answers with, shared by the shader tests (not a test module)."""
import struct


def reflection(key='0000000000000001', stage='cs'):
    return dict(key=key, stage=stage, cbufs=[], sbufs=[], textures=[], images=[])


def module(stage):
    model = 5 if stage == 'cs' else 0
    w = [0x07230203, 0x10300, 0, 6, 0,
         2 << 16 | 17, 1, 3 << 16 | 14, 0, 1,
         5 << 16 | 15, model, 4, 0x6e69616d, 0,
         6 << 16 | 16, 4, 17, 1, 1, 1,
         2 << 16 | 19, 1, 3 << 16 | 33, 2, 1,
         5 << 16 | 54, 1, 4, 0, 2, 2 << 16 | 248, 5,
         1 << 16 | 253, 1 << 16 | 56]
    return struct.pack(f'<{len(w)}I', *w)
