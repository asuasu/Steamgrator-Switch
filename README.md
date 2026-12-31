# Steamgrator-Switch

A Steam client for Nintendo Switch 2 with homebrew: QR code sign-in, library, game downloads, achievements and cloud
saves.

## This fork

[Upstream](https://github.com/marcussacana/Steamgrator-Switch) plus:

- Downloads owned DLCs that upstream leaves out.
- Finds the executable of games whose Steam launch entries are tied to the public branch.
- Uses the proxy in the console's internet settings.
- **Compatibility** settings for the screen resolution (720p or 1080p) and the reported graphics card.
- In Wine: replacing existing files, for games that could not save, and the Documents folder's registry entry.
- In Wine, for programs that crashed or refused to start: signature checks, the Windows 10 version, memory for big programs,
  and fixes in the x86 translator (FEX). Those need FEX's DLLs built from this fork too.
- Games use a plain web proxy when it has no SOCKS5 port.
- It never updates itself, so an upstream release does not replace it. Recommended game settings and optional modules still
  come from upstream.

What is in this repository:

| Folder | What it is |
| --- | --- |
| `app/` | The console app (`steamgrator.nro`), as source code |
| `plugin/` | The optional kaiHEN plugin that keeps one Steam sign-in for the app and the games, built into the app |
| `modules/` | How the optional Windows components are packed. The lists the app downloads are in the [`data`](https://github.com/marcussacana/Steamgrator-Switch/tree/data) branch |
| `steamgrator/` | The Steam part, already compiled: `lib/libsteamcore.a` for the app, and the DLLs in `steamclient/`, which serve the games |
| `proxy/` | The PC program: takes the console to Steam and offers the games installed on the PC |
| `wine/` | Valve's Wine with our port to the Switch 2, which runs the Windows games: source code, in [a repository of its own](../../../Steamgrator-Wine) (Git submodule) |

DXVK, which gives the games Direct3D, is in [steamgrator-dxvk](https://github.com/marcussacana/steamgrator-dxvk), branch `horizon`.

The build script here **does not build `wine/`**: that has its own steps, in
[its README](../../../Steamgrator-Wine/blob/horizon/horizon/README.md). Without `wine.nro` the app signs in, shows the library
and downloads games, but does not start any. Its place on the SD card is `steamgrator/wine/wine.nro`, outside `switch/`, so
the homebrew menu lists only Steamgrator.

To compile, see [BUILDING.md](BUILDING.md).

## Recommended game settings

When [`profiles/profiles.ini`](https://github.com/marcussacana/Steamgrator-Switch/blob/data/profiles/profiles.ini) in the `data` branch has the game, its settings show **Recommended** among the profiles. To share yours, open a pull
request to that branch with a section for the game: the file's first lines say how.

## License

The app (`app/`), the plugin (`plugin/`), the proxy (`proxy/`) and the build scripts are open source, under the [MIT license](LICENSE). It does not
cover the precompiled files in `steamgrator/`, whose source code is not public, nor Wine, which is under the LGPL. Licenses of
what comes along: [LICENSES.md](LICENSES.md).

## Installing on the console

Copy the contents of `out/sd/` to the root of the SD card and open Steamgrator from the homebrew menu.

## On the PC: Steamgrator Proxy

It is an optional program that does two things:

- takes the console to the Internet when it can only reach the local network;
- offers the console the games already installed in the PC's Steam.

The PC and the console must be on the same network.

1. Download `Steamgrator-Proxy-<version>.zip` from the [releases](https://github.com/marcussacana/Steamgrator-Switch/releases),
   unzip it on the PC and double-click `steamgrator-proxy.exe`. There is nothing to install.
2. Windows asks whether the program may use the network: tick **Private networks** and click **Allow**.
3. Open Steamgrator on the console. It finds the PC by itself.
4. Keep the window open while you use the console. To stop, close it.

If the console does not find the PC, press **X** on the search screen and type the IP shown in the window. Or press **S** in the window to create a `proxy.txt` with its address, and copy the file
to the `steamgrator` folder of the SD card. That covers only the Internet: copying and playing from the PC need the console
to find it.

### The console's own proxy

If a proxy is on in the console's internet settings, Steamgrator uses it for Steam, downloads and updates, and for the
games' connection to Steam. What a game connects to by itself does not go through it. The proxy must accept `CONNECT` to
Steam's ports; one that asks for a user name and password does not work. `proxy.txt` wins over it, and an empty
`proxy.txt` turns it off in Steamgrator. A PC running Steamgrator Proxy is used instead when the console's proxy does
not answer, or when you type the PC's IP.

### Games on the PC

The page of a game that your account owns, and that is installed and up to date in the PC's Steam, shows:

- **Copy from PC** (L button): copies the files over the local network instead of downloading everything from Steam. If it
  stops halfway, it goes on from where it was. At the end Steam checks the installation and downloads whatever is missing.
  From then on the game runs straight from the SD card.
- **Play from PC** (R button): the game runs on the Switch, reading the files that stay on the PC. Only what the game
  writes, such as saves, goes to the SD card.

If the connection drops while you play from the PC, the game pauses, a notice appears, and it goes on by itself when the
connection is back. Avoid updating the game on the PC while you play. Games on the SD card do not depend on the PC.

The proxy only reads the games: it never changes or deletes anything on the PC. To not offer them, open it with
`--no-library`.

### If something goes wrong

- **"Windows protected your PC"**: it appears because the program has no digital signature. Click *More info* and then *Run
  anyway*, if you downloaded the file from here.
- **The console does not connect**: it is almost always the firewall. In *Windows Security > Firewall & network protection >
  Allow an app through firewall*, tick Steamgrator Proxy under *Private*. Also check, in your network's properties in
  Windows, that it is set as a *Private network*.
- **The PC's game does not show up**: it must be installed with no update pending in the PC's Steam, and belong to the
  account that is on the console. The list refreshes every 20 seconds.
- **"Could not open port"**: the window says which program is using it. Close that program and open the proxy again.

### What the proxy accepts

- It only serves devices on the local network.
- From the PC, it only hands out the files of the games installed in Steam. It gives no access to the rest of the PC, nor to
  other devices on the network or on a VPN.
- Port 8080 (the app) only opens connections to Steam's ports: 80, 443 and 27000 to 27100. Port 1080 (the games) accepts any
  port on the Internet.
- It has no password: while it is open, any device on your local network can use it, see the list of your games and copy
  their files. Do not use it on a public network.
- It announces the PC's name and the ports to the local network. `--no-announce` turns that off.
- It shows the addresses accessed in the window (**L** key), never the content, and writes nothing to disk.

Command-line options:

| Option | Effect |
| --- | --- |
| `[port]` | The app's port, 8080 by default. The console finds the new one by itself |
| `--socks PORT`, `--no-socks` | The games' port, or off. Games always look for 1080 |
| `--library PORT`, `--no-library` | The port for the PC's games, 8090 by default, or off |
| `--steam-dir FOLDER` | Steam's folder, if the program does not find it |
| `--no-announce` | Neither answers nor announces itself to the console on the network (UDP 8091) |
| `--allow-lan` | Allows destinations on the local network, such as a Steam download cache at home |
