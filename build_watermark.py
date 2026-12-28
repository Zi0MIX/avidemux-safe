"""Build the optional Windows x64 MarkedMP4 DLL with MinGW in Linux or WSL."""

import argparse
import getpass
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

from common import ROOT, sha256

OUT = ROOT / "build"
CODE = ROOT / "src/watermark"
SOURCES = OUT / "marked/sources"
FFMPEG = (
    "https://ffmpeg.org/releases/ffmpeg-7.1.6.tar.xz",
    "d1406dea139dba8b99409d78222272fe25fe30cc5dad7e11c70874f45e4ed17f",
)
X264 = (
    "https://deb.debian.org/debian/pool/main/x/x264/x264_0.164.3108+git31e19f9.orig.tar.gz",
    "41606cb8e788a7f8c4514290646d4ba5c7bc68d9e1ccd1a73f446a90546913eb",
)
CROSS = "x86_64-w64-mingw32-"


def run(*cmd, cwd=None):
    subprocess.run(cmd, check=True, cwd=cwd)


def unpack(archive, directory):
    url, digest = archive
    SOURCES.mkdir(parents=True, exist_ok=True)
    file = SOURCES / url.rsplit("/", 1)[1]
    if not file.exists():
        with tempfile.TemporaryDirectory(dir=SOURCES) as temp:
            path = Path(temp) / file.name
            run("curl", "--fail", "--location", "--retry", "2", "--output", path, url)
            if sha256(path) != digest:
                raise RuntimeError(f"Unexpected download checksum: {file.name}")
            path.replace(file)
    if sha256(file) != digest:
        raise RuntimeError(f"Unexpected source checksum: {file}")
    directory.mkdir()
    run("tar", "-xf", file, "--strip-components=1", "-C", directory)


def temporary_toolchain(work):
    """Use Debian's signed package indices without installing system packages."""
    if os.geteuid() == 0:
        raise RuntimeError("Run --debian-toolchain as an ordinary Debian 13 user.")
    if "VERSION_CODENAME=trixie" not in Path("/etc/os-release").read_text():
        raise RuntimeError("The temporary compiler packages target Debian 13 amd64.")
    lists = work / "lists"
    (lists / "partial").mkdir(parents=True)
    apt = (
        "apt-get",
        "-o",
        f"Dir::State::lists={lists}",
        "-o",
        f"Dir::Cache={work}",
        "-o",
        f"APT::Sandbox::User={getpass.getuser()}",
    )
    run(*apt, "update", cwd=work)
    run(
        *apt,
        "download",
        "gcc-mingw-w64-x86-64-win32",
        "gcc-mingw-w64-x86-64-win32-runtime",
        "binutils-mingw-w64-x86-64",
        "mingw-w64-x86-64-dev",
        "mingw-w64-common",
        "libmpc3",
        "libisl23",
        "libmpfr6",
        "make",
        "nasm",
        "gcc-14-x86-64-linux-gnu",
        "cpp-14-x86-64-linux-gnu",
        "libgcc-14-dev",
        "libc6-dev",
        "linux-libc-dev",
        cwd=work,
    )
    tools = work / "tools"
    for package in work.glob("*.deb"):
        run("dpkg-deb", "-x", package, tools)
    for name in ("lib", "lib64"):
        (tools / name).symlink_to("/" + name, target_is_directory=True)
    bin_dir = tools / "usr/bin"
    (bin_dir / (CROSS + "gcc")).symlink_to(CROSS + "gcc-win32")
    os.environ["PATH"] = str(bin_dir) + os.pathsep + os.environ["PATH"]
    libs = tools / "usr/lib/x86_64-linux-gnu"
    os.environ["LD_LIBRARY_PATH"] = str(libs)
    return f"x86_64-linux-gnu-gcc-14 --sysroot={tools} -B{libs}/ -L/usr/lib/x86_64-linux-gnu"


