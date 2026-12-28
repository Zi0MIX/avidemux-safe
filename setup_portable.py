"""Create a fresh portable copy from the exact supported Avidemux installation."""

import argparse
import os
import shutil
from pathlib import Path

from common import ROOT, check_avidemux, default_avidemux, sha256

BUNDLED_SAFE = ROOT / "binaries/libADM_mx_safe_mp4.dll"
BUNDLED_MARKED = ROOT / "binaries/libADM_mx_marked_mp4.dll"


def verify_bundled(plugin, bundled):
    """Release ZIPs have a second checksum for the optional watermark muxer."""
    if plugin.resolve() != bundled.resolve():
        return
    entries = (ROOT / "binaries/SHA256SUMS").read_text(encoding="ascii").splitlines()
    expected = [
        digest for digest, name in (line.split() for line in entries) if name == bundled.name
    ]
    if expected != [sha256(plugin)]:
        raise RuntimeError(f"The bundled {bundled.name} failed its checksum.")


def watermark_defaults(settings, text, opacity, right_margin, height):
    """Only change the new, explicitly marked portable profile."""
    startup = settings / "defaultSettings.py"
    original = startup.read_text(encoding="utf-8")
    if original.count('adm.setContainer("SafeMP4"') != 1:
        raise RuntimeError("Unexpected portable startup script")
    startup.write_text(
        original.replace('adm.setContainer("SafeMP4"', 'adm.setContainer("MarkedMP4"'),
        encoding="utf-8",
        newline="\n",
    )
    (settings / "watermark.ini").write_text(
        f"[Watermark]\nMode=Text\nText={text}\nPNG=\nHeight={height}\n"
        f"Opacity={opacity}\nRightMargin={right_margin}\n",
        encoding="utf-16",
        newline="\r\n",
    )


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source", type=Path, default=default_avidemux())
    parser.add_argument(
        "--destination", type=Path, help="Fresh folder (default: portable or portable-watermark)"
    )
    parser.add_argument(
        "--plugin",
        type=Path,
        default=BUNDLED_SAFE,
        help="Use build/libADM_mx_safe_mp4.dll to test a fresh build",
    )
    parser.add_argument(
        "--watermark-plugin",
        type=Path,
        nargs="?",
        const=BUNDLED_MARKED,
        metavar="DLL",
        help="Select MarkedMP4 in the new copy. Omit DLL to use the release ZIP's plugin.",
    )
    parser.add_argument(
        "--watermark-text", help="Initial label (otherwise choose text or PNG in Configure)"
    )
    parser.add_argument(
        "--watermark-height",
        type=int,
        choices=(16, 24, 32, 48, 64),
        help="Initial watermark height in pixels (default 16)",
    )
    parser.add_argument(
        "--watermark-opacity", type=int, metavar="PERCENT", help="1 to 100 (default 10)"
    )
    parser.add_argument(
        "--watermark-right-margin", type=int, metavar="PX", help="0 to 2048 (default 0)"
    )
    args = parser.parse_args()
    if os.name != "nt":
        parser.error("This POC requires Windows x64.")
    source = check_avidemux(args.source)
    marked = args.watermark_plugin
    if marked is None and any(
        x is not None
        for x in (
            args.watermark_text,
            args.watermark_height,
            args.watermark_opacity,
            args.watermark_right_margin,
        )
    ):
        parser.error("Watermark options require --watermark-plugin.")
    if marked is not None and not marked.is_file():
        if marked == BUNDLED_MARKED:
            parser.error("Use the release ZIP or pass --watermark-plugin with a built DLL path.")
        parser.error(f"Watermark plugin does not exist: {marked}")
    text = (args.watermark_text or "").strip()
    if args.watermark_text is not None and (
        not text or not text.isprintable() or len(text.encode("utf-16-le")) > 256
    ):
        parser.error("Use a nonempty single line of up to 128 characters.")
    opacity = args.watermark_opacity if args.watermark_opacity is not None else 10
    right = args.watermark_right_margin if args.watermark_right_margin is not None else 0
    if not 1 <= opacity <= 100 or not 0 <= right <= 2048:
        parser.error("Use 1 to 100 percent opacity and a 0 to 2048 pixel margin.")
    folder = "portable-watermark" if marked else "portable"
    destination = (args.destination or ROOT / folder).resolve()
    if destination == source or source in destination.parents or destination in source.parents:
        parser.error("Source and destination must be separate directory trees.")
    if destination.exists():
        parser.error("Destination already exists. Choose a new empty destination.")
    plugin = args.plugin.resolve()
    if not plugin.is_file():
        parser.error(f"Plugin does not exist: {plugin}")
    verify_bundled(plugin, BUNDLED_SAFE)
    if marked:
        verify_bundled(marked, BUNDLED_MARKED)
    # Never import the user's preferences, project history, or recovery scripts.
    ignored = shutil.ignore_patterns(
        "Uninstall*",
        "InstallationLog.txt",
        "components.xml",
        "network.xml",
        "settings",
        "avidemux_portable.exe",
        "avidemux_cli_portable.exe",
        "safe-plan.json",
        "libADM_mx_marked_mp4.dll",
    )
    shutil.copytree(source, destination, ignore=ignored)
    shutil.copy2(plugin, destination / "plugins/muxers/libADM_mx_safe_mp4.dll")
    settings = destination / "settings"
    settings.mkdir()
    for file in ("config3", "defaultSettings.py"):
        shutil.copy2(ROOT / "settings" / file, settings / file)
    if marked:
        shutil.copy2(marked, destination / "plugins/muxers/libADM_mx_marked_mp4.dll")
        watermark_defaults(settings, text, opacity, right, args.watermark_height or 16)
    for name in ("avidemux", "avidemux_cli"):
        shutil.copy2(destination / (name + ".exe"), destination / (name + "_portable.exe"))
    print("Portable copy created:", destination / "avidemux_portable.exe")
    if marked:
        print("Use Copy for video/audio and MP4 with watermark for output.")
        print(
            "Use Output Format > Configure to choose text or PNG, opacity, height and right margin."
        )
    else:
        print("Use Copy for video/audio and MP4 with source headers (POC) for output.")


if __name__ == "__main__":
    main()
