# fafan

Basically a video version of [PureRef](https://www.pureref.com/) but crappier
and more of a vibe coded AI slop

A small, fast reference board for **images and videos** — a PureRef-style
infinite canvas built in C with SDL3 and FFmpeg.

Drop media anywhere in the window, arrange it freely, and **link multiple videos
to the same media time** for side-by-side comparison.

![fafan showing three time-synced videos and two images](docs/screenshot.png)

## Features

- **Drag & drop** files or whole folders from your file manager. Images and
  videos are placed where you drop them.
- **Infinite canvas** with smooth zoom at the cursor, panning, box selection,
  free item placement, stacking order, and item resizing.
- **Videos play with audio** and share one clock, so linked clips do not drift
  apart.
- **Time sync**: select two or more videos, press `S`, and they jump to the
  anchor video's current time. From then on, play, pause, seek, scrub, and
  frame-step commands apply to the whole group. Synced items get a coloured
  border and badge.
- **Images** (PNG/JPEG/WebP/BMP/TIFF/AVIF/EXR, transparent PNGs included) and
  **animated GIF/APNG** clips. Linear EXR renders are converted to sRGB for
  display.
- **EXR sequences**: drop all frames (`shot.0001.exr`, `shot.0002.exr`, ...) or
  their folder and they load as one video. Numbered frames are detected
  automatically; the default playback rate is 24 fps and can be changed with
  `FAFAN_SEQUENCE_FPS`.
- **Overlay videos**: drag one video over another and release on `DO OVERLAY` to
  stack and time-sync them. A collapsible panel controls each video's opacity
  (softmaxed to 100% total) and mute state.
- **Frame stepping** with `,` / `.` or `Alt+Left` / `Alt+Right`.
- **Loop and mute** per clip, clickable in the hover HUD.
- **Persistent audio badge**: every clip with an audio track gets a speaker
  badge at the top-right (click to mute). It stays visible when the hover HUD
  is hidden, and shows a crossed speaker instead of disappearing when there is
  no output device.
- **Boards**: the board is saved as a `.fafan` board in the app data
  folder. A dropdown in the top bar switches between boards, sorted by their
  last-saved time. Boards reference media by path (no embedded copies);
  layout, zoom/pan, scale, z-order, loop/mute, sync groups, current time and
  anchor are restored. Changes autosave, and the most recently used board
  opens when the app starts without files.
- **Animation-review scrub bar**: per-frame tick marks, current/total frame
  counter, and scrubbing that snaps to frame boundaries.
- **New-version hint**: on startup fafan checks the latest GitHub release in the
  background. If a newer tag than the running build exists, a dialog appears
  with a `Download` button, and a small update button stays in the bottom-right
  corner. The check fails silently when offline; disable it with
  `FAFAN_NO_UPDATE_CHECK=1`.
- **Fast scrubbing**: decoded frames are cached per clip, drag-scrubbing shows
  preview frames, and releasing (or resting on a frame) lands on the exact
  frame. Scrubbing pauses the group so the review stays frame-accurate.
- Per-video scrub bar with live time and frame preview.
- BMP snapshots of the whole board with `F12`.
- Native **Wayland** window and drag & drop via SDL3; also runs on X11.
- Native **Windows** build (MSYS2/MinGW or MSVC + vcpkg).
- No external UI toolkit, no SDL_image, no SDL_ttf. Just SDL3 + FFmpeg.

## Download

Tagged releases (`vM.m.p`) are published on the
[Releases page](https://github.com/OrangIPA/fafan-proto/releases):

- `fafan-<version>-linux-x86_64.AppImage` – self-contained Linux build.
  Download, `chmod +x` it, then run it. Built on Ubuntu 24.04, so it needs
  glibc 2.39 or newer (Ubuntu 24.04+, Debian 13+, Fedora 40+, current Arch).
- `fafan-<version>-windows-x64.zip` – portable Windows build. Unzip it anywhere
  and run `fafan.exe`; the SDL3 and FFmpeg DLLs are included.

CI also builds packages on every push; untagged builds are available from the
**Actions** tab (latest `build` run → Artifacts).

## Build

Requirements:

- C11 compiler (GCC, Clang, or MSVC)
- CMake ≥ 3.21, Ninja (or any CMake generator), pkg-config (Linux/Unix)
- SDL3 ≥ 3.2 (development files)
- FFmpeg ≥ 6 (tested with 8.1) development libraries: `libavformat`,
  `libavcodec`, `libavutil`, `libswscale`, `libswresample`

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
./build/fafan
```

### Linux

Fedora (RPM Fusion is recommended for full codec support):

```sh
sudo dnf install SDL3-devel ffmpeg-devel gcc cmake ninja-build pkgconf-pkg-config
```

Ubuntu 25.04+ / Debian testing:

```sh
sudo apt install libsdl3-dev libavformat-dev libavcodec-dev libavutil-dev \
                 libswscale-dev libswresample-dev build-essential cmake ninja-build pkg-config
```

Arch:

```sh
sudo pacman -S sdl3 ffmpeg base-devel cmake ninja pkgconf
```

The app uses SDL3's default video driver, which is Wayland on Wayland sessions.
You can force it with `SDL_VIDEODRIVER=wayland ./build/fafan` or fall back to
XWayland with `SDL_VIDEODRIVER=x11 ./build/fafan`.

**Wayland drag & drop** is handled natively by SDL3 through the compositor's
XDG drag-and-drop protocol, so files can be dragged from Nautilus, Dolphin,
Thunar, etc. If a particular file manager does not start a drag, try another one
or open the files with `O`.

### Windows

**MSYS2 UCRT64 (recommended):**

```sh
pacman -S mingw-w64-ucrt-x86_64-{gcc,cmake,ninja,sdl3,ffmpeg}
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DFFMPEG_ROOT=/ucrt64
cmake --build build
./build/fafan.exe
```

Run it from the UCRT64 shell so the SDL3/FFmpeg DLLs on `PATH` are found. For a
standalone folder, copy every DLL reported by `ntldd -R build/fafan.exe` (install
`mingw-w64-ucrt-x86_64-ntldd`) next to the exe.

Build with `-DFAFAN_CONSOLE=ON` to keep a console attached for logs and test
output. By default the Windows build is a GUI-subsystem app.

**MSVC + vcpkg:**

```bat
vcpkg install sdl3:x64-windows ffmpeg:x64-windows
cmake -S . -B build -A x64 ^
  -DCMAKE_TOOLCHAIN_FILE=%VCPKG_ROOT%/scripts/buildsystems/vcpkg.cmake ^
  -DFFMPEG_ROOT=%VCPKG_ROOT%/installed/x64-windows ^
  -DFAFAN_BUNDLE_WINDOWS_DLLS=ON
cmake --build build --config Release
```

With `FAFAN_BUNDLE_WINDOWS_DLLS=ON`, the whole `bin/` folder of your FFmpeg
prefix (which also contains SDL3's DLL when using vcpkg) is copied next to
`fafan.exe`. Otherwise deploy the required DLLs manually (SDL3, avformat,
avcodec, avutil, swscale, swresample and their codec dependencies).

## Controls

| Input | Action |
| --- | --- |
| Left-drag an item | Move the whole selection |
| Left-drag empty canvas | Box selection |
| `Shift` + left-drag empty | Box selection (adds to selection) |
| Right-drag a video | Scrub by drag distance: the same mouse movement steps the same number of frames on every clip; release lands on the exact frame |
| Left-drag a video over another | Overlay it and sync its time (release on `DO OVERLAY`) |
| Right-click while holding over a video | Cancel the overlay |
| Drag an overlay opacity slider | Change each video's opacity; sliders are softmaxed to total 100% |
| Click `M` in an overlay row | Mute or unmute that video |
| Click `<` / `>` in an overlay panel | Collapse or expand the panel |
| Middle drag, right-drag outside a video | Pan the board |
| Scroll | Zoom around the cursor |
| `Ctrl` + scroll over an item | Resize that item |
| Double-click a video | Play / pause its sync group |
| Left-drag a video's scrub bar | Absolute progress scrub: previews while moving, exact frame on release |
| Click a clip's speaker badge | Toggle mute, even when the hover HUD is hidden |
| `T` | Play a short test tone through the current output device |
| `Space` | Play / pause selected videos (all if nothing is selected) |
| `Left` / `Right` | Seek 5 seconds (with `Shift`: 1 second) |
| `Alt` + `Left` / `Right`, `,` / `.` | Step one frame |
| `Home` / `End` | Jump to start / end |
| `S` | Sync selected videos to the anchor's time |
| `Shift` + `S` | Sync selected videos to 0:00 |
| `U` | Unlink selected videos from their sync group |
| `Shift` + `U` | Unoverlay selected videos |
| `L` | Toggle loop |
| `M` | Toggle mute |
| `Delete` / `Backspace` | Remove selected items |
| `F` | Fit selection (or everything) in view |
| `0` | Zoom to 100% |
| `[` / `]` | Send selection to back / bring to front |
| `Ctrl` + `A` | Select all |
| `Ctrl`/`Cmd` + `S` | Save current board immediately |
| `Ctrl`/`Cmd` + `Shift` + `S` | Save a copy as a new board |
| `Ctrl`/`Cmd` + `N` | New empty board |
| `O` | Open media files |
| `F11` | Fullscreen |
| `F12` | Save a BMP snapshot of the board |
| `H` / `F1` | Toggle this help screen |
| `Esc` | Clear selection, cancel a drag, close the help screen |

## Time sync

The **anchor** is the last video you clicked. Select two or more videos and press
`S`:

- Every selected video jumps to the anchor's current media time.
- The selected videos get a group id, a coloured border, and a `SYNC` badge.
- The group's play/pause state follows the anchor at the moment of syncing.
- Subsequent play/pause, seek, scrub, and frame-step commands from any member
  apply to the whole group. Clocks advance from one shared timestamp, so they do
  not drift apart.
- Only one clip's audio stays unmuted after syncing: the anchor if it has
  audio, otherwise the first audio-capable member. Press `M` to unmute other
  clips.
- `Shift+S` aligns the group at 0:00 instead of the anchor's time.
- `U` unlinks selected videos; they keep their current position and time.

Videos with different frame rates are aligned by media time and display the
nearest available frame. Different durations are clamped individually: when a
short clip reaches its end it holds its last frame while the rest of the group
keeps playing. A looping clip loops on its own and does not rewind the whole
group, so a short looping animatic cannot cut off a longer soundtrack.

## Overlays

Drag one video over another. The prompt immediately says `DO OVERLAY`; release
the left button to stack the videos. Right-click or drag away from the target to
cancel. Overlaying snaps the videos to the same rectangle and syncs their media
time and play state, like pressing `S`. Adding another video to the group
re-syncs the whole group to the new top video.

A panel appears near an overlay stack with one row per video. The values are
softmaxed so the opacities always sum to 100%; dragging one slider redistributes
the others. Each row has an `M` mute button, and the `<` button collapses the
panel to a small `>` arrow. The panel is drawn behind the videos so it does not
cover them, and it is placed in free canvas space when possible. Click
`UNOVERLAY`, or press `Shift` + `U`, to dissolve the group; the videos stay where
they are and the top one is selected so it can be dragged off. Overlay groups,
alignment, opacity and collapsed state are saved in the board. Sync the videos
with `S` if you want to compare the same time.

## Boards

Boards are small plain-text `.fafan` files kept in the app's `saves`
folder:

- Linux: `~/.local/share/com.alanbahana.fafan-proto/saves`
- Windows: `%LOCALAPPDATA%\com.alanbahana.fafan-proto\saves`

Boards are named `board 1`, `board 2`, ... by default. Changes autosave
automatically; `Ctrl`/`Cmd` + `S` saves immediately. `Ctrl`/`Cmd` + `Shift` +
`S` saves the current contents as a new board, and `Ctrl`/`Cmd` + `N` starts
an empty board. The dropdown in the top bar switches boards and lists the most
recently used one first.

Each dropdown row has `Ren` and `Del` actions: rename opens a text field, and
delete asks for confirmation before removing the file. Deleting the active
board opens the most recent remaining board, or creates a new one when it was
the last board. Opening a board updates its last-saved time, so the board you
used last is also the one reopened on the next launch. If no boards exist at
all, the app creates and uses `board 1` automatically.

Nothing is embedded: every item is a reference to the media file on disk. A
board stores:

- media paths (relative to the board when possible, plus the absolute path),
- canvas position, scale, size and stacking order,
- per-clip loop and mute state, sync groups, current media time and the anchor,
- overlay groups, their alignment and per-video opacity weights,
- the current zoom and pan.

On load, the relative path is tried first, then the absolute path. Missing
files are skipped with a toast; they are not kept as placeholders, so re-saving
a board after files disappear drops those references. Board names come from
the file names, so renaming a `.fafan` file renames its dropdown entry.

## Testing

The binary has a self test that loads media, decodes, syncs, plays, seeks,
steps, saves and reloads a board file, and writes a screenshot:

```sh
SDL_VIDEODRIVER=offscreen SDL_AUDIODRIVER=dummy ./build/fafan --test \
  --screenshot /tmp/fafan-test.bmp clip1.mp4 clip2.mp4 image.png
```

It prints a single summary line and exits non-zero on failure. This is what the
GitHub Actions workflow runs on Linux and Windows.

Other useful flags:

```sh
./build/fafan --screenshot board.bmp --frames 120 clip.mp4 image.jpg
./build/fafan --size 1600x1000 clip.mp4
./build/fafan --fullscreen clip.mp4
```

For diagnostics, `FAFAN_NO_NV12=1` forces RGBA frame uploads instead of NV12.
`FAFAN_FRAME_CACHE_MB=N` sets the decoded-frame cache budget per clip (default
96 MB; `0` disables the cache). `FAFAN_SEQUENCE_FPS=N` sets the playback rate
for EXR image sequences (default 24). `FAFAN_NO_UPDATE_CHECK=1` skips the
startup release check.

Generate a small local sample set with:

```sh
scripts/make-samples.sh /tmp/fafan-samples
```

The generator does not require system fonts or fontconfig. If you want burned-in
timecodes for visual checks, opt in (a usable font is required; the script
automatically falls back to plain patterns if `drawtext` or the font is missing):

```sh
scripts/make-samples.sh --with-timecode /tmp/fafan-samples
# or point at a specific font:
FAFAN_FONT=/usr/share/fonts/.../SomeFont.ttf scripts/make-samples.sh --with-timecode /tmp/fafan-samples
```

## Troubleshooting

- **CMake cannot find SDL3/FFmpeg** – install the development packages listed
  above. If they live in a custom prefix, set `PKG_CONFIG_PATH` (Linux) or
  `-DFFMPEG_ROOT=...` (Windows).
- **A video does not load** – check the terminal log; FFmpeg prints the reason.
  Fedora's `ffmpeg-free` omits some codecs; RPM Fusion's `ffmpeg` package has the
  full set.
- **Windows: missing DLL** – copy `SDL3.dll`, `avformat-*.dll`,
  `avcodec-*.dll`, `avutil-*.dll`, `swscale-*.dll`, and `swresample-*.dll` next
  to `fafan.exe` (or use vcpkg's app-local deployment).
- **No audio** – a speaker badge appears whenever the file contains an audio
  track. A crossed/grey badge means the clip is muted or SDL could not open an
  output device; click it to toggle mute, and a toast reports a missing device.
  The load log shows `audio=1 ready=0` in that case. The app retries the default
  device in the background and when playback starts, then binds existing
  streams. Audio is mixed by SDL through PipeWire/PulseAudio/ALSA on Linux and
  WASAPI on Windows. Press `T` for a test tone: if that is also silent, fafan
  is routed to a different sink (check the device name in the help screen) or
  the system output is muted.
- **Audio only plays for a short part of a MOV/QuickTime clip** – older builds
  shared the video demuxer, so files with audio stored in separate chunks only
  fed audio during the first chunk. Audio now has its own demuxer/decoder per
  clip; rebuild and retry.
- **A file name shows `?` characters** – the bitmap HUD font is ASCII-only; the
  media itself loads normally.
- **Slow playback with many videos** – decoding is CPU-based. Close unused
  clips, or lower their source resolution before adding them.

## How it works

```
src/main.c          window, event loop, CLI
src/app.c           lifecycle, shared helpers, audio device, frame update
src/app_items.c     item geometry, loading, drag & drop batching
src/app_actions.c   selection, transport, sync groups, view
src/app_boards.c    board file IO, autosave, board list
src/app_board_ui.c  board dropdown/dialog geometry and interaction
src/app_input.c     keyboard/mouse handling and event dispatch
src/app_overlay.c   drag-to-overlay gesture, groups and opacity sliders
src/app_selftest.c  screenshots and automated self test
src/app_update.c    GitHub release check, update popup and button
src/render.c        all drawing (items, HUD, help, drop overlay, grid)
src/media.c         public media API and frame pump
src/media_decode.c  video worker, frame pool and scrub cache
src/media_audio.c   audio worker and audio stream lifecycle
src/media_image.c   stream probing and still-image decoding
src/font.c          5x7 bitmap font atlas (no SDL_ttf)
src/util.c          paths, file timestamps, time formatting
```

- **One video decode thread per video.** The worker decodes ahead into a small
  pool of converted frames (NV12 when the renderer supports it, RGBA otherwise).
  The main thread uploads frames that are due and never blocks on decoding.
- **A separate audio thread per clip with audio.** It opens its own demuxer and
  decoder and keeps roughly a second of audio queued in SDL. This matters for
  QuickTime/MOV files that store audio in chunks instead of interleaving it
  with video (common for iPhone recordings): the video worker no longer
  controls when audio packets are read. Both workers follow the same seek
  generation, so playback, scrubbing and looping stay aligned.
- **Audio stays attached.** An SDL audio stream exists for every clip with an
  audio track even if no output device is available at load. A missing or late
  device is retried when files are loaded, when playback starts, and every few
  seconds; existing streams are bound when it appears. Binding converts to the
  device's actual format, so 44.1 kHz or non-F32 devices work too. The mute
  control therefore does not vanish just because the audio device did.
- **Scrub cache.** Each worker keeps an LRU cache of converted frames near the
  playhead (96 MB per clip by default). A paused seek answers from the cache
  when it can; otherwise drag-scrubbing decodes a short preview burst from the
  nearest keyframe, and a forward scrub keeps decoding from where it already
  is instead of seeking back. Releasing the bar, or resting on a frame while
  still dragging for 120 ms, requests the exact frame. H.264/QuickTime long-GOP
  clips therefore show preview frames immediately and become instant on repeat
  passes; all-intra formats such as ProRes/DNxHD land on exact frames
  throughout.
- **Frame ruler.** The scrub bar draws frame boundaries (subsampled only when
  they would be denser than a few pixels), highlights the current frame, and
  shows `F current/total`; the transport label and hover tooltip use the frame
  the texture is actually showing.
- **Playback clocks live on the main thread.** Synced videos are advanced with
  exactly the same time delta from a shared tick, so they cannot drift relative
  to each other. A seek is a request to the worker; audio is flushed at the same
  time.
- **Images are decoded once** with FFmpeg and cached as an SDL texture. EXR
  stills use FFmpeg's OpenEXR decoder; because EXR is linear-light and the
  renderer is sRGB, values are converted with an sRGB transfer curve (and
  premultiplied EXR alpha is un-premultiplied) before upload. Highlights above
  1.0 clip to white.
- **EXR sequences** are fed to the normal video worker through FFmpeg's image2
  demuxer, so seeking, frame stepping, the scrub cache and sync groups work the
  same way as for a movie. Their linear frames use the same sRGB conversion as
  still EXRs. Sequence fps defaults to 24; set `FAFAN_SEQUENCE_FPS` before
  loading to override it.
- **Overlay stacks** are drawn bottom-to-top with per-layer alpha derived from
  the softmax opacity weights. The bottom layer is opaque and each upper layer
  uses the conditional alpha that produces the requested weight, so the
  composite is fully opaque and the weights add up to 100%.
- The renderer is plain `SDL_Renderer` (OpenGL on Linux, D3D on Windows). No
  GPU video decoding yet; textures are capped at 1920 px wide for videos and
  4096 px for stills.

## Limitations / roadmap

- All UI text uses a 5x7 ASCII bitmap font; non-ASCII characters in file names
  are shown as `?` (paths still work).
- CPU video decoding. A few 1080p clips are comfortable; many 4K clips at once
  will tax the CPU. Hardware decode (VAAPI/D3D11VA) is a natural next step.
- First-pass scrubbing through long-GOP H.264/HEVC still has to decode from the
  preceding keyframe; the decoded-frame cache makes repeat passes instant, but
  there is no disk cache or intraframe transcode yet.
- No undo or video trimming yet.
- There is no dedicated un-overlay action yet; deleting an overlaid video
  removes it from its group.
- Image sequences share one global playback rate (`FAFAN_SEQUENCE_FPS`, default
  24 fps); there is no per-sequence rate control in the UI yet.
- Switching boards saves the current one first. Changes autosave automatically,
  but there is no undo or unsaved-changes prompt.
- Board files reference media by path. Moving media outside the board's
  folder leaves the absolute link in place, but if the absolute path is gone
  too the item is skipped when opening the board.
- Audio-only files and subtitle tracks are ignored; a file must contain a video
  stream.
- Video rotation metadata is not applied.
- Snapshots are BMP (lossless and dependency-free).

## License

fafan is MIT-licensed; see [LICENSE](LICENSE).

The embedded 5x7 bitmap font comes from the Adafruit GFX Library and is used
under the BSD license; the full notice is in
[third_party/font5x7.h](third_party/font5x7.h).

SDL3 is zlib-licensed. FFmpeg is LGPL/GPL depending on how it was built; the
FFmpeg binaries you link or distribute are your responsibility.
