"""Regenerate the deterministic textured OpenCV dsexample input (no model output assumed)."""
import hashlib
import os
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent
WIDTH, HEIGHT, FRAMES, SEED = 640, 360, 3, 455
with tempfile.TemporaryDirectory(prefix='opencv_dsexample-') as temp:
    temp_path = Path(temp)
    for frame in range(FRAMES):
        pixels = bytearray(WIDTH * HEIGHT * 3)
        for y in range(HEIGHT):
            for x in range(WIDTH):
                checker = ((x // 4 + y // 4 + frame) & 1) * 90
                noise = (x * 37 + y * 17 + frame * 13 + SEED) & 31
                offset = (y * WIDTH + x) * 3
                # Road plus textured colored vehicle-shaped regions; detections
                # must still come from a real pinned model at acceptance time.
                vehicle = 130 <= y < 270 and 120 <= x < 500
                pixels[offset:offset + 3] = bytes((min(255, (95 if vehicle else 35) + checker + noise),
                                                    min(255, (45 if vehicle else 80) + checker + noise),
                                                    min(255, (30 if vehicle else 120) + checker + noise)))
        (temp_path / f'frame{frame:02d}.ppm').write_bytes(
            f'P6\n{WIDTH} {HEIGHT}\n255\n'.encode() + pixels)
    out = ROOT / 'textured-traffic.mp4'
    subprocess.run(['ffmpeg', '-hide_banner', '-loglevel', 'error', '-y',
                    '-framerate', '3', '-i', str(temp_path / 'frame%02d.ppm'),
                    '-frames:v', str(FRAMES), '-c:v', 'libx264', '-threads', '1',
                    '-pix_fmt', 'yuv420p', '-x264-params', 'scenecut=0:open_gop=0',
                    '-movflags', '+faststart', str(out)], check=True,
                   env={**os.environ, 'LC_ALL': 'C'})
    print(hashlib.sha256(out.read_bytes()).hexdigest())
