#!/usr/bin/env python3
"""LAN OTA server for a pre-publish candidate (spec D2, LAN-A): serves ONE manifest and the candidate image(s), to the board(s) you name,
over plain http, and nothing else. Standard library only; no network access beyond the socket it binds.

  serve_manifest.py --bind <LAN-IP> --allow-client <board-IP> --version 0.4.35 --image esp32=<firmware.bin> [--image esp8266=<...>]
                    [--port 8765] [--channel prod] [--exit-after-download esp32] [--max-seconds 1800] [--print-manifest]
  serve_manifest.py --selftest [--fixture-manifest <manifest.json written by tools/make_manifest.py>]

What it serves (exact allow-list; no directory listing, no query strings, no path traversal, GET and HEAD only):
  /manifest.json          {"firmware_version":"X.Y.Z","channel":"prod","builds":{"<env>":{"url":"<base>/firmware-<env>.bin","sha256":"<64 hex>"}}}
  /firmware-<env>.bin     the image given with --image <env>=PATH (Content-Length always sent: the OTA client streams to a flash partition)
The manifest has the same shape tools/make_manifest.py writes (PROTOCOL.md section 6) and the same asset names, so the OTA client takes
it unchanged: manifest URL = NVS fry_ota/url (set with headless_gate.py capture --set-ota-url), image URL = <base>/firmware-<env>.bin.
`firmware_version` must be plain X.Y.Z and greater than what the board runs (decideOtaUpdate, src/core/ota_client.cpp:1250-1300).
On the ESP8266 the manifest body must stay <= 4096 bytes (lib/fry_core/ota_manifest_read.h) and the image must report the same version
as the manifest (ota_version_guard.h): that is why every image is checked to CONTAIN the version as a NUL-delimited string (the way the
firmware embeds it) before the server starts; a substring such as 0.4.3 inside 0.4.35 does not pass.

Safety:
  * --bind is a concrete PRIVATE interface address (RFC1918 10/8 172.16/12 192.168/16, CGNAT 100.64/10, link-local 169.254/16, loopback).
    0.0.0.0, ::, empty, host names and every public address are refused (the server must not listen on every interface or be reachable
    from the internet).
  * Only the addresses given with --allow-client are served; any other peer gets 403 and a log line (--any-client turns this off, loudly).
  * The server stops by itself after --max-seconds (default 1800) so it is never left running after the window.
  * The log (stdout) has time, peer, method, path, status and byte count; no headers, no bodies.
Exit codes: 0 stopped normally (window over, or --exit-after-download satisfied), 1 selftest failed, 2 refused / usage error.
"""
import argparse
import hashlib
import http.client
import http.server
import ipaddress
import json
import os
import re
import socket
import socketserver
import sys
import threading
import time

ENVS = ("esp8266", "esp32", "esp32s3", "esp32c3")
# Largest image each chip's OTA slot takes: ESP32 family app slot 0x1E0000 (partitions csv), ESP8266 irom0 limit (eagle.flash.4m1m.ld).
MAX_IMAGE = {"esp32": 0x1E0000, "esp32s3": 0x1E0000, "esp32c3": 0x1E0000, "esp8266": 0xFEFF0}
MANIFEST_MAX = 4096  # kManifestMaxBytes (ESP8266)
VERSION_RX = re.compile(r"^\d+\.\d+\.\d+$")


class Refused(Exception):
    pass


PRIVATE_NETS = tuple(ipaddress.ip_network(n) for n in ("10.0.0.0/8", "172.16.0.0/12", "192.168.0.0/16", "100.64.0.0/10", "169.254.0.0/16", "127.0.0.0/8"))


def parse_bind(addr):
    try:
        ip = ipaddress.ip_address(addr)
    except ValueError:
        raise Refused("--bind must be a concrete interface IP address, got %r (host names are not accepted)" % addr)
    if ip.is_unspecified:
        raise Refused("--bind %s would listen on every interface; give the LAN interface address" % addr)
    if ip.version != 4:
        raise Refused("--bind: IPv4 only (the boards are IPv4)")
    if not any(ip in n for n in PRIVATE_NETS):
        raise Refused("--bind %s is not a private address (RFC1918, CGNAT 100.64/10, link-local or loopback): refusing to serve firmware on a public interface" % addr)
    return str(ip)


