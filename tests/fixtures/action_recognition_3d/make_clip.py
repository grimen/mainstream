"""Create a deterministic, stylized walking figure for temporal input validation."""
import hashlib
import os
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent
WIDTH, HEIGHT, FRAMES, SEED = 320, 180, 40, 457


def segment(x, y, x0, y0, x1, y1, radius=3):
    dx, dy = x1 - x0, y1 - y0
    t = max(0.0, min(1.0, ((x - x0) * dx + (y - y0) * dy) / max(1, dx * dx + dy * dy)))
    return (x - x0 - t * dx) ** 2 + (y - y0 - t * dy) ** 2 <= radius * radius


with tempfile.TemporaryDirectory(prefix='frames-', dir=ROOT) as temp:
    frames_dir = Path(temp)
    for frame in range(FRAMES):
        phase = frame % 8
        step = (phase - 4) * 4
        center = 65 + frame * 3
        pixels = bytearray(WIDTH * HEIGHT * 3)
        for y in range(HEIGHT):
            for x in range(WIDTH):
                noise = (x * 17 + y * 29 + SEED) & 15
                sky = y < 145
                color = (100 + noise, 145 + noise, 185 + noise) if sky else (55 + noise, 70 + noise, 60 + noise)
                head = (x - center) ** 2 + (y - 56) ** 2 <= 9 ** 2
                body = segment(x, y, center, 65, center, 110, 5)
                left_arm = segment(x, y, center, 75, center - 18, 93 + step // 2)
                right_arm = segment(x, y, center, 75, center + 18, 93 - step // 2)
                left_leg = segment(x, y, center, 108, center - 13 + step, 140)
                right_leg = segment(x, y, center, 108, center + 13 - step, 140)
                if head or body or left_arm or right_arm or left_leg or right_leg:
                    color = (28, 28, 36)
                i = (y * WIDTH + x) * 3
                pixels[i:i + 3] = bytes(color)
        (frames_dir / f'frame{frame:03d}.ppm').write_bytes(
            f'P6\n{WIDTH} {HEIGHT}\n255\n'.encode() + pixels)
    out = ROOT / 'walk-40f.mp4'
    subprocess.run(['ffmpeg', '-hide_banner', '-loglevel', 'error', '-y',
                    '-framerate', '10', '-i', str(frames_dir / 'frame%03d.ppm'),
                    '-frames:v', str(FRAMES), '-c:v', 'libx264', '-threads', '1',
                    '-pix_fmt', 'yuv420p', '-x264-params', 'scenecut=0:open_gop=0',
                    '-movflags', '+faststart', str(out)], check=True,
                   env={**os.environ, 'LC_ALL': 'C'})
    print(hashlib.sha256(out.read_bytes()).hexdigest())
