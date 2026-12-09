"""Same-frame RGBA metrics for the OpenCV dsexample. Raw 0-255 RGB, 4-pixel box border excluded."""
import math


def _clip_box(box, width, height):
    try:
        left = float(box["left"])
        top = float(box["top"])
        bw = float(box["width"])
        bh = float(box["height"])
    except (KeyError, TypeError, ValueError):
        return None
    if not all(math.isfinite(v) for v in (left, top, bw, bh)) or bw <= 0 or bh <= 0:
        return None
    x0 = max(0, min(width, math.floor(left)))
    y0 = max(0, min(height, math.floor(top)))
    x1 = max(0, min(width, math.ceil(left + bw)))
    y1 = max(0, min(height, math.ceil(top + bh)))
    if x1 <= x0 or y1 <= y0:
        return None
    return x0, y0, x1, y1


def measure_rgba(pre, post, width, height, boxes, border=4):
    """Return inside variance ratio and mean absolute RGB deltas.

    Inside pixels are detector-box interiors with a `border` of pixels removed
    on each side. Outside pixels are everything outside the full boxes. The
    border ring is in neither region. Channels are raw RGB bytes, not alpha
    and not a 0-1 normalization.
    """
    if width <= 0 or height <= 0:
        raise ValueError("empty frame")
    need = width * height * 4
    if len(pre) != need or len(post) != need:
        raise ValueError("plane size does not match width and height")
    if border < 0:
        raise ValueError("negative border")
    covered = bytearray(width * height)
    inside = bytearray(width * height)
    valid = 0
    for box in boxes:
        clipped = _clip_box(box, width, height)
        if clipped is None:
            continue
        valid += 1
        x0, y0, x1, y1 = clipped
        for y in range(y0, y1):
            row = y * width
            for x in range(x0, x1):
                covered[row + x] = 1
        ix0, iy0 = x0 + border, y0 + border
        ix1, iy1 = x1 - border, y1 - border
        if ix1 <= ix0 or iy1 <= iy0:
            continue
        for y in range(iy0, iy1):
            row = y * width
            for x in range(ix0, ix1):
                inside[row + x] = 1
    if valid == 0:
        raise ValueError("no visible box")
    n_in = sum(inside)
    n_out = width * height - sum(covered)
    if n_in == 0 or n_out == 0:
        raise ValueError("inside and outside regions are both required")

    def region_var(buf, flag):
        count = n_in if flag else n_out
        means = []
        for channel in range(3):
            total = 0.0
            for index, bit in enumerate(inside if flag else covered):
                if bit != flag:
                    continue
                total += buf[index * 4 + channel]
            means.append(total / count)
        acc = 0.0
        for channel, mean in enumerate(means):
            var = 0.0
            for index, bit in enumerate(inside if flag else covered):
                if bit != flag:
                    continue
                delta = buf[index * 4 + channel] - mean
                var += delta * delta
            acc += var / count
        return acc / 3.0

    def mean_abs(flag):
        count = n_in if flag else n_out
        total = 0.0
        for index, bit in enumerate(inside if flag else covered):
            if bit != flag:
                continue
            base = index * 4
            for channel in range(3):
                total += abs(int(post[base + channel]) - int(pre[base + channel]))
        return total / (count * 3.0)

    pre_var = region_var(pre, 1)
    post_var = region_var(post, 1)
    if not math.isfinite(pre_var) or pre_var <= 0:
        raise ValueError("inside region has no texture")
    ratio = post_var / pre_var
    inside_delta = mean_abs(1)
    outside_delta = mean_abs(0)
    for name, value in (
        ("inside_variance_ratio", ratio),
        ("inside_mean_abs_delta", inside_delta),
        ("outside_mean_abs_delta", outside_delta),
    ):
        if not math.isfinite(value):
            raise ValueError(f"{name} is not finite")
    return {
        "inside_variance_ratio": ratio,
        "inside_mean_abs_delta": inside_delta,
        "outside_mean_abs_delta": outside_delta,
        "n_inside": n_in,
        "n_outside": n_out,
        "pixel_channel_scale": 255,
    }
