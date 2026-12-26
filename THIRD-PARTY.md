# THIRD-PARTY – xHE/HLS Plugin for Streaming

General notice on the third-party components of this project. The complete
license texts are included unchanged, flat, next to the DLL in `bin\`.

| Component | Version | License | Location / license text |
|---|---|---|---|
| foobar2000 SDK | 2026-12-03 | BSD-3-style (Peter Pawlowski) | statically linked in `bin\foo_xHE-HLS-streaming.dll`; `bin\foobar2000-sdk.sdk-license.txt` |
| pfc (Portable Framework Classes) | 2026-12-03 | MIT-style (Peter Pawlowski) | statically linked in `bin\foo_xHE-HLS-streaming.dll`; `bin\pfc.pfc-license.txt` |
| Own plugin (`foobar-fdk-xhe.cpp`, DLL) | `20261225-183700` | MIT (`Copyright (c) 2026 MiC`) | `src\`, `bin\foo_xHE-HLS-streaming.dll`, `LICENSE` |

## Not included (runtime/prerequisite components)

| Component | Version | License | Source / how to obtain |
|---|---|---|---|
| Fraunhofer FDK AAC incl. xHE-AAC (`libfdk-aac-2.dll`, `libfdk-xhe-aac-0.dll`) | 3.0.0 (MSYS2 `fdk-aac` 3.0.0-1) | Fraunhofer FDK AAC License (proprietary, no patent grant) | MSYS2 UCRT64: `https://repo.msys2.org/mingw/ucrt64/mingw-w64-ucrt-x86_64-fdk-aac-3.0.0-1-any.pkg.tar.zst`; source: `https://github.com/mstorsjo/fdk-aac` (tag `v3.0.0`) |
| foobar2000 (host) | 2.x x64 (tested 2.26.4) | proprietary (freeware) | installed by the user; not part of this project |

The FDK DLLs are loaded by the plugin at runtime from the component folder.
They are not part of this project and are not redistributed; the FDK license
terms apply in addition to the licenses listed here.
