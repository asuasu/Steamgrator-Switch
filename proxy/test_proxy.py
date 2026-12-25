#!/usr/bin/env python3
"""Usage: py -3 proxy/test_proxy.py [out/steamgrator-proxy.exe] [--online]
Uses free ports, so a running proxy is not disturbed. --online also connects to Steam.
"""
import concurrent.futures
import os
import socket
import ssl
import struct
import subprocess
import sys
import threading
import time

LOOP = "127.0.0.1"
EXTRA = ["--no-library", "--no-announce"]   # covered by test_library.py


def free_port():
    with socket.socket() as s:
        s.bind((LOOP, 0))
        return s.getsockname()[1]


def steam_port():
    """HTTP CONNECT only accepts some ports."""
    for p in range(27040, 27100):
        with socket.socket() as s:
            try:
                s.bind((LOOP, p))
                return p
            except OSError:
                pass
    raise SystemExit("no free port in 27040-27099")


def tcp_echo(port):
    srv = socket.create_server((LOOP, port), backlog=200)

    def one(c):
        with c:
            while d := c.recv(65536):
                c.sendall(d)

    def serve():
        while True:
            threading.Thread(target=one, args=(srv.accept()[0],), daemon=True).start()
    threading.Thread(target=serve, daemon=True).start()


def tcp_tally():
    """Only works if one side can finish first."""
    port = steam_port()
    srv = socket.create_server((LOOP, port))

    def serve():
        while True:
            c, _ = srv.accept()
            n = 0
            while d := c.recv(65536):
                n += len(d)
            time.sleep(0.2)
            c.sendall(b"got %d" % n)
            c.shutdown(socket.SHUT_WR)
            time.sleep(0.2)   # Windows drops the last bytes when the close comes right after them
            c.close()
    threading.Thread(target=serve, daemon=True).start()
    return port


def udp_echo():
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.bind((LOOP, 0))

    def serve():
        while True:
            try:
                d, a = s.recvfrom(65536)
                s.sendto(b"echo:" + d, a)
            except ConnectionResetError:
                pass
    threading.Thread(target=serve, daemon=True).start()
    return s.getsockname()[1]


def exact(s, n):
    b = b""
    while len(b) < n:
        c = s.recv(n - len(b))
        assert c, "connection closed"
        b += c
    return b


def v4(ip):
    return b"\x01" + socket.inet_aton(ip)


def name(n):
    return b"\x03" + bytes([len(n)]) + n.encode()


