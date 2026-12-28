#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 The LineageOS Project
# SPDX-License-Identifier: Apache-2.0
"""Turn photos into raw NV21 frames for tools/arcfi_tool.

    jpg_to_nv21.py photo.jpg outdir --width 640 --height 480 --augment 24 \\
        --crop 1500,0,2000,2058

The photo is fitted (centre crop) to WxH and written as <name>_NN.nv21. With
--augment N, N slightly different frames are produced (small shift, zoom,
brightness) because the SDK's enrollment wants ~21 distinct frames, not one
repeated.

--crop X,Y,W,H (source pixels) selects the region first, which matters for
wide photos: crop around the face (roughly 4:3, face filling ~40-60% of the
height, centred) so no augmented frame cuts the face off. --jitter limits how
far the crop window may move (0..1, default 0.25).

These are *approximations* of sensor frames (JPEG, BT.601 full range). They are
fine for exercising the ABI and the enroll/recognise state machine, not for
judging real-world accuracy.
"""
import argparse
import os
import random

from PIL import Image, ImageEnhance


def to_nv21(img: Image.Image) -> bytes:
    w, h = img.size
    ycc = img.convert("YCbCr")
    y = ycc.getchannel("Y").tobytes()
    cb = ycc.getchannel("Cb").resize((w // 2, h // 2), Image.BOX).tobytes()
    cr = ycc.getchannel("Cr").resize((w // 2, h // 2), Image.BOX).tobytes()
    vu = bytearray(len(cb) * 2)
    vu[0::2] = cr  # NV21: V first
    vu[1::2] = cb
    return y + bytes(vu)


def fit(img: Image.Image, w: int, h: int, scale=1.0, dx=0.0, dy=0.0) -> Image.Image:
    iw, ih = img.size
    target = w / h
    cw, ch = (ih * target, ih) if iw / ih > target else (iw, iw / target)
    cw, ch = cw / scale, ch / scale
    cx = iw / 2 + dx * (iw - cw) / 2
    cy = ih / 2 + dy * (ih - ch) / 2
    box = (cx - cw / 2, cy - ch / 2, cx + cw / 2, cy + ch / 2)
    return img.crop(tuple(int(round(v)) for v in box)).resize((w, h), Image.LANCZOS)


def main() -> None:
    p = argparse.ArgumentParser()
    p.add_argument("images", nargs="+")
    p.add_argument("outdir")
    p.add_argument("--width", type=int, default=640)
    p.add_argument("--height", type=int, default=480)
    p.add_argument("--augment", type=int, default=1)
    p.add_argument("--crop", help="X,Y,W,H in source pixels, applied before fitting")
    p.add_argument("--jitter", type=float, default=0.25, help="max window shift, 0..1")
    p.add_argument("--zoom", type=float, default=0.12, help="max extra zoom, e.g. 0.12")
    a = p.parse_args()
    if a.width % 2 or a.height % 2:
        p.error("width and height must be even")
    os.makedirs(a.outdir, exist_ok=True)
    rnd = random.Random(1234)
    for path in a.images:
        base = os.path.splitext(os.path.basename(path))[0]
        src = Image.open(path).convert("RGB")
        if a.crop:
            x, y, cw, ch = (int(v) for v in a.crop.split(","))
            if x < 0 or y < 0 or cw <= 0 or ch <= 0 or x + cw > src.width or y + ch > src.height:
                p.error(f"--crop {a.crop} is outside the {src.width}x{src.height} image")
            src = src.crop((x, y, x + cw, y + ch))
        for i in range(a.augment):
            if a.augment == 1:
                frame = fit(src, a.width, a.height)
            else:
                frame = fit(src, a.width, a.height, scale=1 + rnd.uniform(0, a.zoom),
                            dx=rnd.uniform(-a.jitter, a.jitter),
                            dy=rnd.uniform(-a.jitter, a.jitter))
                frame = ImageEnhance.Brightness(frame).enhance(rnd.uniform(0.9, 1.1))
            out = os.path.join(a.outdir, f"{base}_{i:02d}.nv21")
            with open(out, "wb") as f:
                f.write(to_nv21(frame))
    print(f"wrote frames to {a.outdir}")


if __name__ == "__main__":
    main()
