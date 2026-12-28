"""Check the imprint of an outlined text mark on every decoded picture.

Use matching SafeMP4 and MarkedMP4 exports and two marked calibration clips
on solid limited-range black and white. This diagnostic assumes 10% white
text with the dark outline, at the same size and position in all marked clips.
It measures changes at expected letter positions, not human legibility.
"""

import argparse
import json
from pathlib import Path

import av
import numpy as np


def patches(file, width, height, right, threads):
    with av.open(str(file), options={"ignore_editlist": "1"}) as f:
        video = f.streams.video[0]
        video.codec_context.options = {"flags2": "+showall"}
        video.codec_context.thread_type = "FRAME"
        video.codec_context.thread_count = threads
        for frame in f.decode(video):
            if frame.format.name not in ("yuv420p", "yuvj420p"):
                raise ValueError(f"{file} is not 8-bit 4:2:0")
            plane = frame.planes[0]
            x = plane.width - right - width
            if x < 0 or height > plane.height:
                raise ValueError("Text area outside the frame")
            view = np.frombuffer(plane, np.uint8, count=plane.height * plane.line_size)
            yield frame.pts, view.reshape(plane.height, plane.line_size)[-height:, x : x + width]


def measure(original, marked, black, white, width, height, right, threads=7):
    """Measure signed luma change at letter strokes relative to their dark outlines."""

    def reference(path):
        iterator = patches(path, width, height, right, 1)
        try:
            return next(iterator)[1].copy()
        finally:
            iterator.close()

    # At 10% the strongest possible shift is about 22 levels. Keep only
    # samples at least 14 above limited-range black or 15 below white.
    ink = reference(black) >= 16 + 14
    rim = reference(white) <= 235 - 15
    if not ink.any() or not rim.any() or (ink & rim).any():
        raise ValueError("Check calibration region, text and outline settings")
    values = []
    a = patches(original, width, height, right, threads)
    b = patches(marked, width, height, right, threads)
    seen = 0
    before, after = (
        np.empty((512, height, width), np.uint8),
        np.empty((512, height, width), np.uint8),
    )

    def score(n):
        change = after[:n].astype(np.int16) - before[:n]
        values.append(change[:, ink].mean(axis=1) - change[:, rim].mean(axis=1))

    for (pts1, frame1), (pts2, frame2) in zip(a, b, strict=True):
        if pts1 != pts2:
            raise ValueError(f"Different timestamps at frame {seen}")
        slot = seen % 512
        before[slot] = frame1
        after[slot] = frame2
        seen += 1
        if slot == 511:
            score(512)
        if seen % 100000 == 0:
            print(f"Checked {seen} pictures", flush=True)
    if not seen:
        raise ValueError("No pictures")
    if seen % 512:
        score(seen % 512)
    data = np.concatenate(values)
    with av.open(str(marked), options={"ignore_editlist": "1"}) as f:
        if len(data) != f.streams.video[0].frames:
            raise ValueError("Not all stored frames were decoded")
    return {
        "pictures": seen,
        "stroke_pixels": int(ink.sum()),
        "outline_pixels": int(rim.sum()),
        "minimum": float(data.min()),
        "median": float(np.median(data)),
        "maximum": float(data.max()),
        "weakest_frame": int(data.argmin()),
        "nonpositive": int((data <= 0).sum()),
    }


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for role in ("original", "marked", "black", "white"):
        parser.add_argument(role, type=Path)
    parser.add_argument("--width", required=True, type=int)
    parser.add_argument("--height", default=16, type=int)
    parser.add_argument("--right", default=0, type=int)
    parser.add_argument("--threads", default=7, type=int)
    args = parser.parse_args()
    if not (0 <= args.right <= 2048 and 0 < args.width <= 1024 and 0 < args.height <= 64):
        parser.error("Specify a region up to 1024x64 and a right margin from 0 to 2048")
    if not 1 <= args.threads <= 32:
        parser.error("Use 1 to 32 decoder threads")
    report = measure(**vars(args))
    print(json.dumps(report, indent=2))
    if report["nonpositive"]:
        raise SystemExit("Some pictures show no positive text contrast relative to the source.")
