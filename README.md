# Avidemux Safe MP4

Two experimental MP4 outputs for the exact Windows x64 Avidemux 2.8.1.22260
MSVC build. Keep video and audio on **Copy** and choose the output when saving.

| Output format | Use it for | Video processing |
| --- | --- | --- |
| MP4 with source headers (POC) | Lossless H.264 cuts and joins | Copies the coded pictures and inserts source headers |
| [MP4 with watermark](docs/watermark.md) | Permanent text or a transparent PNG on every frame | Decodes every picture and selectively re-encodes the end of each one |

Version 0.2.0 adds the optional watermark output. The original SafeMP4
plugin remains the default. Both outputs retain the compressed audio.

## Lossless cuts and joins

SafeMP4 supports append, cut and part exports from mixed 4K Video Downloader
and Twitch Leecher DX H.264 downloads.

The tested files have matching visible video properties but different H.264
decoder settings. Ordinary Avidemux Copy exports can retain the wrong settings
after a source transition. This plugin inserts each source's SPS/PPS headers
at keyframes during the normal export, including non-IDR recovery points.

It keeps compressed picture slices and audio unchanged. There is no encoding,
intermediate footage, preparation pass, or repair pass.

Version 0.1.2 also corrects a 32-bit fragment-position truncation in the exact
supported MP4 reader. Large fragmented files can otherwise crash while
loading, before export starts. The plugin applies a fingerprinted one-byte
correction in memory at startup, even when another output format is selected.
It changes neither media nor the original reader DLL on disk. See
[the reader fix and its limits](docs/fragmented-mp4.md).

## Set up a portable copy

