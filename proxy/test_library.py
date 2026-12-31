#!/usr/bin/env python3
"""Usage: py -3 proxy/test_library.py [out/steamgrator-proxy.exe] [--real]
--real also lists the games of this PC's own Steam.
"""
import os
import random
import socket
import struct
import subprocess
import sys
import tempfile
import time

LOOP = "127.0.0.1"


def free_port():
    with socket.socket() as s:
        s.bind((LOOP, 0))
        return s.getsockname()[1]


class Lib:
    def __init__(self, port, hello=b"SGLIB 1\n"):
        self.s = socket.create_connection((LOOP, port), 10)
        self.f = self.s.makefile("rb")
        self.s.sendall(hello)
        self.hello = self.answer()

    def answer(self):
        head = self.f.readline().decode().split()
        if not head:
            return "closed"
        if head[0] == "ERR":
            return head[1]
        body = self.f.read(int(head[1]))
        assert len(body) == int(head[1])
        return body

    def ask(self, line):
        self.s.sendall(line.encode() + b"\n")
        return self.answer()


ACF = '''"AppState"
{
\t"appid"\t\t"%d"
\t"LauncherPath"\t\t"C:\\\\Secret\\\\steam.exe"
\t"name"\t\t"%s"
\t"StateFlags"\t\t"%d"
\t"installdir"\t\t"%s"
\t"SizeOnDisk"\t\t"12345"
\t"buildid"\t\t"777"
\t"LastOwner"\t\t"76561190000000001"
\t"InstalledDepots"
\t{
\t\t"%d"
\t\t{
\t\t\t"manifest"\t\t"8124929965194586177"
\t\t\t"size"\t\t"5"
\t\t}
\t}
}
'''


def write(path, data):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "wb") as f:
        f.write(data)


def make_steam(root):
    steam, other = os.path.join(root, "Steam"), os.path.join(root, "Outra Biblioteca é")
    vdf = '"libraryfolders"\n{\n\t"0"\n\t{\n\t\t"path"\t\t"%s"\n\t}\n\t"1"\n\t{\n\t\t"path"\t\t"%s"\n\t\t"apps"\n\t\t{\n\t\t\t"20"\t\t"1"\n\t\t}\n\t}\n}\n'
    write(os.path.join(steam, "steamapps", "libraryfolders.vdf"), (vdf % (steam.replace("\\", "\\\\"), other.replace("\\", "\\\\"))).encode())
    big = random.Random(1).randbytes(9_000_001)
    games = [(steam, 10, "Jogo Um", 4, "Jogo Um"), (other, 20, "Second ação", 6, "Second"), (steam, 30, "Updating", 1026, "Updating"),
             (steam, 40, "Escape", 4, ".."), (steam, 50, "Gone", 4, "Gone"), (steam, 228980, "Redist", 4, "Redist")]
    for lib, appid, name, flags, d in games:
        write(os.path.join(lib, "steamapps", f"appmanifest_{appid}.acf"), (ACF % (appid, name, flags, d, appid + 1)).encode())
        if appid not in (40, 50):
            write(os.path.join(lib, "steamapps", "common", d, "game.exe"), b"MZ" + name.encode())
    g = os.path.join(steam, "steamapps", "common", "Jogo Um")
    write(os.path.join(g, "Data", "big.pak"), big)
    write(os.path.join(g, "Data", "Ação.txt"), b"utf8")
    write(os.path.join(g, "Data", "sub", "a.txt"), b"a")
    write(os.path.join(g, "Data", "zeros.pak"), bytes(3_000_000))
    write(os.path.join(g, "empty.txt"), b"")
    os.makedirs(os.path.join(g, "vazia"))
    secret = os.path.join(root, "secret")
    write(os.path.join(secret, "s.txt"), b"secret")
    subprocess.run(["cmd", "/c", "mklink", "/J", os.path.join(g, "link"), secret], check=True, capture_output=True)
    return steam, g, big


