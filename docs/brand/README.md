# mainstream brand assets

Pixel-art logotype and icon in an 80s arcade style, plus the "LOGO A" title
screen. Every mark uses one colour set that works on both black and white
backgrounds, so there are no separate dark and light variants.

![mainstream logotype](logotype.gif)

## Files

| File | What it is |
| --- | --- |
| `logotype.svg` | Logotype, plain |
| `logotype-outline.svg` | Logotype with a 1-pixel near-black outline |
| `icon.svg` | Icon (four-band play arrow), plain |
| `icon-outline.svg` | Icon with outline |
| `logotype.gif`, `logotype-outline.gif` | Animated: the loading bar fills to about 70%, holds, loops |
| `icon.gif`, `icon-outline.gif` | Animated: the bands light up left to right, hold, loop |
| `preview.svg` | All four static marks on black and white |
| `logo-a.svg` | LOGO A: animated arcade title screen with the GPU select menu |
| `logo-a.txt` | LOGO A as plain text, for terminals and logs |

All SVGs and GIFs have transparent backgrounds, except `logo-a.svg`, which
draws its own black screen. The GIFs use 1-bit transparency, which is enough
because pixel art has no soft edges.

## Colours

| Role | Colour |
| --- | --- |
| Red | `#ff2e3a` |
| Lime | `#a6e000` |
| Cyan | `#00d6c4` |
| Blue | `#3f7dff` |
| Outline | `#141414` |
| Unloaded bar | `#888888` dots (plain), `#808080` blocks (outlined) |

The icon uses the four colours directly, one per band. The logotype gives
each letter one solid colour, blended between them from red to blue. The
loading bar uses the same blend per column. Its unloaded part, under "EAM",
is a nod to GPU vendors that are still to come.

LOGO A's GPU menu is the only place that uses vendor colours: AMD red,
NVIDIA green and Intel blue.

## Trademarks

"DeepStream" and "NVIDIA" are trademarks of NVIDIA Corporation. LOGO A
mentions them only to describe compatibility; see [NOTICE](../../NOTICE).
