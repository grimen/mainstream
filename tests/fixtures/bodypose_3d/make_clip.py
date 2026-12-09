"""Generate a deterministic moving-person clip without upstream binary media."""
import hashlib
import os
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent
WIDTH, HEIGHT, FRAMES, FPS, SEED = 320, 180, 12, 6, 464
with tempfile.TemporaryDirectory(prefix='frames-', dir=ROOT) as temp:
    frame_dir = Path(temp)
    for frame in range(FRAMES):
        center = 125 + frame * 4
        pixels = bytearray(WIDTH * HEIGHT * 3)
        for y in range(HEIGHT):
            for x in range(WIDTH):
                noise = (x * 19 + y * 11 + SEED) & 7
                color = (140 + noise, 175 + noise, 205 + noise) if y < 155 else (70 + noise, 90 + noise, 70 + noise)
                head = (x - center) ** 2 + (y - 50) ** 2 <= 11 ** 2
                torso = center - 13 <= x <= center + 13 and 61 <= y <= 113
                arms = ((center - 28 <= x < center - 13 or center + 13 < x <= center + 28) and 68 <= y <= 105)
                legs = ((center - 12 <= x <= center - 3 or center + 3 <= x <= center + 12) and 113 < y <= 155)
                if head or torso or arms or legs:
                    color = (45, 50, 65)
                i = (y * WIDTH + x) * 3
                pixels[i:i + 3] = bytes(color)
        (frame_dir / f'frame{frame:02d}.ppm').write_bytes(
            f'P6\n{WIDTH} {HEIGHT}\n255\n'.encode() + pixels)
    out = ROOT / 'person-12f.mp4'
    subprocess.run(['ffmpeg', '-hide_banner', '-loglevel', 'error', '-y',
                    '-framerate', str(FPS), '-i', str(frame_dir / 'frame%02d.ppm'),
                    '-frames:v', str(FRAMES), '-c:v', 'libx264', '-threads', '1',
                    '-pix_fmt', 'yuv420p', '-x264-params', 'scenecut=0:open_gop=0',
                    '-movflags', '+faststart', str(out)], check=True,
                   env={**os.environ, 'LC_ALL': 'C'})
    print(hashlib.sha256(out.read_bytes()).hexdigest())