def parse_clients(clients, any_client):
    if any_client:
        return None
    if not clients:
        raise Refused("give --allow-client <board IP> (repeatable), or --any-client to serve every peer that can reach the bind address")
    out = set()
    for c in clients:
        try:
            ip = ipaddress.ip_address(c)
        except ValueError:
            raise Refused("--allow-client %r is not an IP address" % c)
        if ip.is_unspecified or ip.is_multicast:
            raise Refused("--allow-client %s is not a host address" % c)
        out.add(str(ip))
    return out


def load_images(specs, version, check_version=True, reader=None):
    """specs: ["env=PATH", ...] -> {env: bytes}. reader(path)->bytes is injectable for the selftest."""
    reader = reader or (lambda p: open(p, "rb").read())
    images = {}
    for spec in specs:
        if "=" not in spec:
            raise Refused("--image expects ENV=PATH, got %r" % spec)
        env, path = spec.split("=", 1)
        if env not in ENVS:
            raise Refused("--image: unknown env %r (one of %s)" % (env, ", ".join(ENVS)))
        if env in images:
            raise Refused("--image %s given twice" % env)
        try:
            data = reader(path)
        except OSError as e:
            raise Refused("cannot read %s: %s" % (path, e))
        if not data:
            raise Refused("%s is empty" % path)
        if len(data) > MAX_IMAGE[env]:
            raise Refused("%s is %d bytes, over the %d byte OTA slot of %s" % (path, len(data), MAX_IMAGE[env], env))
        if check_version and (b"\x00" + version.encode() + b"\x00") not in data:
            raise Refused("%s does not contain the NUL-delimited version string %s: it is not the %s image (use --no-version-check to override)" % (path, version, version))
        images[env] = data
    if not images:
        raise Refused("at least one --image ENV=PATH is required")
    return images


def build_manifest(version, channel, base, images):
    if not VERSION_RX.match(version):
        raise Refused("--version must be plain X.Y.Z (a pre-release tag is never newer for the OTA client), got %r" % version)
    if channel not in ("prod", "test"):
        raise Refused("--channel must be prod or test")
    doc = {"firmware_version": version, "channel": channel,
           "builds": {env: {"url": "%s/firmware-%s.bin" % (base, env), "sha256": hashlib.sha256(images[env]).hexdigest()} for env in sorted(images)}}
    body = (json.dumps(doc, separators=(",", ":")) + "\n").encode("ascii")
    if len(body) > MANIFEST_MAX:
        raise Refused("manifest is %d bytes, over the ESP8266 cap of %d" % (len(body), MANIFEST_MAX))
    return body


