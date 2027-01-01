# Media Clip (OBS Studio plugin, Windows)

A media source for video and audio files with a **start point**, an **end
point** and **fades**, so a file does not have to be cut in a video editor
before it goes into OBS.

- Start and end to the millisecond, wherever the keyframes are.
- Fade in and fade out with separate lengths, from / to black, a colour or
  transparent. The sound fades with the picture, and the fade out starts by
  itself before the end of the clip. The sound can also have its own fades.
- The sound can come from another file, such as a mix made afterwards, with no
  need to merge it into the video.
- Volume of the clip, with a button that measures the loudness of the selected
  part and normalizes it.
- The video can be fitted to the width or the height of the canvas, on a black or
  transparent background.
- The black background can cover what is below gradually when the clip goes on
  air, and uncover it after the clip: no black source needed under it.
- All inside the source properties: preview with sound, waveform and a
  timeline to drag start, end and fades.
- Hotkeys and the OBS media controls, including *Fade out and stop*.

## Install

Requirements:
- Windows 10 or 11, 64-bit.
- **OBS Studio 33.1 or newer**, as long as it ships FFmpeg 8 (`avcodec-62.dll`).
- [Microsoft Visual C++ Redistributable (x64)](https://aka.ms/vs/17/release/vc_redist.x64.exe),
  usually already present: OBS needs it too.

Close OBS, run `media-clip-<version>-windows-x64-installer.exe` from the
Releases page, then start OBS. The installer is not signed: if SmartScreen
stops it, choose *More info > Run anyway*. To uninstall, use the Windows
*Installed apps* page.

Or by hand, with the zip:

1. Close OBS.
2. Extract `media-clip-<version>-windows-x64.zip` into
   `%ProgramData%\obs-studio\plugins`. You should end up with
   `%ProgramData%\obs-studio\plugins\media-clip\bin\64bit\media-clip.dll`.
3. Start OBS and add a **Media Clip** source.

To uninstall a zip install, close OBS and delete the `media-clip` folder.

## Usage

Open the properties of the source and choose the file. Above the properties:

| Action | How |
|---|---|
| Start / end of the clip | drag the blue handles, or go to a point and press `I` / `O` |
| Fades | drag the orange dots; double click removes the fade |
| Audio fades of their own | tick **Separate audio fades**, then drag the green dots |
| Volume | the **Volume** field, or **Normalize** to have it measured |
| Zoom, scroll | mouse wheel; Shift + wheel or middle button drag |
| Play / pause | `Space` |
| One frame back / forward | `,` / `.` |
| Exact values | the fields under the timeline |

The second and third buttons play the clip from its start and its last seconds,
as they will be on air. Looking for a point never moves the clip on air. As
with every OBS source the changes are live, and *Cancel* reverts them: a new
start point is used from the next start, end and fades at once.
While playing, the timeline follows the playhead until you scroll away from it.
While paused the preview shows the picture without the fade, to choose the
points more easily.

The preview sound goes to the OBS monitoring device. If *Desktop Audio*
captures that device the stream hears it: turn **Sound** off in the editor.

**Normalize** measures the integrated loudness (EBU R128) of the part between
start and end, before the fades, and sets the volume that brings it to -16 LUFS.
Peaks are kept under -1 dB (sample peak): a clip with peaks much louder than the
rest stays quieter than that, and the editor says "(peaks)". After changing
start, end or the audio file, press it again.

Properties:
- **Picture size**: *As the video* (default), or fitted to the width or the
  height of the canvas. When fitted, the source is as big as the OBS canvas, the
  video is scaled in the middle of it with its proportions, and what sticks out
  is cut. If the source was already resized in the scene, reset its transform
  (Ctrl+R).
- **Crop** top, bottom, left, right: pixels of the video, as it is seen, to cut
  away before it is fitted: for files with black bars inside the picture. *As the
  video* takes the size that is left. A crop that would leave nothing is ignored.
  Compression can smear the edge of a bar: if a thin line of it remains, crop 1
  or 2 pixels more.
- **Background** (only when fitted): black or transparent, where the video does
  not cover the canvas and behind videos with transparency. It fades with the
  picture, unless it has a fade of its own:
- **Background fade** (only with a black background; 0 = off, default): see below.
- **Replace the audio with another file**: that file is played instead of the
  audio of the video. The two are aligned at the start of the files, not at the
  start point: export the whole track, not only the selected part. Where it is
  shorter than the video there is silence, where it is longer it is cut. If it
  cannot be opened the original audio is used, and the editor says so.
- When another file is chosen, start, end and volume are reset and the original
  audio is back; the fades are kept.
- Picture and sound start together, about 0.07 s after the command: OBS needs
  the sound in advance, or it leaves holes in it.
- Files of unknown length have no timeline: start, end (0 = end of the file),
  fades and volume are plain fields there.
- **Restart when the source becomes active** (default): the clip starts when
  its scene goes on air and stops when it leaves. When off, it keeps running.
- **Show nothing when the clip ends** (default). When off, the last picture
  stays (black, if there is a fade out to black).
- **Loop**: the fades are applied at every round.

### Background fade

For a clip that is shown over something else, such as a graphic card:

- **In**: when the source goes on air the whole frame goes from transparent to
  opaque in the given time, even if the file is still being opened. The picture
  follows its own fade in, from black. Use no OBS *show* transition.
- **Out**: at the end of the clip, or with *Fade out and stop*, picture and sound
  fade as usual, then the black fades away. Only then the clip is over: until
  then OBS sees it playing, and pause does nothing. With no fade out the last
  picture fades away with the black.
- With **Show nothing when the clip ends** off there is no way out: the black
  stays, after *Fade out and stop* too. In a loop the background never moves.
- *Stop*, or a file that cannot be opened: the black goes away at once.
- Restart, seek and loop do not repeat the way in. If the background is already
  leaving, or gone, a restart brings it back from where it is.
- When the source is hidden it is no longer drawn, so it disappears at once,
  unless the item has an OBS *hide* transition: that one fades it as it is. Off
  air everything is reset, and the next time the way in starts from zero.
- **Fade from / to**: *Transparent* is the same as *Black* here, as what is behind
  the picture is the black background. With *Colour* the whole frame, bars
  included, starts from that colour and ends with it before it fades away.
- The preview in the editor does not show it.

*Fade out and stop* (Settings > Hotkeys) fades at any moment, with the length
of the fade out (the longer one if the sound has its own, 1 s if there is
none), for picture and sound together. It also ends a loop.

In the media bar of OBS, the left arrow goes back to the start of the clip and
the right arrow is *Fade out and stop*.

## How it works

- `media-decoder`: FFmpeg reader. A seek goes to the previous keyframe, then
  decodes and drops pictures and samples up to the exact point. (The OBS media
  source shows the keyframe instead.)
- `clip-reader`: puts together the media file and the file that replaces its sound.
- `loudness`: loudness meter (ITU-R BS.1770) and the volume to normalize a clip.
- `clip-player`: real-time playback thread, independent from OBS. While idle
  it keeps the first picture decoded, so that the clip starts at once, but only
  if the clip is on screen (preview, program, projectors): the others close
  their file and use next to no memory.
- `placement`: crop and size of the picture on the canvas.
- `clip-source`: the OBS source. Pictures go through a hidden async source, so
  OBS does the colour conversion on the GPU (HDR and alpha included);
  `data/effects/fade.effect` applies the fade. Sound is faded sample by sample.
- `clip-editor`, `timeline-widget`, `timeline-math`: the editor. Its preview is
  a private clip source: same playback, same fades. OBS has no API for custom
  widgets in the properties, so the editor looks for the properties window of
  its source and takes the place of the standard preview. If a future OBS
  changes that window, an **Edit clip...** button opens it separately.

## Known limitations

- OBS can lose count of the active sources when an item with a show or hide
  transition changes while its scene is changing (any source, OBS 33.1). The
  clip looks at the real output, so it stops and starts as it should, but the
  audio mixer may keep listing it, silent.
- A clip that goes on air without having been in the studio mode preview opens
  its file first: usually less than 0.2 s, up to about 0.6 s if the start point
  is far from a keyframe. Nothing of the clip is skipped.
- When a loop restarts, a start point far from a keyframe takes a moment to
  decode: the last picture is held for that time.
- *Picture size* uses the main OBS canvas, also in scenes of additional canvases.
- One clip per source, no playback speed, local files only.
- Cover art of audio files is not shown.

## Build

Requirements:

- Visual Studio 2026 (v18) with the C++ desktop workload, and CMake 4.2 or newer.
- OBS Studio 33.1.0 installed in `C:\Program Files\obs-studio`.
- The [OBS Studio 33.1.0 source code](https://github.com/obsproject/obs-studio/archive/refs/tags/33.1.0.zip)
  (only the headers are used).
- Qt 6 and FFmpeg from obs-deps:
  [windows-deps-qt6-2025-07-11-x64.zip](https://github.com/obsproject/obs-deps/releases/download/2025-07-11/windows-deps-qt6-2025-07-11-x64.zip),
  [windows-deps-2026-10-23-x64.zip](https://github.com/obsproject/obs-deps/releases/download/2026-10-23/windows-deps-2026-10-23-x64.zip).

```
<parent folder>
|-- obs-media-clip          this repository (any name)
|-- obs-src
|   `-- obs-studio-33.1.0   contains libobs, frontend, ...
|-- obs-deps-qt6            contains bin, include, lib, ...
`-- obs-deps                contains include, lib, ...
```

Other locations: `-DOBS_BIN_DIR=...`, `-DOBS_SRC_DIR=...`, `-DQT_DEPS_DIR=...`,
`-DFFMPEG_DEPS_DIR=...`.

```
cmake -S . -B build -G "Visual Studio 18 2026" -A x64
cmake --build build --config RelWithDebInfo
cmake --build build --config RelWithDebInfo --target deploy
```

`deploy` copies the plugin to `%ProgramData%\obs-studio\plugins\media-clip`
(no admin needed). Restart OBS after deploying.

```
ctest -C RelWithDebInfo --test-dir build
cmake --build build --config RelWithDebInfo --target package_zip
cmake --build build --config RelWithDebInfo --target package_installer
```

`package_installer` also builds the zip, and needs
[Inno Setup 6](https://jrsoftware.org/isinfo.php).

The unit tests cover the fades, the timeline, the loudness meter, the crop, and the decoder and player on a
generated file (exact picture and sample after a seek, timing, loop, pause).
With `-DMC_BUILD_SMOKE=ON` there is also `smoke_obs`, which runs the plugin in
the real libobs and checks pixels and sound (background fade and slow files included), and `ui_obs`, which uses the editor
and switches scenes in a portable copy of OBS: see `CMakeLists.txt`.

GitHub Actions runs the same build and unit tests on every push. Pushing a tag
`v<version>` also creates a draft release with the zip.

## License

Copyright (c) 2026 Gabriele C.

The source code is released under the [MIT License](LICENSE).

The plugin links against libobs and obs-frontend-api (GPL, version 2 or later)
and FFmpeg as shipped with OBS. The **compiled plugin** (the DLL and the zip
package) is a combined work and is distributed under the terms of the GPL: see
[COPYING.GPL-2.0](COPYING.GPL-2.0). If you redistribute the binary, you must
also make the corresponding source code available.
