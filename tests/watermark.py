"""Windows integration and native regression checks for the optional MarkedMP4 plugin."""

import argparse
import ctypes
import json
import shutil
import struct
import subprocess
import sys
import tempfile
import zlib
from itertools import pairwise
from pathlib import Path

import av
import numpy as np
from text_signal import measure
from verify_watermark import compare, reconstruction, retained_samples

ROOT = Path(__file__).resolve().parents[1]


def fixture(work, empty=False):
    """An RGBA PNG with transparent blue and half-transparent red halves."""

    def chunk(tag, data):
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data))

    header = struct.pack(">IIBBBBB", 128, 64, 8, 6, 0, 0, 0)
    left = b"\x00\x00\xff\x00"
    right = left if empty else b"\xff\x00\x00\x80"
    row = b"\0" + left * 64 + right * 64
    file = work / ("empty.png" if empty else "test.png")
    file.write_bytes(
        b"\x89PNG\r\n\x1a\n"
        + chunk(b"IHDR", header)
        + chunk(b"IDAT", zlib.compress(row * 64))
        + chunk(b"IEND", b"")
    )
    return file


def native(executable):
    with tempfile.TemporaryDirectory(prefix="watermark-native-") as tmp:
        work = Path(tmp)
        (work / "settings").mkdir()
        fixture(work)
        fixture(work, empty=True)
        test = work / "test_watermark.exe"
        shutil.copyfile(executable, test)
        subprocess.run([test], cwd=work, check=True, timeout=30)


def source(
    ffmpeg,
    work,
    name,
    params,
    pattern="testsrc2",
    size="640x368",
    seconds=3,
    audio_rates=(44100,),
    vf=None,
):
    movie = work / (name + ".mp4")
    sep = ":" if "=" in pattern else "="
    inputs = ["-f", "lavfi", "-i", f"{pattern}{sep}size={size}:rate=60"]
    for i, rate in enumerate(audio_rates):
        inputs += ["-f", "lavfi", "-i", f"sine=frequency={997 + i * 121}:sample_rate={rate}"]
    if audio_rates:
        inputs += ["-map", "0:v"]
        for i in range(len(audio_rates)):
            inputs += ["-map", f"{i + 1}:a"]
        inputs += ["-c:a", "aac"]
    if vf:
        inputs += ["-vf", vf, "-fps_mode", "vfr"]
    subprocess.run(
        [
            ffmpeg,
            "-v",
            "error",
            "-nostdin",
            *inputs,
            "-t",
            str(seconds),
            "-c:v",
            "libx264",
            "-preset",
            "veryfast",
            "-threads",
            "3",
            "-x264-params",
            params + ":scenecut=0",
            movie,
        ],
        check=True,
        timeout=120,
    )
    return movie


def export(
    app, work, name, inputs, container="MarkedMP4", start=0, end=None, reject=False, tracks=0
):
    def quote(path):
        return json.dumps(path.as_posix(), ensure_ascii=False)

    movie = work / (name + ".mp4")
    previous = b"keep existing output"
    if reject:
        movie.write_bytes(previous)
    script = work / (name + ".adm.py")
    lines = [
        "#PY",
        "adm=Avidemux()",
        "ed=Editor()",
        'adm.videoCodec("Copy")',
        (
            f'adm.setContainer("{container}","muxerType=0","optimize=1",'
            '"forceAspectRatio=False","aspectRatio=1","displayWidth=1280",'
            '"rotation=0","clockfreq=0")'
        ),
        "adm.loadVideo(" + quote(inputs[0]) + ")",
    ]
    lines.extend("adm.appendVideo(" + quote(src) + ")" for src in inputs[1:])
    if tracks:
        lines.append("adm.audioClearTracks()")
        for i in range(tracks):
            lines.extend([f"adm.audioAddTrack({i})", f'adm.audioCodec({i},"copy")'])
    lines.extend(
        [
            f"adm.markerA={start}",
            "adm.markerB=" + (str(end) if end else "ed.getVideoDuration()"),
            "adm.save(" + quote(movie) + ")",
        ]
    )
    script.write_text("\n".join(lines) + "\n", encoding="utf-8")
    log = work / (name + ".log")
    patches = work / (name + ".patch")
    with log.open("wb") as out, patches.open("wb") as err:
        subprocess.run(
            [app / "avidemux_cli_portable.exe", "--nogui", "--run", script, "--quit"],
            stdout=out,
            stderr=err,
            timeout=180,
            check=True,
        )
    if list(work.glob("MarkedMP4-*.partial.mp4")):
        raise RuntimeError(f"{name} left an incomplete file")
    if reject:
        if movie.read_bytes() != previous or b"ERROR:" not in patches.read_bytes():
            raise RuntimeError(f"{name} did not reject safely")
    elif not movie.is_file() or "failed=0" not in log.read_text(errors="replace"):
        raise RuntimeError(f"Failed to save {name}, see {log} and {patches}")
    return movie