class Server(socketserver.ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True
    allow_reuse_address = True

    def server_bind(self):
        # http.server.HTTPServer.server_bind ends with socket.getfqdn(host): a resolver query (PTR) at start-up, a stall on a LAN without a resolver, and a
        # network access the module docstring rules out (review B7 F6). Bind only; the name is the address we were given.
        socketserver.TCPServer.server_bind(self)
        host, port = self.server_address[:2]
        self.server_name = host
        self.server_port = port

    def __init__(self, addr, handler, manifest, images, allow, log):
        super().__init__(addr, handler)
        self.manifest, self.images, self.allow, self.log = manifest, images, allow, log
        self.completed = set()
        self.done = threading.Event()
        self.exit_after = None
        self.served = []  # (peer, method, path, status, bytes)


class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.0"  # one request per connection; the ESP8266 client is happiest with Connection: close
    server_version = "fry-lan-ota"
    sys_version = ""

    def log_message(self, fmt, *args):  # replaced by our own one-line log
        pass

    def _send(self, status, body, ctype="application/octet-stream", head=False):
        self.send_response(status)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.send_header("Connection", "close")
        self.end_headers()
        sent = 0
        ok = True
        if not head:
            try:
                self.wfile.write(body)
                sent = len(body)
            except (BrokenPipeError, ConnectionResetError):
                ok = False
        self._note(status, sent)
        return ok and not head

    def _note(self, status, nbytes):
        peer = self.client_address[0]
        path = re.sub(r"[^\x21-\x7e]", "?", self._raw_path())[:120]  # a log line never carries control bytes or an unbounded string
        rec = (peer, self.command, path, status, nbytes)
        self.server.served.append(rec)
        self.server.log("%s %s %s %s -> %d %d" % (time.strftime("%H:%M:%S"), peer, self.command, path, status, nbytes))

    def _raw_path(self):
        # BaseHTTPRequestHandler folds a leading "//" into "/" in self.path; route on the path exactly as the client sent it
        parts = self.requestline.split(" ")
        return parts[1] if len(parts) >= 3 else self.path

    def _route(self, head):
        s = self.server
        if s.allow is not None and self.client_address[0] not in s.allow:
            self._send(403, b"forbidden\n", "text/plain", head)
            return
        path = self._raw_path()
        if path == "/manifest.json":
            self._send(200, s.manifest, "application/json", head)
            return
        m = re.fullmatch(r"/firmware-(esp8266|esp32|esp32s3|esp32c3)\.bin", path)
        if m and m.group(1) in s.images:
            full = self._send(200, s.images[m.group(1)], "application/octet-stream", head)
            if full:
                s.completed.add(m.group(1))
                if s.exit_after and s.exit_after in s.completed:
                    s.done.set()
            return
        self._send(404, b"not found\n", "text/plain", head)

    def do_GET(self):
        self._route(False)

    def do_HEAD(self):
        self._route(True)

    def _no(self):
        self._send(405, b"method not allowed\n", "text/plain")

    do_POST = do_PUT = do_DELETE = do_PATCH = do_OPTIONS = _no


def make_server(bind, port, allow, manifest, images, log, exit_after=None):
    srv = Server((bind, port), Handler, manifest, images, allow, log)
    srv.exit_after = exit_after
    return srv


def serve(srv, max_seconds):
    """Run until the window ends or --exit-after-download is satisfied. Returns 'done' or 'timeout'."""
    t = threading.Thread(target=srv.serve_forever, kwargs={"poll_interval": 0.2}, daemon=True)
    t.start()
    why = "done" if srv.done.wait(max_seconds) else "timeout"
    srv.shutdown()
    srv.server_close()
    t.join(5)
    return why


# ------------------------------------------------------------------------------------------------------------------- selftest
def fetch(port, method, path, host="127.0.0.1"):
    c = http.client.HTTPConnection(host, port, timeout=5)
    c.request(method, path)
    r = c.getresponse()
    body = r.read()
    hdr = dict(r.getheaders())
    c.close()
    return r.status, hdr, body


def selftest(fixture_manifest):
    bad = 0

    def report(name, ok, detail=""):
        nonlocal bad
        print("%s selftest: %s%s" % ("PASS" if ok else "FAIL", name, "" if ok else " - " + str(detail)))
        bad += 0 if ok else 1

    def refused(fn, *a, **k):
        try:
            fn(*a, **k)
        except Refused as e:
            return str(e)
        return None

    # refusals
    for b in ("0.0.0.0", "::", "", "localhost", "192.168.0", "fe80::1"):
        report("--bind %r is refused" % b, refused(parse_bind, b) is not None)
    report("--bind 192.168.0.2 and 127.0.0.1 are accepted", refused(parse_bind, "192.168.0.2") is None and refused(parse_bind, "127.0.0.1") is None)
    for b in ("8.8.8.8", "1.1.1.1", "203.0.113.5", "11.0.0.1", "172.15.255.254", "172.32.0.1", "192.167.1.1", "192.169.0.1", "100.63.255.254", "100.128.0.1", "169.253.1.1", "126.0.0.1", "128.0.0.1"):
        report("--bind %s (a public address, just outside a private range) is refused" % b, refused(parse_bind, b) is not None)
    for b in ("10.0.0.1", "10.255.255.254", "172.16.0.1", "172.31.255.254", "192.168.0.1", "192.168.255.254", "100.64.0.1", "100.127.255.254", "169.254.1.1", "127.0.0.1"):
        report("--bind %s (private / CGNAT / link-local / loopback) is accepted" % b, refused(parse_bind, b) is None)
    report("no --allow-client is refused (and --any-client is the explicit opt-out)", refused(parse_clients, [], False) is not None and parse_clients([], True) is None)
    report("--allow-client rejects junk and 0.0.0.0", refused(parse_clients, ["nope"], False) is not None and refused(parse_clients, ["0.0.0.0"], False) is not None)
    v = "0.4.35"
    good = b"\xe9" + b"x" * 5000 + b"FRY \x00" + v.encode() + b"\x00" + b"y" * 3000
    rd = {"/p/ok.bin": good, "/p/old.bin": b"z" * 4000 + b"0.4.34", "/p/big.bin": v.encode() + b"q" * (MAX_IMAGE["esp8266"] + 1), "/p/empty.bin": b""}
    reader = lambda p: rd[p] if p in rd else (_ for _ in ()).throw(OSError("no such file"))  # noqa: E731
    report("an image without the version string is refused", refused(load_images, ["esp32=/p/old.bin"], v, True, reader) is not None)
    report("...unless the check is waived", refused(load_images, ["esp32=/p/old.bin"], v, False, reader) is None)
    rd["/p/sub.bin"] = b"\xe9" + b"x" * 400 + b"\x00" + v.encode() + b"\x00" + b"y" * 400  # same bytes as `good` for version v ...
    report("a version that is only a SUBSTRING of the embedded one is refused (0.4.3 vs 0.4.35)", refused(load_images, ["esp32=/p/sub.bin"], v[:-1], True, reader) is not None)
    rd["/p/longer.bin"] = b"\xe9" + b"x" * 400 + b"\x00" + v.encode() + b".1\x00" + b"y" * 400
    report("an image that embeds a LONGER version (0.4.35.1) is not the 0.4.35 image", refused(load_images, ["esp32=/p/longer.bin"], v, True, reader) is not None)
    rd["/p/loose.bin"] = b"\xe9" + b"x" * 400 + b"fw=" + v.encode() + b" " + b"y" * 400
    report("a version embedded without NUL delimiters is refused", refused(load_images, ["esp32=/p/loose.bin"], v, True, reader) is not None)
    report("an esp8266 image over the irom0 limit is refused", refused(load_images, ["esp8266=/p/big.bin"], v, True, reader) is not None)
    report("an empty / missing image, a bad env, a duplicate env and no image at all are refused",
           all(refused(load_images, s, v, True, reader) is not None for s in (["esp32=/p/empty.bin"], ["esp32=/p/none.bin"], ["esp9999=/p/ok.bin"], ["esp32=/p/ok.bin", "esp32=/p/ok.bin"], [])))
    for bv in ("0.4.35-rc.1", "v0.4.35", "0.4", "0.4.35.1", ""):
        report("--version %r is refused" % bv, refused(build_manifest, bv, "prod", "http://x", {"esp32": good}) is not None)
    report("--channel other than prod/test is refused", refused(build_manifest, v, "beta", "http://x", {"esp32": good}) is not None)
    report("a manifest over 4096 bytes is refused", refused(build_manifest, v, "prod", "http://x/" + "a" * 5000, {"esp32": good}) is not None)

    # live server on loopback
    imgs = load_images(["esp32=/p/ok.bin"], v, True, reader)
    fqdn_calls = []
    real_getfqdn = socket.getfqdn
    socket.getfqdn = lambda *a, **k: fqdn_calls.append(a) or "spy.invalid"
    try:
        spy_srv = make_server("127.0.0.1", 0, {"127.0.0.1"}, b"{}", imgs, lambda m: None)
        spy_name, spy_port = spy_srv.server_name, spy_srv.server_port
        spy_srv.server_close()
    finally:
        socket.getfqdn = real_getfqdn
    report("binding the server makes no name lookup (socket.getfqdn is never called) and server_name is the bind address",
           fqdn_calls == [] and spy_name == "127.0.0.1" and spy_port > 0, (fqdn_calls, spy_name, spy_port))
    ctl_calls = []
    socket.getfqdn = lambda *a, **k: ctl_calls.append(a) or "spy.invalid"
    try:
        ctl = http.server.HTTPServer(("127.0.0.1", 0), http.server.BaseHTTPRequestHandler)
        ctl.server_close()
    finally:
        socket.getfqdn = real_getfqdn
    report("control: the stock HTTPServer DOES call socket.getfqdn at bind (so the spy above can see a lookup)", len(ctl_calls) == 1, ctl_calls)
    log = []
    probe = http.server.HTTPServer(("127.0.0.1", 0), http.server.BaseHTTPRequestHandler)
    port = probe.server_address[1]
    probe.server_close()
    base = "http://127.0.0.1:%d" % port
    manifest = build_manifest(v, "prod", base, imgs)
    srv = make_server("127.0.0.1", port, {"127.0.0.1"}, manifest, imgs, log.append, exit_after="esp32")
    th = threading.Thread(target=lambda: log.append("serve->" + serve(srv, 30)), daemon=True)
    th.start()
    time.sleep(0.3)
    st, hd, body = fetch(port, "GET", "/manifest.json")
    doc = json.loads(body)
    report("GET /manifest.json: 200, Content-Length matches, JSON", st == 200 and int(hd["Content-Length"]) == len(body) and doc["firmware_version"] == v and doc["channel"] == "prod", "%s %s" % (st, hd))
    report("manifest url + sha256 describe the served image", doc["builds"]["esp32"]["url"] == base + "/firmware-esp32.bin" and doc["builds"]["esp32"]["sha256"] == hashlib.sha256(good).hexdigest()
           and set(doc["builds"]["esp32"]) == {"url", "sha256"} and set(doc) == {"firmware_version", "channel", "builds"}, str(doc))
    st, hd, body = fetch(port, "HEAD", "/manifest.json")
    report("HEAD /manifest.json: 200 with Content-Length and no body", st == 200 and int(hd["Content-Length"]) == len(manifest) and body == b"", "%s %d" % (st, len(body)))
    for p in ("/", "/manifest.json?x=1", "/../../etc/passwd", "/firmware-esp32.bin/", "/firmware-esp8266.bin", "/firmware-esp32.bin?x", "//manifest.json", "/%2e%2e/manifest.json", "/firmware-esp99.bin"):
        st, hd, body = fetch(port, "GET", p)
        report("GET %s -> 404, no content" % p, st == 404 and body == b"not found\n", "%s %r" % (st, body[:20]))
    st, hd, body = fetch(port, "POST", "/manifest.json")
    report("POST -> 405", st == 405)
    st, hd, body = fetch(port, "GET", "/firmware-esp32.bin")
    report("GET /firmware-esp32.bin: the exact image bytes, Content-Length matches", st == 200 and body == good and int(hd["Content-Length"]) == len(good), "%s %d" % (st, len(body)))
    th.join(10)
    report("--exit-after-download stops the server after a complete image download", log and log[-1] == "serve->done", str(log[-2:]))
    # log hygiene
    report("the log has peer, method, path, status, bytes and nothing else (no headers, no body)", all(re.fullmatch(r"\d\d:\d\d:\d\d 127\.0\.0\.1 (GET|HEAD|POST) \S* -> \d+ \d+", l) for l in log if not l.startswith("serve->")), str(log[:2]))

    # a peer that is not on the allow-list gets nothing
    port2 = http.server.HTTPServer(("127.0.0.1", 0), http.server.BaseHTTPRequestHandler)
    p2 = port2.server_address[1]
    port2.server_close()
    log2 = []
    srv2 = make_server("127.0.0.1", p2, {"10.9.9.9"}, build_manifest(v, "prod", "http://127.0.0.1:%d" % p2, imgs), imgs, log2.append)
    th2 = threading.Thread(target=lambda: serve(srv2, 3), daemon=True)
    th2.start()
    time.sleep(0.3)
    st1, _, b1 = fetch(p2, "GET", "/manifest.json")
    st2, _, b2 = fetch(p2, "GET", "/firmware-esp32.bin")
    report("a peer outside --allow-client gets 403 on the manifest and the image, and no payload", st1 == 403 and st2 == 403 and good[:64] not in b2 and b"firmware_version" not in b1, "%s %s" % (st1, st2))
    th2.join(10)
    report("--max-seconds ends the server by itself", not th2.is_alive())
    report("the server recorded the 403s", [r[3] for r in srv2.served] == [403, 403], str(srv2.served))

    # shape parity with the real tool
    if fixture_manifest:
        real = json.load(open(fixture_manifest, encoding="utf-8"))
        ours = json.loads(manifest)
        rb = real["builds"]["esp32"]
        report("parity: same top-level keys as tools/make_manifest.py (firmware_version, channel, builds; extras only in the real one)", set(ours) <= set(real) and {"firmware_version", "channel", "builds"} <= set(real), "%s vs %s" % (sorted(ours), sorted(real)))
        report("parity: url basename firmware-esp32.bin, sha256 64 hex, channel/version types equal", os.path.basename(rb["url"]) == os.path.basename(ours["builds"]["esp32"]["url"]) and re.fullmatch(r"[0-9a-f]{64}", rb["sha256"]) is not None
               and real["channel"] == ours["channel"] == "prod" and VERSION_RX.match(real["firmware_version"]) is not None, str(rb))
        report("parity: our build entry keys are a subset of the real one's", set(ours["builds"]["esp32"]) <= set(rb), "%s vs %s" % (sorted(ours["builds"]["esp32"]), sorted(rb)))
    else:
        print("  (shape parity with tools/make_manifest.py skipped: pass --fixture-manifest <path>)")
    print("selftest %s" % ("FAILED" if bad else "OK"))
    return 1 if bad else 0


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--selftest", action="store_true")
    ap.add_argument("--fixture-manifest", default=None)
    ap.add_argument("--bind")
    ap.add_argument("--port", type=int, default=8765)
    ap.add_argument("--allow-client", action="append", default=[])
    ap.add_argument("--any-client", action="store_true")
    ap.add_argument("--version")
    ap.add_argument("--channel", default="prod")
    ap.add_argument("--image", action="append", default=[], metavar="ENV=PATH")
    ap.add_argument("--no-version-check", action="store_true")
    ap.add_argument("--exit-after-download", default=None, metavar="ENV")
    ap.add_argument("--max-seconds", type=float, default=1800.0)
    ap.add_argument("--print-manifest", action="store_true")
    a = ap.parse_args()
    if a.selftest:
        return selftest(a.fixture_manifest)
    if not (a.bind and a.version and a.image):
        ap.error("--bind, --version and at least one --image are required (or --selftest)")
    try:
        bind = parse_bind(a.bind)
        allow = parse_clients(a.allow_client, a.any_client)
        images = load_images(a.image, a.version, not a.no_version_check)
        if a.exit_after_download and a.exit_after_download not in images:
            raise Refused("--exit-after-download %s: that env is not among the --image arguments" % a.exit_after_download)
        base = "http://%s:%d" % (bind, a.port)
        manifest = build_manifest(a.version, a.channel, base, images)
    except Refused as e:
        print("REFUSED: %s" % e)
        return 2
    if a.print_manifest:
        sys.stdout.write(manifest.decode("ascii"))
        return 0
    if allow is None:
        print("WARNING: --any-client: every peer that can reach %s is served" % bind)
    try:
        srv = make_server(bind, a.port, allow, manifest, images, lambda m: print(m, flush=True), a.exit_after_download)
    except OSError as e:
        print("REFUSED: cannot bind %s:%d: %s" % (bind, a.port, e))
        return 2
    print("serving %s/manifest.json (%d image(s): %s) to %s for up to %.0f s" % (base, len(images), ", ".join("%s sha256=%s" % (k, hashlib.sha256(v).hexdigest()[:12]) for k, v in sorted(images.items())),
                                                                             "any peer" if allow is None else ", ".join(sorted(allow)), a.max_seconds), flush=True)
    why = serve(srv, a.max_seconds)
    print("stopped (%s); requests served: %d, completed image downloads: %s" % (why, len(srv.served), ", ".join(sorted(srv.completed)) or "none"))
    return 0


if __name__ == "__main__":
    sys.exit(main())