Download and extract `avidemux-safe-mp4-v0.2.0.zip` from the
[release page](https://github.com/Zi0MIX/avidemux-safe/releases/tag/v0.2.0).
This package includes both compiled plugins. The Git checkout and GitHub's
automatic source archives contain the SafeMP4 binary and the
[build instructions for MarkedMP4](docs/watermark.md#build-and-setup).

Setup requires the following software.

- Windows x64.
- The exact Avidemux 2.8.1.22260 MSVC x64 build described in
  [compatibility/binary-fingerprints.json](compatibility/binary-fingerprints.json).
- Python 3.10 or later to create the portable folder. Python is not needed
  when editing or saving in that folder.

For the lossless output, run these commands from the extracted directory
in PowerShell.

    python setup_portable.py
    .\portable\avidemux_portable.exe

For a separate copy that starts with **MP4 with watermark**, use the
release ZIP and replace the example text with your own label.

    python setup_portable.py --watermark-plugin --watermark-text "Your label" --watermark-height 32
    .\portable-watermark\avidemux_portable.exe

Under **Output Format → Configure**, choose text or a PNG, set opacity,
height and right margin, then preview the mark. The output is lossy.
Use a short selection to check placement and file growth. Read the
[input restrictions](docs/watermark.md#scope-and-safeguards) before a long
export. To add the option to an existing installation, see
[installed app setup](docs/watermark.md#install-in-an-existing-app).

The setup tool copies the installed application into a fresh, separate
directory and adds the plugin. It checks the exact dependency hashes first.
It creates clean portable settings, with automatic update checks disabled.
It does not change the installed app or copy your personal settings.

Use `--source` to specify another installation location.

    python setup_portable.py --source "E:\Apps\Avidemux 2.8 VC++ 64bits"

To make a lossless export in either app, follow these steps.

1. Load, append, and cut the footage as usual.
2. Keep Video Output and Audio Output on Copy.
3. Select MP4 with source headers (POC) as Output Format.
4. Set A/B markers and use normal Save for each part.

Loading a saved project can override the default, so check the dropdown
afterwards. Normal keyframe restrictions for Copy cuts still apply.
The core may still show its existing
codec-setting compatibility warning.
The GUI loads `defaultSettings.py` automatically; CLI scripts must load it
explicitly with `--run`.

## Build SafeMP4 from source

Install [Zig 0.15.2](https://ziglang.org/download/), the compiler used for the
tested DLL. Its archive URL and checksum are preserved in
[compatibility/build-toolchain.json](compatibility/build-toolchain.json).
Then run:

    python build.py --zig "C:\Tools\zig-x86_64-windows-0.15.2\zig.exe"
    python setup_portable.py --plugin .\build\libADM_mx_safe_mp4.dll --destination .\portable-built

No Avidemux SDK, full Avidemux rebuild, FFmpeg installation, or Python packages
are required to compile or set up the plugin. The C implementation is in
[src/safe_mp4.c](src/safe_mp4.c), with the reader correction in
[src/mp4_reader_fix.h](src/mp4_reader_fix.h).

The included DLL is the tested binary. Its checksum is in
[binaries/SHA256SUMS](binaries/SHA256SUMS). A compiler rebuild can have a
different binary hash because of PE metadata and build paths.

## Exact Avidemux dependency

The original release is available on the project's
[2.8.1 download page](https://sourceforge.net/projects/avidemux/files/avidemux/2.8.1/).
The Windows installer is named "Avidemux_2.8.1 VC++ 64bits.exe".
The setup tool's installed-file checks are the authority for compatibility.
The full application is an external dependency and is not bundled in this
repository.

Do not install this DLL into another Avidemux build. It relies on the inspected
MSVC object layouts, virtual method slots, and executable wrapper. It is a
working proof of concept rather than a supported Avidemux extension API.

## Verification and limits

The original verification found:

- All 5,047 decoded frames from seven source samples matched the sources.
- Six selected part exports matched corrected references, including their
  AAC packets and audio timestamps.
- Reopening and resaving, seeking in both directions, consecutive saves with
  changed A/B markers, and a selection beyond 72 minutes passed.
- A 40-minute, 200-section Copy benchmark measured medians of 1.232 seconds
  for ordinary MP4 and 1.220 seconds for this plugin. The difference is timing
  noise. No material slowdown was demonstrated.

Packaging checks also exercised both the included DLL and a fresh build in
isolated portable applications. All 2,163 combined decoded frames matched
the sources; three part saves, audio decoding, and reopen/resave checks passed.

The plugin added 12,000 bytes in that benchmark. It retained all compressed
picture slices and AAC packets. These measurements used short repeated
samples, not a full 40-minute recording read from disk.

YouTube upload processing remains untested. This addresses the demonstrated
local corruption. It is not a general solution for changing resolution,
codec, frame structure, or arbitrary H.264 streams.

See [docs/validation.md](docs/validation.md) and
[evidence](evidence) for the saved results. An optional repeatable smoke check
is in [tests/smoke.py](tests/smoke.py). Footage is not included.

Version 0.1.1 fixes a save failure on non-IDR recovery-point keyframes. These
valid Copy cuts were rejected at the first packet by the original plugin.
Packet failures now include a specific reason in the log and a GUI error
message. The focused regression is in [tests/recovery.py](tests/recovery.py).

## Repository contents

- src: the native plugin source.
- binaries: the tested SafeMP4 DLL and checksum, plus MarkedMP4 in the release ZIP.
- build.py and setup_portable.py: standalone build and isolated setup tools.
- build_watermark.py and src/watermark: optional selective H.264 watermark output.
- settings: clean portable defaults.
- compatibility: exact supported original binary fingerprints.
- docs: implementation notes and upstream ABI reference snapshots.
- evidence: original verification records with machine-specific paths removed.
- tests: packet, reader, watermark and export checks.

Generated applications, test outputs, and build files are ignored.

## License and attribution

The imported package is provided under GPL-2.0-or-later. See
[LICENSE.GPL-2.0](LICENSE.GPL-2.0). The repository's original
[LICENSE](LICENSE) contains GPL-3.0, an allowed later version.
The ABI reference snapshots retain the upstream Avidemux notices.
See [NOTICE.md](NOTICE.md) for source provenance. This is an independent
experiment and is not an official Avidemux release.