def check_stamp(movie, png=False):
    """Uniform frames must keep their background and show a stamp throughout."""
    seen = 0
    with av.open(str(movie), options={"ignore_editlist": "1"}) as f:
        for frame in f.decode(video=0):
            image = frame.to_ndarray(format="rgb24")
            bg = image[0, 0].astype(int)
            if np.abs(image[:-32].astype(int) - bg).max() > 2:
                raise ValueError(f"{movie.name} changed a constant background")
            mark = image[-16:, -96:].astype(int)
            if png:
                if (
                    mark[:, -8:, 0].mean() < 90
                    or mark[:, -8:, 2].mean() > 10
                    or mark[:, -32:-20].max() > 12
                ):
                    raise ValueError("PNG color or alpha mismatch")
            elif np.count_nonzero(np.abs(mark[:, :, 0] - bg[0]) > 8) < 30:
                raise ValueError(f"No visible text at picture {seen} of {movie.name}")
            seen += 1
        if not seen or seen != f.streams.video[0].frames:
            raise ValueError("Missing video pictures")


def lettering_height(movie, height, right):
    """Measure the decoded strokes, so a larger empty canvas cannot pass."""
    with av.open(str(movie)) as f:
        image = next(f.decode(video=0)).to_ndarray(format="gray")
    # On a black background, opaque stroke interiors at 10% are about 25/255.
    y, x = np.nonzero(image >= 15)
    if not len(y) or y.min() < image.shape[0] - height:
        raise ValueError(f"Missing or misplaced text in {movie.name}")
    edge = image.shape[1] - right
    if not edge - height // 2 <= x.max() < edge:
        raise ValueError(f"Wrong right margin in {movie.name}")
    return int(y.max() - y.min() + 1)


def check_motion(app, work, ffmpeg):
    """A pan must not pull the previous picture's lettering into the copied picture."""

    def luma(movie):
        with av.open(str(movie), options={"ignore_editlist": "1"}) as f:
            for frame in f.decode(video=0):
                plane = frame.planes[0]
                y = np.frombuffer(plane, dtype=np.uint8, count=plane.height * plane.line_size)
                yield y.reshape(plane.height, plane.line_size)[:, : plane.width].astype(np.int16)

    config = app / "settings/watermark.ini"
    # Use two strengths so that ordinary lossy changes to the underlying
    # moving scene are not mistaken for a second copy of the mark.
    for axis, step in (("vertical", 0.01087), ("horizontal", 0.01875)):
        for direction in (-1, 1):
            name = f"pan-{axis}-{direction}"
            movie = source(
                ffmpeg,
                work,
                name,
                "keyint=90:bframes=3",
                audio_rates=(),
                vf=f"scroll={axis}={step * direction}",
            )
            outputs = []
            for opacity in (10, 100):
                config.write_text(
                    "[Watermark]\nMode=Text\nText=TEST\nRightMargin=80\n"
                    f"Opacity={opacity}\nHeight=16\n",
                    encoding="utf-16",
                )
                output = export(app, work, f"{name}-{opacity}", [movie])
                if reconstruction(output, output.with_suffix(".patch")) != 180:
                    raise ValueError(f"{name} lost pictures")
                outputs.append(output)
            for i, (faint, bold) in enumerate(zip(*map(luma, outputs), strict=True)):
                delta = np.abs(faint - bold)
                # The 16px TEST label fits into a 64px wide box. Allow small
                # differences in adjacent blocks due to transform coding.
                area = delta[-16:, -144:-80]
                if area.max() < 64:
                    raise ValueError(f"{name} missing opacity change at picture {i}")
                area.fill(0)
                if delta.max() > 32:
                    raise ValueError(f"{name} visible trail at picture {i}")
    print("Moving backgrounds and both opacity settings passed.")


