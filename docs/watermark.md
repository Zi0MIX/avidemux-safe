# Selective watermark export

**MP4 with watermark** burns static text or a PNG into every H.264 picture. A
normal player sees the mark without a subtitle track, special renderer, or
separate image. The output is a standalone MP4.

The [normal Avidemux filter chain](https://www.avidemux.org/admWiki/doku.php?id=using%3Avideo_filters)
requires a video encoder. This experimental output receives compressed packets
from the Copy stream instead. It still reads and decodes every picture. It
encodes only the end of each picture, including any extra rows needed to
prevent the mark from moving with the scene. The rest of the picture reuses
the source coding. This operation is lossy.

## Set up a separate portable app

Extract the [release ZIP](https://github.com/Zi0MIX/avidemux-safe/releases/tag/v0.2.0)
and run the following command in its directory with Python 3.10 or later.
It checks the installed application and both plugin checksums, then makes
a new folder. Omit the text option to choose a PNG in **Configure**.

    python setup_portable.py --watermark-plugin --watermark-text "Your label" --watermark-height 32

## Install in an existing app

Close Avidemux. From the extracted release folder, verify that the application
matches the supported build. For an installation in the default location, run

    python -c "from common import check_avidemux, default_avidemux; print(check_avidemux(default_avidemux()))"

Stop if this check fails. For a different location, pass its path to
`check_avidemux`. Verify the DLL hashes against `binaries/SHA256SUMS`.
Copy the following files from `binaries` into the application's
`plugins/muxers` directory. Windows may require administrator approval.

- `libADM_mx_safe_mp4.dll` provides the reader correction. If the matching
  v0.1.2 DLL is already installed, leave it in place.
- `libADM_mx_marked_mp4.dll` adds **MP4 with watermark**.

Keep the original Avidemux muxer and reader DLLs intact. Adding the new
output leaves your startup format unchanged. To remove the watermark option,
close Avidemux and remove only `libADM_mx_marked_mp4.dll`.

## Save a watermarked MP4

1. Open Avidemux as usual or run `portable-watermark\avidemux_portable.exe`.
2. Load, append and cut as usual. Keep **Video Output** and **Audio Output** on
   **Copy**. Start each selection at a clean keyframe.
3. Set **Output Format** to **MP4 with watermark**. A saved project
   can override the default. Choose **Configure** under Output Format to
   preview or change the text or PNG, opacity, height and right margin.
4. Save to a new MP4. The mark appears in the saved file. The editor displays
   the source. Try a short cut before exporting a long recording.

Text uses bold Segoe UI. An optional dark outline helps on bright backgrounds.
The default opacity is 10%. The **Height** control sets the canvas size. The
lettering fits inside it with room for antialiasing and the outline.

Choose **24 px** for a step up from the original **16 px**, or **32 px**
for larger lettering. **48 px** and **64 px** are also available. Setup
uses 16 px unless you pass `--watermark-height`. Changing the height does
not change the opacity or right margin. For a different size on an existing
video, export again from the original source to avoid a second stamp.

The right margin counts pixels from the visible edge and rounds up to an even
value for 4:2:0 video. A 16 px mark usually gives the smallest output. On
720p video both 24 and 32 px require at least two full-width rows of 16 × 16
blocks. File growth depends on the source, motion, and placement. Check a
short selection with bright and dark scenes and any on-screen controls.
Very faint marks can disappear in compression.

The dialog saves `watermark.ini` in Avidemux's active settings directory.
The installed app normally uses `%APPDATA%\avidemux`. Portable copies use
their own `settings` folder. A PNG keeps its alpha, multiplied by the
chosen opacity. Keep the image accessible at the
chosen path. Settings apply to subsequent marked exports, including loaded
projects and scripts. They are separate from the MP4 container parameters.
There is no placeholder mark. Missing text, missing images, invisible images
and unsupported settings stop the save.

Use **MP4 with source headers (POC)** for a lossless export or to copy an
already marked file. Applying the watermark a second time is unsupported.

## Measured results

The long recording tests used production builds from before v0.2.0 added
support for installed Avidemux profiles. The final DLL produced the same
MP4 as the earlier 32 px build on a separate 300-picture test. The installed
and portable GUI and CLI outputs also matched on that test. See the
[release build checks](../evidence/watermark-v0.2.0.json) for the DLL
hashes and test conditions.

### Choosing a text size

These are three exports of the same 20-second 720p selection, with the
same outlined text at 10% opacity and a 160 px right margin. The unmarked
SafeMP4 file was 4.60 MB. Sizes use decimal units.

| Height setting | Canvas width | Letter height on black | Blocks re-encoded | File size |
| ---: | ---: | ---: | ---: | ---: |
| 16 px | 82 px | 10 px | 1.89% | 5.01 MB |
| 24 px | 126 px | 16 px | 4.69% | 5.41 MB |
| 32 px | 172 px | 22 px | 5.48% | 5.59 MB |

Letter height measures the vertical span of the bright strokes on a separate
black calibration clip. It varies with the text and font. A taller mark
extends up and to the left. Check for overlap with menus and captions.
Increase **Right margin** to move the entire mark farther left.

At each size, the release and verification builds produced identical files.
Software and NVIDIA hardware decoding agreed on all 1,201 stored pictures,
and all 860 AAC packets matched the unmarked export. At 32 px, 98.56% of
decoded luma samples outside the replacement area matched Copy exactly on
this selection. The mean absolute change there was 0.017 on a 0–255 scale.

### Full recording at 32 px

For one **11 h 58 min 40 s** recording, the 32 px file was **16.16 GB**,
up 16.81% from the 16 px file and 33.94% from the unmarked SafeMP4 export.
Both sizes used the original recording as input. At 32 px the encoder
replaced 546,224,800 of 9,313,941,600 blocks (5.86%). It reused the source
coding for the remaining 94.14%.

All 2,587,206 video packets retained their timing and keyframe flags.
All 1,857,028 AAC packets retained their timing and compressed payloads.
FFmpeg software decoding and NVIDIA hardware decoding produced identical
checksums on 1,560 pictures at 13 seek positions across the recording.

An independent decode matched the encoder's reconstruction checksum over
the replacement area in every picture. Relative to the original recording,
the difference in contrast between the strokes and their outline increased
in all 2,587,206 pictures. The minimum gain was 18.83 luma levels and the
median was 20.17 on an 8-bit scale. See the [size comparisons and verification
results](../evidence/watermark-sizes.json).

The production build took 24 min 5 s and the verification build took 20 min 2 s.
The resulting MP4s had identical SHA-256 digests. Both runs overlapped with
other exports and checks, so these timings do not isolate the cost of
increasing the height. Reopening the larger file in Avidemux and saving the
last 25 seconds with SafeMP4 preserved the picture slices of all 1,502 video
packets.

When comparing the two marked exports, 110 video packets had identical
compressed bytes. All 110 used prediction from earlier pictures. Decoding
each file with its own references showed the larger lettering in all 110
cases, including in the 90 px strip to the left of the original canvas.
Comparing compressed packet bytes alone cannot establish the size of the
visible mark.

### Original 16 px profile

The original plugin exported the same **11 h 58 min 40 s** recording in
**11 min 24 s** on a Ryzen 7 5800X3D. This was wall time for the Windows
CLI process, including opening the source and finalizing the MP4. The
recording was 1280 × 720 at about 60 fps. The text measured 82 × 16 px at
10% opacity with a dark outline and a 160 px right margin.

- The encoder replaced 195,657,008 of 9,313,941,600 16 × 16 blocks (2.10%).
  It decoded every picture and reused the source coding for 97.90% of blocks.
- The marked file was 13.83 GB, up 14.67% from the same 12.06 GB SafeMP4
  selection. These sizes use decimal GB.
- All 2,587,206 video packets had matching timing and keyframe flags. An
  independent decode matched the encoder's reconstruction checksum over the
  replacement area in every picture. All 1,857,028 AAC packets retained
  their timing and compressed payloads. The release MP4 and the verification
  build's MP4 had identical SHA-256 digests.
- A separate check compared the decoded text area against the unmarked
  export in every picture. The change in contrast between the letter strokes
  and their dark outline was positive in all 2,587,206 pictures. The minimum
  was 14.49 luma levels and the median was 18.17 on an 8-bit scale. These
  verification passes are separate from the timed export.
- FFmpeg software decoding and NVIDIA hardware decoding produced matching
  frame checksums on 1,560 pictures at 13 seek positions. Reopening the
  result and saving its last 25 seconds with SafeMP4 preserved the coded
  picture slices of all 1,502 packets in that selection.
- In 12 short local extracts (12,636 pictures in total), file growth varied
  from 7.28% to 32.27%. The packaged release and the verification build
  produced identical files for each of the 12 selections. The outlined text
  increased contrast at its expected location in every picture.
- Across those short clips, 98.16% of decoded luma samples **outside** the
  replacement rectangles were identical to Copy. The mean absolute change
  there was 0.022 on a 0–255 scale. Individual changes reached 65 levels.
  Motion prediction and deblocking can carry differences beyond the mark.
- Four consecutive saves of a six-source timeline covered the full sequence
  and three different selections. Each matched the corresponding SafeMP4
  timing and compressed audio. A separate variable-frame-rate test preserved
  two AAC tracks at 44.1 kHz and 48 kHz.

These are measurements on specific sources. Allow extra space for motion,
padding and larger marks. Online upload or platform recompression was not
tested. See the [anonymized measurements](../evidence/watermark.json).

## Scope and safeguards

- The host is the exact Windows x64 Avidemux 2.8.1.22260 MSVC build in
  [the fingerprint manifest](../compatibility/binary-fingerprints.json).
  The optional DLL sits beside the existing SafeMP4 DLL, which provides the
  [fragmented MP4 reader correction](fragmented-mp4.md).
- Input must be progressive 8-bit 4:2:0 H.264 with AVC configuration, four-byte
  NAL lengths, one CABAC slice per picture, standard quantization tables and
  deblocking controls. Right and bottom padding below 16 pixels are supported.
  Maximum host dimensions are 4096 by 2304. Keep source dimensions compatible.
  CAVLC, interlaced, multi-slice, 10-bit and HEVC input require a different
  workflow.
- Start at an IDR or a decodable intra picture with a zero-delay recovery
  point. Some open-GOP cuts refer to pictures from before the cut. The private
  decoder tolerates a request to discard a missing pre-cut short-term reference
  at recovery. Other decoding errors can still stop a save. Prefer an IDR if a
  player warns at a cut.
- SafeMP4's source parameter sets and the host's PTS, DTS, flags, audio handling
  and edit list are preserved. Native Copy cut rounding, append compatibility
  and timestamp restrictions still apply. The watermark mode does not repair
  pre-existing sync or timestamp problems. A player can skip leading or
  trailing pictures hidden by the MP4 edit list.
- The plugin stages beside the destination, so allow room for the whole new
  file. It publishes only after all packets delivered by Avidemux have been
  marked, native save and close succeed, and the video entry is tagged
  `avc3`. Cancellation and codec failures discard the unfinished file. If
  the final rename fails, the plugin reports the path of the finished
  `MarkedMP4-*.partial.mp4` so it can be recovered. An abrupt process exit
  can also leave an incomplete temporary file.
- Use the GUI or UTF-8 project scripts for Unicode filenames. On the tested
  Windows CLI, passing some characters directly to `--save` turned them into
  question marks before the plugin received the filename.

## Build and setup

Building uses Python 3.10 or later and Linux with a Windows x64 MinGW-w64
cross compiler, host C compiler, make, NASM, tar, xz, gzip and curl. Windows
invokes the same build through WSL. With a normal user in Debian 13 amd64
and the standard Debian package sources available, run from PowerShell in
the repository root.

    python build_watermark.py --debian-toolchain
    python setup_portable.py --watermark-plugin .\build\libADM_mx_marked_mp4.dll --watermark-text "Your label" --watermark-height 32 --watermark-opacity 10 --watermark-right-margin 160
    .\portable-watermark\avidemux_portable.exe

The optional toolchain mode fetches packages into a temporary build tree
and extracts them there. It installs no system packages. Omit
`--debian-toolchain` with an existing cross compiler. The default WSL
distribution is Debian. Use `--distro NAME` for another distribution and
`--jobs N` to change compile parallelism.

The build checks both upstream archive digests before extraction and verifies
the source files before applying the instrumentation. The archives are cached
under `build/marked/sources`. See [the build script](../build_watermark.py)
and [provenance](../NOTICE.md). No WSL, Python, FFmpeg executable or external
encoder DLL is required at export time.

Setup uses a fresh folder and leaves the original installation and normal
portable copy alone. Omit `--watermark-text` to select the mark later in
Configure. Use `--destination` for a different unused folder. Without
`--watermark-plugin`, setup retains the original SafeMP4 default.

For CLI scripts select `MarkedMP4` explicitly or load the portable
`settings/defaultSettings.py` before the edit script. Check the actual output
and the `[MarkedMP4]` packet counts. The host can return exit code zero even
when a script's save fails.

## How the selective encoder works

1. The shared [Avidemux adapter](../src/safe_mp4.c) inserts the current
   source's SPS and PPS on keyframes. This retains the existing append fix.
2. The [queue](../src/watermark/queue.c) splits independent work only at IDR
   pictures with headers. It keeps long groups and open-GOP recovery pictures
   in the same decoder, even across bounded batches. Only the muxing thread
   calls Avidemux. It returns packets in the original order. Workers retain
   compressed batches and decoder references, never a full recording.
3. The [instrumented decoder](../src/watermark/patch_decoder.py) records
   the slice header positions and arithmetic state before the relevant
   CABAC termination decision. Its pictures remain clean for source decoding.
   At 1280 by 720, an 82-pixel-wide label with a 160-pixel margin initially
   needs the last 16 of 3,600 macroblocks.
4. The [motion check](../src/watermark/motion.h) examines both reference
   lists, fractional sample support and co-located direct predictions.
   A copied prediction that samples an earlier stamp can leave trails of
   letters. The cut moves to the start of the first affected row in that
   case. If no safe prefix remains the save stops. Quantization, motion
   prediction and changed deblocking boundaries can still produce small
   differences beyond the visible text. The untouched portion is not
   guaranteed to be pixel-identical.
5. The [codec](../src/watermark/codec.c) alpha-blends the mark into the clean
   decoded rectangle. A separate [constrained x264 encoder](../src/watermark/patch_encoder.py)
   codes that rectangle. It can reuse co-located samples only from the known
   reconstructed area of a short-term reference. Other blocks use intra
   coding. It never searches outside the available reference rectangle.
6. The [slice writer](../src/watermark/slice.c) terminates the retained
   CABAC prefix, removes any promise that all slices have one type, and
   emits the replacement slice with the original picture identity, picture
   order and reference marking. See [ITU-T H.264](https://www.itu.int/rec/T-REC-H.264/en),
   sections 7.3.3, 7.4.3, 8.2 and 9.3. The host writes the audio and MP4 index.

## Reproduce the checks

Use a Windows Python environment with PyAV and NumPy, plus FFmpeg with
libx264 on PATH. The verification build writes a per-packet reconstruction
checksum to standard error. Use the plain DLL for everyday exports.

    python build_watermark.py --debian-toolchain --tests
    python -m pip install av numpy
    python tests\watermark.py --work-dir .\test-output\watermark-tests

The test directory must be new. The suite exercises the native dialog,
text and PNG alpha, all five heights, profile persistence, locked destinations,
real GUI and CLI exports, hidden recovery pictures, mixed sources, padding,
variable frame timing, two audio tracks, a group longer than one batch,
unsupported appends and rejected inputs.
It measures the decoded letters on black to check that each height setting
increases the visible text size and keeps the configured right margin.
It also scrolls a scene in four directions and checks that changing the
text opacity does not cause a visible copy of the mark elsewhere.

To compare two exports of the same selection, use the normal SafeMP4 file
first. Add `--patch-log PATH` if the marked file came from the verification
DLL and its standard error was saved separately as raw bytes.

    python tests\verify_watermark.py copy.mp4 marked.mp4
    python tests\verify_watermark.py copy.mp4 marked.mp4 --patch-log marked.patch --drift
    ffmpeg -v error -xerror -ignore_editlist 1 -i marked.mp4 -f null -

The packet check compares all track configurations, packet counts, timing,
keyframe flags, non-picture NAL units and compressed audio bytes. It requires
two picture slices per marked packet. The optional reconstruction check
compares per-picture Adler-32 checksums over visible Y and UV samples in the
replacement rectangle, including pictures normally suppressed at recovery.
Add `--drift` to decode the reference as well and measure sample changes in
the retained part of each picture. Divide each plane's `absolute_change_sum`
by its `samples` count to obtain mean absolute error.

For the default 10% outlined white text, save one solid black clip and one
solid white clip with the same mark and settings. Use limited-range inputs.
Read the visible logo dimensions and right margin from the `[MarkedMP4] logo`
line in the export log. For an 82 × 16 px mark with a 160 px margin, run

    python tests\text_signal.py copy.mp4 marked.mp4 marked-black.mp4 marked-white.mp4 --width 82 --height 16 --right 160

This diagnostic finds the bright strokes on black and the dark outline on
white. For each picture it measures the average change from Copy at the
strokes minus the average change at the outline, in 8-bit luma levels. The
test suite also runs the check against an unmarked copy as a negative control.
A positive score detects a contrast change. Actual legibility depends on the
scene, viewing size and subsequent compression.
