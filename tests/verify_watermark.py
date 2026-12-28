"""Bounded-memory packet comparison of two matching SafeMP4 and MarkedMP4 saves.

Requires PyAV. Pair with a separate strict decoder run, since the packet checks
do not by themselves establish that a decoder can reconstruct the picture.
"""

import argparse
import json
import re
import struct
import zlib
from itertools import zip_longest
from pathlib import Path

import av


def verified_rectangles(movie, log):
    """Yield each decoded frame and the dimensions verified against x264."""
    import numpy as np

    def records():
        pattern = re.compile(rb"\[MarkedMP4\] patch (\d+) (\d+) (\d+) (\d+)\s*$")
        with Path(log).open("rb") as stream:
            for line in stream:
                match = pattern.search(line)
                if match:
                    yield tuple(map(int, match.groups()))

    def corner(plane, w, h):
        samples = np.frombuffer(plane, dtype=np.uint8, count=plane.height * plane.line_size)
        return samples.reshape(plane.height, plane.line_size)[-h:, plane.width - w : plane.width]

    rows = records()
    expected = {}
    seen = 0
    with av.open(str(movie), options={"ignore_editlist": "1"}) as container:
        video = container.streams.video[0]
        # A non-IDR recovery can include a leading B picture hidden by the
        # edit list and by the decoder. Inspect its encoded patch as well.
        video.codec_context.options = {"flags2": "+showall"}
        video.codec_context.thread_type = "FRAME"
        video.codec_context.thread_count = 10
        for packet in container.demux(video):
            if packet.size:
                record = next(rows, None)
                if record is None or record[0] != seen:
                    raise ValueError(f"Missing patch log at picture {seen}")
                index, w, h, checksum = record
                # Attribute output frames to input packets even with B-frame reordering.
                packet.pts = index
                expected[index] = w, h, checksum
                seen += 1
                if len(expected) > 256:
                    raise ValueError(f"No decoder output for earlier input packets before {seen}")
                if seen % 100000 == 0:
                    print(f"Checked {seen - len(expected)} picture reconstructions", flush=True)
            for frame in packet.decode():
                w, h, checksum = expected.pop(frame.pts)
                h -= (-frame.height) % 16
                w -= (-frame.width) % 16
                if not (0 < w <= frame.width and 0 < h <= frame.height):
                    raise ValueError(f"Invalid patch dimensions at packet {frame.pts}")
                y, u, v = frame.planes
                actual = zlib.adler32(corner(y, w, h).tobytes())
                uv = np.stack((corner(u, w // 2, h // 2), corner(v, w // 2, h // 2)), axis=-1)
                actual = zlib.adler32(uv, actual)
                if actual != checksum:
                    raise ValueError(
                        f"Reconstruction mismatch at packet {frame.pts}, {w}x{h} patch"
                    )
                yield frame, w, h
        if expected or next(rows, None) is not None or not seen or seen != video.frames:
            raise ValueError("Incomplete reconstruction check")


def reconstruction(movie, log):
    """Compare checksums spanning the visible Y, U and V samples against x264."""
    return sum(1 for _ in verified_rectangles(movie, log))


def retained_samples(original, marked, log):
    """Measure pixel drift in the retained coding, excluding each replacement rectangle."""
    import numpy as np

    def originals():
        with av.open(str(original), options={"ignore_editlist": "1"}) as f:
            s = f.streams.video[0]
            s.codec_context.options = {"flags2": "+showall"}
            s.codec_context.thread_type = "FRAME"
            s.codec_context.thread_count = 4
            for index, packet in enumerate(f.demux(s)):
                if packet.size:
                    packet.pts = index
                yield from packet.decode()

    def pixels(plane):
        data = np.frombuffer(plane, np.uint8, count=plane.height * plane.line_size)
        return data.reshape(plane.height, plane.line_size)[:, : plane.width]

    seen = 0
    counts = np.zeros(3, dtype=np.int64)
    hist = np.zeros((3, 256), dtype=np.int64)
    for a, (b, w, h) in zip(originals(), verified_rectangles(marked, log), strict=True):
        if a.pts != b.pts or a.width != b.width or a.height != b.height:
            raise ValueError(f"Pictures do not correspond at packet {a.pts}")
        for i, (src, dst) in enumerate(zip(a.planes, b.planes, strict=True)):
            pw, ph = (w, h) if i == 0 else (w // 2, h // 2)
            counts[i] += src.width * src.height - pw * ph
            x, y = pixels(src), pixels(dst)
            changed = x != y
            changed[-ph:, -pw:] = False
            if changed.any():
                values = np.abs(x[changed].astype(np.int16) - y[changed])
                hist[i] += np.bincount(values, minlength=256)
        seen += 1
    report = {}
    for plane, total, bins in zip("YUV", counts, hist, strict=True):
        bins[0] = total - bins.sum()
        report[plane] = {
            "samples": int(total),
            "unchanged": int(bins[0]),
            "absolute_change_sum": int(bins @ np.arange(256)),
            "max_change": int(np.flatnonzero(bins)[-1]),
            "changed_over_16": int(bins[17:].sum()),
        }
    return seen, report


def slices(data):
    """Return original non-picture NAL bytes and coded picture NAL types."""
    pos, length = 0, len(data)
    other, pictures = [], []
    while pos < length:
        if length - pos < 5:
            raise ValueError("truncated NAL length")
        size = struct.unpack_from(">I", data, pos)[0]
        if not 0 < size <= length - pos - 4:
            raise ValueError("invalid NAL length")
        header = data[pos + 4]
        if header & 31 in (1, 5):
            pictures.append(header)
        else:
            other.append(bytes(data[pos : pos + size + 4]))
        pos += size + 4
    return other, pictures


def compare(original, marked):
    with av.open(str(original)) as before, av.open(str(marked)) as after:

        def tracks(container):
            return [
                (s.type, s.time_base, s.codec_context.name, s.codec_context.extradata)
                for s in container.streams
            ]

        if tracks(before) != tracks(after) or len(before.streams.video) != 1:
            raise ValueError("Stream types, time bases or decoder configuration differ")
        v = after.streams.video[0]
        if v.codec_context.codec_tag != "avc3":
            raise ValueError("Expected avc3 video")
        counts = [0] * len(after.streams)
        sizes = [0, 0]
        # Avidemux can interleave differently for different picture sizes.
        # Demux one track at a time to bound memory even for very long files.
        for a, b in zip(before.streams, after.streams, strict=True):

            def packets(container, stream):
                return (p for p in container.demux(stream) if p.size)

            for i, (src, dst) in enumerate(zip_longest(packets(before, a), packets(after, b))):
                if src is None or dst is None:
                    raise ValueError(f"{a.type} packet count differs at {i}")
                if (src.pts, src.dts, src.duration, src.is_keyframe) != (
                    dst.pts,
                    dst.dts,
                    dst.duration,
                    dst.is_keyframe,
                ):
                    raise ValueError(f"{a.type} timestamps or sync flag differ at {i}")
                counts[a.index] += 1
                if a.type != "video":
                    if memoryview(src) != memoryview(dst):
                        raise ValueError(f"{a.type} payload changed at {i}")
                    continue
                ext_a, vcl_a = slices(memoryview(src))
                ext_b, vcl_b = slices(memoryview(dst))
                if ext_a != ext_b or len(vcl_a) != 1 or vcl_b != vcl_a * 2:
                    raise ValueError(f"Unexpected non-picture data or slice layout at {i}")
                sizes[0] += src.size
                sizes[1] += dst.size
            if not counts[a.index] or counts[a.index] != a.frames or a.frames != b.frames:
                raise ValueError(f"Invalid or incomplete {a.type} track {a.index}")
            if a.index + 1 < len(after.streams):
                before.seek(0, backward=True)
                after.seek(0, backward=True)
        return {
            "packets": counts,
            "video_bytes_before": sizes[0],
            "video_bytes_after": sizes[1],
            "size_before": Path(original).stat().st_size,
            "size_after": Path(marked).stat().st_size,
        }


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("original", type=Path, help="SafeMP4 export of the same selection")
    parser.add_argument("marked", type=Path, help="MarkedMP4 export")
    parser.add_argument(
        "--patch-log", type=Path, help="Log from the instrumented build (requires NumPy)"
    )
    parser.add_argument(
        "--drift", action="store_true", help="Measure decoded changes outside the logged patches"
    )
    args = parser.parse_args()
    if args.drift and not args.patch_log:
        parser.error("--drift requires --patch-log")
    result = compare(args.original, args.marked)
    if args.drift:
        result["patches_checked"], result["retained_samples"] = retained_samples(
            args.original, args.marked, args.patch_log
        )
    elif args.patch_log:
        result["patches_checked"] = reconstruction(args.marked, args.patch_log)
    print(json.dumps(result, indent=2))