def gui_defaults(app, work, source_file):
    """Exercise the actual GUI executable and its startup script without showing a window."""
    outputs = [work / "first.mp4", work / "drugi zapis Łódź.mp4"]
    before = export(app, work, "gui-copy", [source_file], "SafeMP4")
    script = work / "gui.adm.py"
    lines = [
        "#PY",
        "adm=Avidemux()",
        "ed=Editor()",
        f'adm.loadVideo("{source_file.as_posix()}")',
        "adm.markerA=0",
        "adm.markerB=ed.getVideoDuration()",
    ]
    lines.extend(f'adm.save("{path.as_posix()}")' for path in outputs)
    script.write_text("\n".join(lines) + "\n", encoding="utf-8")
    startup = subprocess.STARTUPINFO()
    startup.dwFlags |= subprocess.STARTF_USESHOWWINDOW
    startup.wShowWindow = 0
    with (work / "gui.log").open("wb") as stream:
        subprocess.run(
            [app / "avidemux_portable.exe", "--nogui", "--run", script, "--quit"],
            startupinfo=startup,
            cwd=work,
            stdout=stream,
            stderr=subprocess.STDOUT,
            check=True,
            timeout=120,
        )
    for path in outputs:
        compare(before, path)
    print("GUI default, consecutive saves and UTF-8 output passed.")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--ffmpeg", default="ffmpeg")
    parser.add_argument(
        "--work-dir", type=Path, required=True, help="Fresh location for the test app and outputs"
    )
    parser.add_argument("--build-dir", type=Path, default=ROOT / "build")
    parser.add_argument("--source", type=Path, help="Exact supported Avidemux installation")
    args = parser.parse_args()
    if sys.platform != "win32":
        parser.error("Use Windows with the native test builds.")
    ctypes.windll.kernel32.SetErrorMode(3)
    work = args.work_dir.resolve()
    work.mkdir(parents=True, exist_ok=False)
    build = args.build_dir.resolve()
    native(build / "test_watermark.exe")
    app = work / "app"
    setup = [
        sys.executable,
        ROOT / "setup_portable.py",
        "--destination",
        app,
        "--watermark-plugin",
        build / "libADM_mx_marked_mp4_verify.dll",
        "--watermark-text",
        "TEST",
        "--watermark-height",
        "24",
    ]
    if args.source:
        setup += ["--source", args.source]
    subprocess.run(setup, check=True, timeout=180)
    config = app / "settings/watermark.ini"
    initial = config.read_text(encoding="utf-16")
    if "Height=24" not in initial.splitlines():
        raise ValueError("Setup did not apply the requested watermark height")
    startup = (app / "settings/defaultSettings.py").read_text()
    if 'setContainer("MarkedMP4"' not in startup or 'videoCodec("Copy")' not in startup:
        raise ValueError("Wrong portable startup settings")
    ffmpeg = args.ffmpeg
    black = source(ffmpeg, work, "black", "keyint=90", "color=black", audio_rates=())
    white = source(ffmpeg, work, "white", "keyint=90", "color=white", audio_rates=())
    moving = source(ffmpeg, work, "moving", "keyint=60:bframes=3:weightp=2")
    padded = source(ffmpeg, work, "padded", "keyint=90:8x8dct=0", size="640x360")
    right = source(ffmpeg, work, "right", "keyint=60:bframes=0", size="854x480")
    long = source(ffmpeg, work, "long", "keyint=800", seconds=12)
    recovery = source(ffmpeg, work, "recovery", "open-gop=1:keyint=120:bframes=3", seconds=8)
    variable = source(
        ffmpeg,
        work,
        "variable",
        "keyint=60:bframes=4",
        audio_rates=(44100, 48000),
        vf=r"select=not(eq(mod(n\,11)\,4))",
    )
    gui_defaults(app, work, moving)
    # Keep the 16 px calibration clips and single-row regression cases.
    config.write_text(initial.replace("Height=24", "Height=16"), encoding="utf-16")
    for label, inputs, start in [
        ("dark", [black], 0),
        ("bright", [white], 0),
        ("padded", [padded], 0),
        ("right", [right], 0),
        ("long", [long], 0),
        ("cut", [recovery], 4000000),
        ("mixed", [moving, recovery], 0),
        ("variable", [variable], 0),
    ]:
        tracks = 2 if label == "variable" else 0
        before = export(app, work, label + "-copy", inputs, "SafeMP4", start, tracks=tracks)
        after = export(app, work, label + "-marked", inputs, "MarkedMP4", start, tracks=tracks)
        result = compare(before, after)
        if label == "variable":
            with av.open(str(after)) as f:
                pts = sorted(p.pts for p in f.demux(video=0) if p.size)
                intervals = {b - a for a, b in pairwise(pts)}
                if len(f.streams.audio) != 2 or len(intervals) < 2:
                    raise ValueError(
                        "Expected two audio tracks and variable presentation intervals"
                    )
        checked, drift = retained_samples(before, after, after.with_suffix(".patch"))
        result["patches_checked"] = checked
        if checked != result["packets"][0] or drift["Y"]["samples"] <= 0:
            raise ValueError(f"{label} incomplete picture comparison")
        subprocess.run(
            [
                ffmpeg,
                "-v",
                "error",
                "-xerror",
                "-nostdin",
                "-i",
                after,
                "-map",
                "0",
                "-f",
                "null",
                "-",
            ],
            check=True,
            timeout=120,
        )
        if label in ("dark", "bright"):
            check_stamp(after)
            if any(d["max_change"] > 2 for d in drift.values()):
                raise ValueError(f"{label} altered a constant background outside the patch")
        print(label, result, flush=True)
    calibration = (work / "dark-marked.mp4", work / "bright-marked.mp4")
    for candidate in ("mixed-marked.mp4", "mixed-copy.mp4"):
        signal = measure(work / "mixed-copy.mp4", work / candidate, *calibration, 64, 16, 0)
        expected = 0 if candidate == "mixed-marked.mp4" else signal["pictures"]
        if signal["nonpositive"] != expected:
            raise ValueError(f"Unexpected text contrast in {candidate}: {signal}")
    for label, params in [("multiple", "slices=3:keyint=90"), ("cavlc", "cabac=0:keyint=90")]:
        bad = source(ffmpeg, work, label, params)
        export(app, work, label + "-rejected", [bad], reject=True)
        if label == "multiple":
            export(app, work, "unsupported-append", [moving, bad], reject=True)
    check_motion(app, work, ffmpeg)
    previous = lettering_height(work / "dark-marked.mp4", 16, 0)
    for height in (24, 32, 48, 64):
        config.write_text(
            f"[Watermark]\nMode=Text\nText=TEST\nRightMargin=80\nOpacity=10\nHeight={height}\n",
            encoding="utf-16",
        )
        solid = export(app, work, f"height-{height}-black", [black])
        current = lettering_height(solid, height, 80)
        if current <= previous:
            raise ValueError(f"Lettering failed to grow at {height} px")
        previous = current
        after = export(app, work, f"height-{height}", [moving])
        compare(work / "gui-copy.mp4", after)
        if reconstruction(after, after.with_suffix(".patch")) != 180:
            raise ValueError(f"Incorrect number of pictures at height {height}")
        if height == 24:
            # The 24 px mark plus 8 px bottom padding fits two macroblock rows exactly.
            after = export(app, work, "height-24-padded", [padded])
            compare(work / "padded-copy.mp4", after)
            if reconstruction(after, after.with_suffix(".patch")) != 180:
                raise ValueError("Incorrect number of pictures for the padded 24 px mark")
    for name in ("test", "empty", "missing"):
        path = work / (name + ".png") if name == "missing" else fixture(work, empty=name == "empty")
        config.write_text(
            f"[Watermark]\nMode=PNG\nPNG={path}\nOpacity=100\nHeight=16\n", encoding="utf-16"
        )
        after = export(app, work, name + "-image", [black], reject=name != "test")
        if name == "test":
            check_stamp(after, png=True)
            reconstruction(after, after.with_suffix(".patch"))
    print("All MarkedMP4 checks passed.")


if __name__ == "__main__":
    main()
