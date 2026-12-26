# foobar xHE/HLS Plugin for Streaming

## Project overview, license and features

foobar2000 component (x64 DLL `foo_xHE-HLS-streaming.dll`) for xHE-AAC/USAC
and AAC via Fraunhofer FDK AAC 3.0.0 as well as progressive fMP4, HLS, DASH
and playlist streaming. Own code: **MIT** (`Copyright (c) 2026 MiC`,
`LICENSE`); full source code in `src\` (`foobar-fdk-xhe.cpp`,
`foobar-fdk-xhe.build.cmd`), binary `bin\foo_xHE-HLS-streaming.dll`
(version `20261225-183700`, 431,616 bytes, SHA256
`4A32810A0BEA316865D36A7F20D9863C4BFA3E9ED92F4C70C240D8CF9D878A15`).
Statically linked SDK parts: see `THIRD-PARTY.md` and
`bin\foobar2000-sdk.sdk-license.txt`, `bin\pfc.pfc-license.txt`.

**Not included:** the FDK runtime `libfdk-aac-2.dll` and
`libfdk-xhe-aac-0.dll` (Fraunhofer license, no redistribution) and
foobar2000 itself. See Installation for how to obtain them.

### Relationship to the other projects

The release consists of three projects: **BUTT xHE/HLS Mod**, **Icecast xHE/HLS Mod** and **xHE/HLS Plugin for Streaming**.

- The plugin plays streams produced by **Icecast xHE/HLS Mod** from the source provided by **BUTT xHE/HLS Mod**: direct `http://host:port/stream024`, HLS
  `http://host:port/stream024/hls.m3u8`, DASH
  `http://host:port/stream024/manifest.mpd` and the global playlists
  `/playlist.m3u`, `/playlist-hls.m3u`, `/playlist-dash.m3u`.
- Local file playback works independently; neither **BUTT xHE/HLS Mod** nor
  **Icecast xHE/HLS Mod** is required for it. The plugin is an optional client
  for the outputs of the other projects.

### Features

- **Decoder (local files):** xHE-AAC/USAC (AOT 42) and the other FDK
  profiles (AAC-LC, HE-AAC v1/v2) from progressive MP4/M4A; gapless
  trimming, seeking, common `ilst` tags.
- **Streaming input:** progressive fMP4, HLS (fMP4, WebM, raw MP3 segments
  without `EXT-X-MAP`), DASH (`SegmentTemplate` + `SegmentTimeline`; fMP4,
  WebM, raw MP3 without initialization) and playlists in M3U/M3U8/XSPF/MPD
  format (local or HTTP).
- **Codec pass-through:** AAC/xHE are decoded via FDK; PCM
  (`ipcm`/`fpcm`/`pcmC`), Opus, FLAC, Vorbis and MP3 are passed as packets
  to foobar2000's own packet decoders (including bit depth).
- **Encoder (foobar2000 converter):** xHE-AAC (USAC, AOT 42) as M4A, CBR,
  mono/stereo, loudness measurement and level-neutral encoding.
- **File types:** `*.M4A;*.MP4;*.M4B;*.M4R;*.M3U;*.M3U8;*.MPD;*.XSPF`.

## Installation and prerequisites

- Windows 10/11 x64, foobar2000 2.x x64 (tested with 2.26.4 x64); no admin
  rights required, the DLL binds only to `shared.dll` (foobar2000) and
  `KERNEL32.dll` (static CRT).
- **Obtain the FDK DLLs yourself (not in this package):** extract the MSYS2
  package `mingw-w64-ucrt-x86_64-fdk-aac` 3.0.0-1
  (`https://repo.msys2.org/mingw/ucrt64/mingw-w64-ucrt-x86_64-fdk-aac-3.0.0-1-any.pkg.tar.zst`)
  and copy `libfdk-aac-2.dll` and `libfdk-xhe-aac-0.dll` from `ucrt64\bin\`
  into the same component folder as `foo_xHE-HLS-streaming.dll`.
  Source: `https://github.com/mstorsjo/fdk-aac` (tag `v3.0.0`); license:
  Fraunhofer FDK AAC (proprietary, no patent grant).
