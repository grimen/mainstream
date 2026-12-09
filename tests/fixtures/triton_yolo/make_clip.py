"""Generate a deterministic person-and-vehicle scene for the two YOLO variants."""
import hashlib
import os
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent
WIDTH, HEIGHT, FRAMES, FPS, SEED = 640, 360, 8, 4, 460
with tempfile.TemporaryDirectory(prefix='frames-', dir=ROOT) as temp:
    temp_dir = Path(temp)
    for frame in range(FRAMES):
        pixels = bytearray(WIDTH * HEIGHT * 3)
        person_x = 115 + frame * 3
        car_x = 330 + frame * 2
        for y in range(HEIGHT):
            for x in range(WIDTH):
                noise = (x * 13 + y * 7 + SEED) & 7
                color = (120 + noise, 168 + noise, 212 + noise) if y < 250 else (75 + noise, 80 + noise, 84 + noise)
                head = (x - person_x) ** 2 + (y - 116) ** 2 <= 18 ** 2
                torso = person_x - 18 <= x <= person_x + 18 and 134 <= y <= 216
                leg = (person_x - 16 <= x <= person_x - 5 or person_x + 5 <= x <= person_x + 16) and 216 < y <= 266
                if head or torso or leg:
                    color = (38, 50, 68)
                car_body = car_x <= x <= car_x + 190 and 205 <= y <= 265
                car_roof = car_x + 38 <= x <= car_x + 151 and 169 <= y < 205
                wheel = ((x - car_x - 38) ** 2 + (y - 266) ** 2 <= 15 ** 2 or
                         (x - car_x - 153) ** 2 + (y - 266) ** 2 <= 15 ** 2)
                if car_body or car_roof:
                    color = (190, 48, 42)
                if wheel:
                    color = (21, 24, 30)
                i = (y * WIDTH + x) * 3
                pixels[i:i + 3] = bytes(color)
        (temp_dir / f'frame{frame:02d}.ppm').write_bytes(
            f'P6\n{WIDTH} {HEIGHT}\n255\n'.encode() + pixels)
    out = ROOT / 'person-car-8f.mp4'
    subprocess.run(['ffmpeg', '-hide_banner', '-loglevel', 'error', '-y',
                    '-framerate', str(FPS), '-i', str(temp_dir / 'frame%02d.ppm'),
                    '-frames:v', str(FRAMES), '-c:v', 'libx264', '-threads', '1',
                    '-pix_fmt', 'yuv420p', '-x264-params', 'scenecut=0:open_gop=0',
                    '-movflags', '+faststart', str(out)], check=True,
                   env={**os.environ, 'LC_ALL': 'C'})
    print(hashlib.sha256(out.read_bytes()).hexdigest())
