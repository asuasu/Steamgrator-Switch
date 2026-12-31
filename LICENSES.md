# Third-party licenses

The license of the app and the proxy themselves is in [LICENSE](LICENSE).

The full texts are in `licenses/`. Whoever distributes the binaries must send that folder along (`out/licenses/`).

## Inside `steamgrator.nro`

| Component | License | Text |
| --- | --- | --- |
| mbedTLS (in `libsteamcore.a`) | Apache 2.0 | `mbedtls.txt` |
| zlib (in `libsteamcore.a`) | zlib | `zlib.txt` |
| Zstandard (in `libsteamcore.a` and the proxy) | 3-clause BSD | `zstd.txt` |
| LZMA SDK (in `libsteamcore.a`) | Public domain | |
| RmlUi | MIT | `RmlUi.txt` |
| stb_image | MIT or public domain | `stb.txt` |
| FreeType | FreeType License (FTL) | `FreeType-FTL.txt` |
| HarfBuzz | Old MIT | `harfbuzz.txt` |
| libpng | libpng | `libpng.txt` |
| bzip2 | BSD-style | `bzip2.txt` |
| OunceVK (Mesa: NVK and Zink) | MIT, with parts under other licenses | `ouncevk.md`, `ouncevk-mesa.rst` |
| libounce and libnx | ISC | `libounce.txt`, `libnx.txt` |
| libkaihen | ISC | `libkaihen.txt` |
| mimalloc | MIT | `mimalloc.txt` |
| Mozilla's certificates (`cacert.pem`) | MPL 2.0 | https://www.mozilla.org/MPL/2.0/ |

Portions of this software are copyright © 2024 The FreeType Project (https://freetype.org). All rights reserved.

The QR code generator follows Project Nayuki's reference implementation (MIT).

## Inside `steamclient64.dll` and `steamclient.dll`

mbedTLS, zlib, Zstandard and the LZMA SDK, as above, plus:

| Component | License | Text |
| --- | --- | --- |
| GameNetworkingSockets (Valve, open source) | 3-clause BSD | `GameNetworkingSockets.txt` |
| Protocol Buffers | 3-clause BSD | `protobuf.txt` |
| subhook | 2-clause BSD | `subhook.txt` |
| stb_image | MIT or public domain | `stb.txt` |
| `vcruntime140.dll` (Microsoft, embedded) | Visual Studio redistribution terms | |

These DLLs are not Valve's: they are an independent implementation of the same interfaces.

## `wine.nro` and Wine's DLLs

Built from `wine/`: Wine, under the LGPL 2.1 or later (`wine/LICENSE`, `wine/COPYING.LIB`), with our changes under the same
license. They are not part of `out/`. Whoever distributes them must offer the source code, and add the licenses of what is
linked into them: FEX, GStreamer, GLib, FFmpeg, capstone and the console's libraries. The devkit's FFmpeg is built with its
GPL parts, so `wine.nro` as a whole is under the GPL 2 or later.

DXVK (zlib license) and vkd3d-proton (LGPL 2.1), with our changes, come from
[steamgrator-dxvk](https://github.com/marcussacana/steamgrator-dxvk), branch `horizon`.

## `steamgrator-proxy.exe`

Our own code; it only uses the Windows API and the compiler's C++ library.

---

Steam and the Steam logo, used in the app's icon, are trademarks of Valve Corporation. Nintendo Switch is a trademark of Nintendo. This project is not affiliated with
either of them.