def tests(exe, root):
    steam, g, big = make_steam(root)
    http, port = free_port(), free_port()
    p = subprocess.Popen([exe, str(http), "--no-socks", "--library", str(port), "--steam-dir", steam, "--lang", "en"],
                         stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    try:
        for _ in range(100):
            try:
                c = Lib(port)
                break
            except OSError:
                time.sleep(0.1)
        assert c.hello == b"" and c.ask("PING") == b""
        assert Lib(port, b"GET / HTTP/1.1\n").hello == "version"
        yield "connection and ping; other protocols are turned away"

        rows = [r.split("\t") for r in c.ask("LIST").decode().splitlines()]
        assert rows == [["10", "777", "12345", "Jogo Um"], ["20", "777", "12345", "Second ação"]], rows
        yield "lists the games ready to play, in every library folder"

        acf = c.ask("ACF 10").decode()
        assert '"manifest"\t\t"8124929965194586177"' in acf and "Secret" not in acf and "7656119" not in acf, acf
        yield "the manifest goes without the owner and this PC's paths"

        tree = [r.split("\t") for r in c.ask("TREE 10").decode().splitlines()]
        paths = [t[3] for t in tree]
        assert paths == ["Data", "empty.txt", "game.exe", "vazia", "Data/Ação.txt", "Data/big.pak", "Data/sub", "Data/zeros.pak", "Data/sub/a.txt"], paths
        assert c.ask("TREE 30") == c.ask("TREE 40") == c.ask("ACF 99") == "nogame"
        yield "the tree: parents first, no links, only listed games"

        info = {t[3]: (t[1], t[2]) for t in tree}

        def read(path, off, n, size=None, time_=None, app=10):
            s, t = info.get(path, ("6", "1"))
            return c.ask(f"READ {app} {size or s} {time_ or t} {off} {n} {path}")
        got = b"".join(read("Data/big.pak", o, 1 << 20) for o in range(0, len(big), 1 << 20))
        assert got == big
        assert read("Data/big.pak", len(big) - 3, 100) == big[-3:] and read("Data/big.pak", len(big) + 5, 9) == b""
        assert read("Data/Ação.txt", 0, 10) == b"utf8" and read("empty.txt", 0, 10) == b""
        assert read("data/BIG.pak", 5, 7, *info["Data/big.pak"]) == big[5:12]
        assert read("Data/big.pak", 0, 5 << 20) == "request"
        yield "reads: whole file, end, empty, accents, any letter case"

        t = str(int(os.stat(os.path.join(root, "secret", "s.txt")).st_mtime))
        for bad in ["../../../../secret/s.txt", "link/s.txt", "Data/../../../appmanifest_10.acf", "/game.exe", "C:/Windows/win.ini",
                    "Data//big.pak", "game.exe:x", "Data\\big.pak", "..", ".", "", "Data", "game.exe.", "NUL", "Data/CON"]:
            r = read(bad, 0, 10, "6", t)
            assert r in ("path", "nofile", "request"), (bad, r)
        yield "nothing outside the game's folder can be read"

        assert read("game.exe", 0, 5, "4") == "changed"
        os.utime(os.path.join(g, "Data", "sub", "a.txt"), (1, 1))
        assert read("Data/sub/a.txt", 0, 5) == "changed"
        yield "a file that changed since the tree is refused"

        for bad in ["READ 10 1", "READ x 1 1 0 1 game.exe", "TREE", "TREE -1", "WRITE 10 x", "", "READ 10 " + "9" * 30 + " 1 0 1 game.exe"]:
            assert c.ask(bad) == "request", bad
        assert c.ask("PING") == b""
        yield "bad requests get an error and the connection goes on"

        def line(path, off, n, size=None, time_=None):
            s, t = info.get(path, ("6", "1"))
            return f"{size or s} {time_ or t} {off} {n} {path}\n"

        def pack(*lines, app=10):
            body = "".join(lines).encode()
            c.s.sendall(f"PACK {app} {len(body)}\n".encode() + body)
            r = c.answer()
            if r != b"":
                return r
            frames = []
            while True:
                raw, packed = struct.unpack("<II", c.f.read(8))
                data = c.f.read(packed)
                if not raw:
                    return (data.decode() or "ok"), frames
                assert packed <= raw <= 1 << 20 and (packed == raw or data[:4] == b"\x28\xb5\x2f\xfd"), (raw, packed)
                frames.append((raw, data))
        assert c.ask("CAPS") == b"pack=1\n"
        small = [line("game.exe", 0, 9), line("Data/Ação.txt", 1, 3), line("empty.txt", 0, 0), line("game.exe", 2, 4)]
        assert pack(*small) == ("ok", [(16, b"MZJogo Umtf8Jogo")])
        end, frames = pack(line("game.exe", 0, 2), line("Data/big.pak", 0, 3 << 20), line("Data/big.pak", len(big) - 5, 5))
        assert end == "ok" and [f[0] for f in frames] == [1 << 20] * 3 + [7]
        assert b"".join(f[1] for f in frames) == b"MZ" + big[:3 << 20] + big[-5:]   # random data goes as it is
        end, frames = pack(line("Data/zeros.pak", 0, 3_000_000))
        assert end == "ok" and sum(f[0] for f in frames) == 3_000_000 and sum(len(f[1]) for f in frames) < 2000
        assert pack() == ("ok", [])
        yield "PACK: many pieces in one answer, stored or compressed"

        for bad in ["../../../../secret/s.txt", "link/s.txt", "Data/../../../appmanifest_10.acf", "C:/Windows/win.ini", "Data", "NUL", ".."]:
            r, frames = pack(line("game.exe", 0, 9), line(bad, 0, 6, "6", t))
            assert r in ("path", "nofile") and b"".join(f[1] for f in frames) in (b"", b"MZJogo Um"), (bad, r)
        assert pack(line("game.exe", 0, 4), line("game.exe", 0, 4, "4"))[0] == "changed" and pack(line("game.exe", 0, 1), app=30)[0] == "nogame"
        for bad in [["x\n"], ["9 1 0 1\n"], [line("game.exe", 0, 99)], [line("game.exe", 10, 0)], [line("Data/big.pak", 0, 5 << 20)] * 2,
                    [line("game.exe", 0, 1)[:-1]], [line("game.exe", 0, 1)] * 4097, [line("Data/big.pak", 0, 9 << 20, str(9 << 20))]]:
            assert pack(*bad) == "request", bad[0]
        assert c.ask("PING") == b""
        for bad in ["PACK 10 999999", "PACK 10", "PACK x 5"]:
            d = Lib(port)
            assert d.ask(bad) == "request" and d.answer() == "closed", bad
        yield "PACK: same limits as READ, bad lists are refused"

        t0, n = time.time(), 0
        while time.time() - t0 < 2:
            for o in range(0, 8 << 20, 1 << 20):
                n += len(read("Data/big.pak", o, 1 << 20))
        yield f"speed on this PC: {n / (time.time() - t0) / 1e6:.0f} MB/s, one connection"

        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as u:
            u.settimeout(3)
            u.sendto(b"SGFIND 1", (LOOP, 8091))
            a = u.recv(512).decode()
            assert a.startswith(f"SGPROXY 1 http={http} socks=0 lib={port} name="), a
            u.sendto(b"hello there", (LOOP, 8091))
            u.settimeout(0.5)
            try:
                raise AssertionError(u.recv(512))
            except socket.timeout:
                pass
        yield "discovery answers with the ports"
    finally:
        p.kill()
        p.wait(5)

    q = subprocess.Popen([exe, str(http), "--no-socks", "--no-library", "--no-announce"], stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL)
    try:
        time.sleep(1.5)
        for port_ in (port, 8090):
            with socket.socket() as s:
                s.settimeout(1)
                assert s.connect_ex((LOOP, port_)) != 0
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as u:
            u.settimeout(1)
            u.sendto(b"SGFIND 1", (LOOP, 8091))
            try:
                raise AssertionError(u.recv(512))
            except (socket.timeout, ConnectionResetError):
                pass
        yield "--no-library and --no-announce turn both off"
    finally:
        q.kill()
        q.wait(5)


def real(exe):
    http, port = free_port(), free_port()
    p = subprocess.Popen([exe, str(http), "--no-socks", "--library", str(port), "--no-announce"], stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL)
    try:
        time.sleep(2)
        c = Lib(port)
        ids = [r.split("\t")[0] for r in c.ask("LIST").decode().splitlines()]
        t0 = time.time()
        n = [len(c.ask("TREE " + i).splitlines()) for i in ids]
        yield f"real Steam: {len(ids)} games, {sum(n)} files and folders, largest {max(n or [0])}, trees in {time.time() - t0:.1f} s"
    finally:
        p.kill()
        p.wait(5)


def main():
    args = [a for a in sys.argv[1:] if not a.startswith("--")]
    exe = os.path.abspath(args[0] if args else os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "out", "steamgrator-proxy.exe"))
    n = 0
    with tempfile.TemporaryDirectory() as root:
        link = os.path.join(root, "Steam", "steamapps", "common", "Jogo Um", "link")
        try:
            for ok in tests(exe, root):
                n += 1
                print("ok ", ok, flush=True)
        finally:
            if os.path.lexists(link):
                os.rmdir(link)   # only the junction, not its target
    if "--real" in sys.argv:
        for ok in real(exe):
            n += 1
            print("ok ", ok, flush=True)
    print(f"{n} passed")


if __name__ == "__main__":
    sys.stdout.reconfigure(encoding="utf-8")
    main()
