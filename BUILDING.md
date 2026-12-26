# Building

The script does everything in a container, with no Internet access while compiling. The result goes to `out/`:

| Path | What it is |
| --- | --- |
| `out/sd/` | What goes to the root of the SD card (the app, the steamclient DLLs and the certificates) |
| `out/steamgrator-proxy.exe` | The proxy for the PC |
| `out/licenses/` | The license texts, to distribute along with the binaries |

## Getting the code

Wine is a submodule, and the app and the proxy build without it. To get it too:

```sh
git clone --recurse-submodules --shallow-submodules https://github.com/marcussacana/Steamgrator-Switch
```

In a clone that does not have it yet: `git submodule update --init --depth 1`. Wine is built separately: see
`wine/horizon/README.md`.

## Windows

You need:

- [Git](https://git-scm.com/download/win);
- [Podman](https://podman.io) or Docker, already started;
- optional: Visual Studio with the C++ tools. If present, it builds the proxy; otherwise the container does.

In PowerShell, in the repository's folder:

```powershell
# once: creates the image with the development kit (downloads a few GB)
powershell -ExecutionPolicy Bypass -File build.ps1 image

# builds everything
powershell -ExecutionPolicy Bypass -File build.ps1
```

A single part: `build.ps1 app`, `build.ps1 proxy`, `build.ps1 package` or `build.ps1 deps`.

## Linux and macOS

You need Git and Podman or Docker.

```sh
podman build -t steamgrator-switch .
./build.sh deps
podman run --rm --network none -v "$PWD:/work" -w /work steamgrator-switch bash build.sh
```

## Without a container

`./build.sh` works directly with devkitPro (`DEVKITPRO` set), the packages installed by `tools/install-ounce.sh`, FreeType,
HarfBuzz, libpng, bzip2 and zlib from the Switch portlibs, CMake, Ninja and MinGW-w64. On Windows the proxy also builds on
its own with `proxy\build.bat` (Visual Studio).

## Options

| PowerShell | `build.sh` (environment variable) | Effect |
| --- | --- | --- |
| `-Version 1.0.2` | `SG_VERSION=1.0.2` | The app's version, used by the self update |
| `-UpdateUrl https://...` | `SG_UPDATE_URL=https://...` | The update manifest. Without it, updating is off |
| `-Proxy ip:port` | `SG_PROXY=ip:port` | Proxy built into the app. Do not use it in versions you distribute: `proxy.txt` does the same |
| `-Image name` | | Another container image |

## What is downloaded

- For the image: `devkitpro/devkita64`, the packages from `pkg.ouncebrew.org` (signature checked) and Debian's MinGW-w64.
- In `app/third_party/`: RmlUi and stb, at the commits pinned in `app/third_party.txt`.

## The precompiled library

`steamgrator/lib/libsteamcore.a` already includes mbedTLS, zlib, zstd and the LZMA decoder. The public API is in
`steamgrator/include/steamcore.h`; the headers in `include/internal/` are the ones the app uses beyond it, and may change
from one version to the next. The library, the headers and the two DLLs in `steamgrator/steamclient/` are of the same
version: replace them all together. The script checks the binaries against `steamgrator/SHA256SUMS`.

## Tests

```powershell
py -3 proxy/test_proxy.py            # the proxy, on free ports
py -3 proxy/test_proxy.py --online   # includes a real connection to Steam
py -3 proxy/test_library.py          # discovery and the PC's games, with a fake Steam
py -3 app/tools/check_lang.py        # the app's translations
```