- **Installation:** close foobar2000 and copy the entire contents of `bin\`
  (DLL + license texts) to
  `user-components-x64\foo_xHE-HLS-streaming\`:
  - installed foobar2000: `%APPDATA%\foobar2000-v2\user-components-x64\foo_xHE-HLS-streaming\`
  - portable: `<foobar2000 folder>\profile\user-components-x64\foo_xHE-HLS-streaming\`
  The folder name must match the DLL basename without `.dll`; foobar2000 only
  loads `foo_*.dll`. Then start foobar2000; under *Preferences > Components*,
  “xHE/HLS Plugin for Streaming” appears with its version. Without the FDK
  DLLs, decoder/encoder report “cannot load libfdk-aac-2.dll …” or
  “… libfdk-xhe-aac-0.dll …”.
- **Build from source (optional, Windows / MSVC x64):** prerequisites:
  portable MSVC (14.44.35207 preferred, otherwise another installed version)
  with `setup_x64.bat`, Windows SDK (10.0.26100.0 preferred), foobar2000 SDK
  2026-12-03 and FDK-AAC headers (`include\fdk-aac`, `include\fdk-xhe-aac`).
  Set paths via `FOO_MSVC_DIR`, `FOO_FB_SDK`, `FOO_FDK_DIR` (or
  `deps\msvc`, `deps\foobar2000-sdk`, `deps\fdk-aac` next to the script);
  `FOO_OUT_DIR`/`FOO_BUILD_DIR` override output/intermediate directories.
  Invocation in `src\`: `foobar-fdk-xhe.build.cmd [-c|--clean] [-h|--help]`;
  default output `bin\` in the project layout. The script checks all
  prerequisites up front and reports missing items in one pass (`[MISS]…`,
  exit 1).

## Program help / configuration help

The component is not a standalone program and has no command-line switches of
its own. Operation via foobar2000:

- Play files/URLs via *File > Open* or playlists (`m3u`, `m3u8`, `mpd`,
  `xspf` or direct stream URLs such as `…/stream024`,
  `…/stream024/hls.m3u8`, `…/stream024/manifest.mpd`).
- Converter: output format “xHE-AAC” (`.m4a`) in foobar2000's converter;
  mono/stereo, input sample rates as supported by FDK.
- **Advanced preferences** (*Preferences > Advanced > Tools*):
  - `FDK xHE-AAC encoder: stereo bitrate (kbps)` – default 128, range
    16–320 (even values, CBR)
  - `FDK xHE-AAC encoder: mono bitrate (kbps)` – default 64, range 12–162
- Build script: `foobar-fdk-xhe.build.cmd -h` prints help, dependency URLs
  and current paths; `-c`/`--clean` rebuilds `pfc.lib`, `sdk.lib` and the
  plugin object. Exit codes: `0` = ok, `1` = missing prerequisite or build
  error, `2` = unknown switch.

## Technical and design decisions

- **License separation:** own code is MIT. The statically linked foobar2000
  SDK parts (2026-12-03) are under the BSD-3-style SDK license, `pfc` under
  an MIT-style free license; both texts are included unchanged in `bin\`.
  FDK-AAC is a separately obtained, dynamically loaded component with its
  own license; it is not part of the package and is referenced in
  `README.md`/`THIRD-PARTY.md`.
- **Dynamic loading:** `libfdk-aac-2.dll` and `libfdk-xhe-aac-0.dll` are
  loaded at runtime from the component folder (no import link, no FDK code
  inside the plugin); the DLL binds only to `shared.dll` and `KERNEL32.dll`.
- **Generic streaming input:** HLS/DASH/playlist parsers deliver raw codec
  packets; AAC/xHE go to FDK, PCM/Opus/FLAC/Vorbis/MP3 go to foobar2000's
  packet decoders (no reimplementation of decoders in the plugin). MP3-fMP4
  is detected via ESDS OTI `0x6B`/`0x69`.
- **Encoder:** CBR, loudness measurement and level-neutral processing before
  FDK encoding; M4A container with an own MP4 muxer; files larger than 4 GB
  are rejected (32-bit `stco`).
- **Known limits:** without the FDK DLLs no AAC/xHE decoding or encoding;
  static progressive MP3-fMP4 files over HTTP were not successfully tested
  (HLS/DASH/classic fMP4 work). No tag writing (`retag`/`remove_tags`
  unsupported).