class Proxy:
    def __init__(self, cmd, *flags):
        self.http, self.socks_port = free_port(), free_port()
        self.p = subprocess.Popen([*cmd, str(self.http), "--socks", str(self.socks_port), *EXTRA, *flags],
                                  stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        self.out = []
        threading.Thread(target=lambda: self.out.extend(self.p.stdout), daemon=True).start()
        for _ in range(100):
            try:
                socket.create_connection((LOOP, self.socks_port), 1).close()
                return
            except OSError:
                time.sleep(0.1)
        raise SystemExit("the proxy did not start")

    def close(self):
        self.p.kill()
        self.p.wait(5)

    def connect(self, target, line=None):
        s = socket.create_connection((LOOP, self.http), 25)
        s.sendall((line or f"CONNECT {target} HTTP/1.1\r\nHost: {target}").encode() + b"\r\n\r\n")
        head = b""
        while b"\r\n\r\n" not in head:
            c = s.recv(1)
            if not c:
                break
            head += c
        return s, int(head[9:12] or 0)

    def socks(self, cmd, addr, port, via=LOOP):
        s = socket.create_connection((via, self.socks_port), 25)
        s.sendall(b"\x05\x01\x00" + bytes([5, cmd, 0]) + addr + struct.pack(">H", port))
        assert exact(s, 2) == b"\x05\x00"
        r = exact(s, 10)
        assert r[0] == 5 and r[3] == 1, r
        return s, r[1], socket.inet_ntoa(r[4:8]), struct.unpack(">H", r[8:])[0]


def udp(ip, port, data):
    return b"\0\0\0" + v4(ip) + struct.pack(">H", port) + data


def silent(u):
    u.settimeout(0.5)
    try:
        u.recvfrom(65536)
        return False
    except (socket.timeout, ConnectionResetError):
        return True


def common(p, tport, uport):
    s, st = p.connect(f"{LOOP}:{tport}")
    assert st == 200, st
    s.sendall(b"http tunnel")
    assert exact(s, 11) == b"http tunnel"
    s.close()
    yield "HTTP CONNECT tunnels"
    for bad in (f"CONNECT {LOOP}:{uport if uport > 27100 else 5000} HTTP/1.1", f"GET http://{LOOP}:{tport}/ HTTP/1.1"):
        s, st = p.connect("", bad)
        assert st == 403, (bad, st)
        s.close()
    yield "HTTP: other ports and methods get 403"
    s, st = p.connect("no-such-host.invalid:443")
    assert st == 502, st
    s.close()
    yield "HTTP: unknown name gets 502"
    for a in (v4(LOOP), name("localhost")):
        s, rep, _, _ = p.socks(1, a, tport)
        assert rep == 0, rep
        s.sendall(b"hello")
        assert exact(s, 5) == b"hello"
        s.close()
    yield "SOCKS5 CONNECT by address and by name"
    s, rep, _, _ = p.socks(1, v4(LOOP), free_port())
    assert rep in (1, 5), rep
    s.close()
    yield "SOCKS5 CONNECT to a closed port: an error reply"
    s, rep, ip, _ = p.socks(0xF0, name("localhost"), 0)
    assert (rep, ip) == (0, LOOP), (rep, ip)
    s.close()
    s, rep, _, _ = p.socks(0xF0, name("no-such-host.invalid"), 0)
    assert rep == 4, rep
    s.close()
    yield "SOCKS5 RESOLVE"
    s, rep, _, _ = p.socks(2, v4(LOOP), 1)
    assert rep == 7, rep
    s.close()
    yield "SOCKS5 BIND: not supported"
    ctl, rep, rip, rport = p.socks(3, v4("0.0.0.0"), 0)
    assert rep == 0, rep
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as u:
        u.settimeout(3)
        for i in range(20):
            u.sendto(udp(LOOP, uport, b"%d" % i), (rip, rport))
            d, a = u.recvfrom(65536)
            assert a == (rip, rport) and d == udp(LOOP, uport, b"echo:%d" % i), (a, d)
        u.sendto(b"\0\0\x01" + udp(LOOP, uport, b"frag")[3:], (rip, rport))
        assert silent(u), "a fragment was relayed"
        ctl.close()
        time.sleep(0.3)
        u.sendto(udp(LOOP, uport, b"late"), (rip, rport))
        assert silent(u), "the association outlived its control connection"
    yield "SOCKS5 UDP: both ways, fragments dropped, ends with its connection"

    blob = os.urandom(256 << 10)

    def bulk(i):   # in rounds, 32 loopback streams at once can stall on Windows even without a proxy
        s = p.connect(f"{LOOP}:{tport}")[0] if i % 2 else p.socks(1, v4(LOOP), tport)[0]
        for r in range(32):
            data = bytes([i, r]) + blob
            tx = threading.Thread(target=s.sendall, args=(data,), daemon=True)
            tx.start()
            if exact(s, len(data)) != data:
                return False
            tx.join()
        s.close()
        return True
    t = time.monotonic()
    with concurrent.futures.ThreadPoolExecutor(32) as ex:
        assert all(ex.map(bulk, range(32))), "the data came back changed"
    yield f"32 connections at once, 8 MB each way, intact ({time.monotonic() - t:.1f} s)"


def extra(p, tport, uport):
    s = socket.create_connection((LOOP, p.http), 5)
    s.sendall(b"CONNECT %s:%d HTTP/1.1\r\n\r\nearly" % (LOOP.encode(), tcp_tally()))
    assert exact(s, 39).endswith(b"\r\n\r\n")
    s.shutdown(socket.SHUT_WR)
    assert exact(s, 5) == b"got 5"
    s.close()
    yield "bytes sent with the request are kept; one side may finish before the other"
    for junk in (b"\x04\x01\x00\x50", b"GET / HTTP/1.1\r\n\r\n", b"\x05\x01\x02", b"\x05\x01\x00\x05\x01\x00\x09"):
        s = socket.create_connection((LOOP, p.socks_port), 5)
        s.sendall(junk)
        s.settimeout(1)
        try:
            while s.recv(100):
                pass
        except (socket.timeout, ConnectionError):
            pass
        s.close()
    s = socket.create_connection((LOOP, p.http), 5)
    s.sendall(b"A" * 20000)
    try:
        assert s.recv(100) == b""
    except ConnectionError:
        pass
    s.close()
    assert p.p.poll() is None, "the proxy died"
    yield "malformed requests: refused, the proxy stays up"


def rules(p, tport, uport):
    own = [LOOP, "localhost", "[::1]", "[::ffff:127.0.0.1]", "0.0.0.0", socket.gethostbyname(socket.gethostname())]
    for h in own + ["10.255.255.1", "192.168.255.1", "172.16.255.1", "169.254.1.1", "100.64.0.1", "224.0.0.1", "[fe80::1]", "[fd00::1]"]:
        s, st = p.connect(f"{h}:{tport}")
        assert st == 403, (h, st)
        s.close()
    yield "HTTP: this PC, the local network and VPN addresses get 403"
    for h in [LOOP, own[-1], "10.255.255.1", "192.168.255.1", "169.254.1.1", "100.64.0.1", "224.0.0.1", "0.0.0.0", "255.255.255.255"]:
        s, rep, _, _ = p.socks(1, v4(h), 445)
        assert rep == 2, (h, rep)
        s.close()
    s, rep, _, _ = p.socks(1, name("localhost"), tport)
    assert rep == 2, rep
    s.close()
    s, rep, _, _ = p.socks(1, b"\x04" + socket.inet_pton(socket.AF_INET6, "::ffff:127.0.0.1"), tport)
    assert rep == 2, rep
    s.close()
    yield "SOCKS5: the same addresses are refused, also by name and as IPv6"
    ctl, rep, rip, rport = p.socks(3, v4("0.0.0.0"), 0)
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as u:
        u.sendto(udp(LOOP, uport, b"x"), (rip, rport))
        assert silent(u), "a datagram reached this PC"
    ctl.close()
    yield "SOCKS5 UDP: the same addresses are refused"


def busy(cmd):
    with socket.create_server(("0.0.0.0", 0)) as s:
        port = s.getsockname()[1]
        r = subprocess.run([*cmd, str(port), "--no-socks", *EXTRA, "--lang", "en"], stdin=subprocess.DEVNULL, capture_output=True, timeout=10)
    text = r.stdout.decode("utf-8", "replace")
    assert r.returncode == 1 and f"port {port}" in text and "python" in text.lower(), text
    yield "a busy port is reported, with the program that holds it"


def online(p):
    def tls(s, host):
        with ssl.create_default_context().wrap_socket(s, server_hostname=host) as t:
            t.sendall(b"HEAD / HTTP/1.1\r\nHost: %s\r\nConnection: close\r\n\r\n" % host.encode())
            assert t.recv(12).startswith(b"HTTP/1.1")
    host = "store.steampowered.com"
    s, st = p.connect(f"{host}:443")
    assert st == 200, st
    tls(s, host)
    s, rep, ip, _ = p.socks(0xF0, name(host), 0)
    assert rep == 0
    s.close()
    s, rep, _, _ = p.socks(1, v4(ip), 443)
    assert rep == 0, rep
    tls(s, host)
    yield "online: TLS to Steam through both ports"
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as u:
        u.connect(("1.1.1.1", 53))
        lan = u.getsockname()[0]
    ctl, rep, rip, rport = p.socks(3, v4("0.0.0.0"), 0, lan)
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as u:
        u.bind((lan, 0))
        u.settimeout(5)
        q = b"\x12\x34\x01\0\0\x01\0\0\0\0\0\0" + b"\x0csteampowered\x03com\0\0\x01\0\x01"
        u.sendto(udp("1.1.1.1", 53, q), (rip, rport))
        d, _ = u.recvfrom(65536)
        assert d[:10] == udp("1.1.1.1", 53, b"") and d[10:12] == b"\x12\x34", d
    ctl.close()
    yield "online: UDP to the Internet and back"


def main():
    args = [a for a in sys.argv[1:] if not a.startswith("--")]
    exe = args[0] if args else os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "out", "steamgrator-proxy.exe")
    script = exe.endswith(".py")   # proxy.py only does part of this
    exe = os.path.abspath(exe)
    if script:
        EXTRA.clear()
    cmd = [sys.executable, "-u", exe] if script else [exe]
    tport = steam_port()
    tcp_echo(tport)
    uport = udp_echo()
    p = Proxy(cmd, "--allow-loopback")
    procs = [p]
    try:
        tests = [common(p, tport, uport)]
        if not script:
            r = Proxy(cmd)
            procs.append(r)
            tests += [extra(p, tport, uport), rules(r, tport, uport), busy(cmd)]
        if "--online" in sys.argv:
            tests.append(online(procs[-1]))
        n = 0
        for t in tests:
            for ok in t:
                n += 1
                print("ok ", ok, flush=True)
    finally:
        for x in procs:
            x.close()
    print(f"{n} passed")


if __name__ == "__main__":
    main()