def build(work, args):
    host = temporary_toolchain(work) if args.debian_toolchain else "cc"
    ff = work / "ffmpeg"
    x264 = work / "x264"
    unpack(FFMPEG, ff)
    unpack(X264, x264)
    run(sys.executable, CODE / "patch_decoder.py", ff)
    run(sys.executable, CODE / "patch_encoder.py", x264)
    compiler = CROSS + "gcc"
    os.environ["CC"] = compiler
    jobs = f"-j{args.jobs}"
    run(
        "./configure",
        "--cross-prefix=" + CROSS,
        "--host=x86_64-w64-mingw32",
        "--enable-static",
        "--disable-cli",
        "--disable-opencl",
        "--bit-depth=8",
        "--chroma-format=420",
        cwd=x264,
    )
    run("make", "-s", jobs, cwd=x264)
    run(
        "./configure",
        "--host-cc=" + host,
        "--target-os=mingw32",
        "--arch=x86_64",
        "--cross-prefix=" + CROSS,
        "--disable-everything",
        "--disable-autodetect",
        "--disable-network",
        "--disable-doc",
        "--disable-debug",
        "--disable-programs",
        "--disable-avformat",
        "--disable-avfilter",
        "--disable-swscale",
        "--disable-swresample",
        "--enable-decoder=h264",
        "--enable-static",
        "--enable-w32threads",
        "--disable-pthreads",
        cwd=ff,
    )
    run("make", "-s", jobs, cwd=ff)
    flags = (
        compiler,
        "-O3",
        "-std=c11",
        "-Wall",
        "-Wextra",
        "-Werror",
        "-I",
        ff,
        "-I",
        x264,
        "-I",
        CODE,
        "-D_WIN32_WINNT=0x0601",
        "-DUNICODE",
        "-D_UNICODE",
    )
    libs = (
        ff / "libavcodec/libavcodec.a",
        ff / "libavutil/libavutil.a",
        x264 / "libx264.a",
        "-static",
        "-lole32",
        "-luser32",
        "-lbcrypt",
        "-lm",
        "-latomic",
        "-lgdi32",
        "-lwindowscodecs",
        "-luuid",
        "-lcomdlg32",
        "-ladvapi32",
        "-s",
        "-Wl,--no-insert-timestamp",
    )
    run(CROSS + "windres", "-I", CODE, "-i", CODE / "dialog.rc", "-o", "dialog.o", cwd=work)
    run(
        *flags,
        "-Wno-misleading-indentation",
        "-Wno-cast-function-type",
        "-Wno-unused-parameter",
        "-DMARKED_MP4",
        "-c",
        ROOT / "src/safe_mp4.c",
        "-o",
        "host.o",
        cwd=work,
    )
    core = [CODE / f"{name}.c" for name in ("slice", "codec", "queue", "export")]
    dll = "libADM_mx_marked_mp4.dll"
    run(
        *flags,
        "-shared",
        "-o",
        dll,
        "host.o",
        "dialog.o",
        *core,
        CODE / "settings.c",
        *libs,
        cwd=work,
    )
    if args.tests:
        instrumented = "libADM_mx_marked_mp4_verify.dll"
        run(
            *flags,
            "-DWM_CHECK_RECONSTRUCTION",
            "-shared",
            "-o",
            instrumented,
            "host.o",
            "dialog.o",
            *core,
            CODE / "settings.c",
            *libs,
            cwd=work,
        )
        shutil.copyfile(work / instrumented, OUT / instrumented)
        run(
            *flags,
            "-o",
            "test_watermark.exe",
            ROOT / "tests/watermark.c",
            "dialog.o",
            *core,
            *libs,
            cwd=work,
        )
        shutil.copyfile(work / "test_watermark.exe", OUT / "test_watermark.exe")
    shutil.copyfile(work / dll, OUT / dll)
    print(f"{sha256(OUT / dll)}  {dll}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--debian-toolchain",
        action="store_true",
        help="Download and unpack compilers temporarily on Debian 13 amd64",
    )
    parser.add_argument(
        "--tests", action="store_true", help="Also build the native regression executable"
    )
    parser.add_argument("--jobs", type=int, default=8, choices=range(1, 65), metavar="N")
    parser.add_argument("--distro", default="Debian", help="WSL distribution on Windows")
    args = parser.parse_args()
    if os.name == "nt":
        run(
            "wsl.exe",
            "-d",
            args.distro,
            "--exec",
            "python3",
            "build_watermark.py",
            *sys.argv[1:],
            cwd=ROOT,
        )
        return
    with tempfile.TemporaryDirectory(prefix="marked-mp4-") as temp:
        build(Path(temp), args)


if __name__ == "__main__":
    main()
