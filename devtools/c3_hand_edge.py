"""nx2arm-c3: the light blue edge of the hand's pop-up (a silent kill), made from the red one the asked keys beat with and kept beside it in both sheets
(themes/crysis3/phone.png, phone_verde.png: 184 x 184 at 1840, 2864; gfx_vk_present.c ov_c3_edge). Usage: c3_hand_edge.py"""
from pathlib import Path
from PIL import Image
import numpy as np
T = Path(__file__).resolve().parent.parent / 'nxnative/dm/android/themes/crysis3'
RED, OUT, N, BLUE = (1712, 2452), (1840, 2864), 184, (70, 205, 255)
for name in ('phone.png', 'phone_verde.png'):
    s = Image.open(T / name).convert('RGBA'); x = np.array(s.crop((*RED, RED[0] + N, RED[1] + N))).astype(float)
    m = np.clip((x[..., 0] - x[..., 1]) / 140, 0, 1)[..., None]; x[..., :3] = x[..., :3] * (1 - m) + np.array(BLUE) * m
    s.paste(Image.fromarray(x.round().astype('uint8')), OUT); s.save(T / name)
