#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Misbehaving HTTP/1.1 server for tests/test_http.c (localhost only).

Each path exercises one case. Connections are persistent unless the case
says otherwise; /stats reports how many TCP connections were accepted, so
the test can tell whether keep-alive reused one.
"""
import gzip, socket, socketserver, sys, threading, time, zlib

# Download body: 3 MB of a pattern the test can check (byte i = i % 251).
DL = bytes(i % 251 for i in range(3 * 1024 * 1024))
PAGE = b"<html><head><title>T</title></head><body><p>" + b"PocketFox " * 2000 + b"</p></body></html>"
connections = 0
lock = threading.Lock()
# Resume routes: what the last request to each saw ("range|if-range|status"),
# how many times each was asked, and whether /r/drop has dropped yet.
seen = {}
hits = {}
dropped = False
LASTMOD = "Tue, 01 Dec 2026 10:00:00 GMT"


def resp(status, headers, body=b""):
    head = "HTTP/1.1 %s\r\n" % status + "".join("%s: %s\r\n" % h for h in headers) + "\r\n"
    return head.encode() + body


def chunked(data, size=1000):
    out = b""
    for i in range(0, len(data), size):
        part = data[i:i + size]
        out += b"%x;ext=1\r\n" % len(part) + part + b"\r\n"
    return out + b"0\r\nX-Trailer: yes\r\n\r\n"


class H(socketserver.BaseRequestHandler):
    def handle(self):
        global connections
        with lock:
            connections += 1
        f = self.request.makefile("rb")
        while True:
            line = f.readline()
            if not line:
                return
            self.method, path = line.split()[0].decode(), line.split()[1].decode()
            self.cookie = ""
            self.hdr = {}
            while True:
                h = f.readline()
                if h in (b"\r\n", b"\n", b""):
                    break
                k, _, v = h.decode().partition(":")
                self.hdr[k.strip().lower()] = v.strip()
                if h.lower().startswith(b"cookie:"):
                    self.cookie = h[7:].strip().decode()
            self.body = f.read(int(self.hdr.get("content-length", "0")))
            if not self.answer(path):
                return

    def send(self, data):
        self.request.sendall(data)

    def paced(self, head, body):
        """Body in 64 KB pieces 10 ms apart, so a client can stop mid-way."""
        self.send(head)
        for i in range(0, len(body), 65536):
            self.send(body[i:i + 65536])
            time.sleep(0.01)

    def ranged(self, route, etag=None, lastmod=None, honor=True, badstart=False, drop=False):
        """Serve DL, honouring Range (and If-Range) like a real server."""
        global dropped
        rng, ifr = self.hdr.get("range", ""), self.hdr.get("if-range", "")
        hits[route] = hits.get(route, 0) + 1
        hv = []
        if etag:
            hv.append(("ETag", etag))
        if lastmod:
            hv.append(("Last-Modified", lastmod))
        valid = not ifr or ifr == etag or ifr == lastmod
        if honor and rng.startswith("bytes=") and valid:
            start = int(rng[6:].split("-")[0])
            if start >= len(DL):
                seen[route] = "%s|%s|416" % (rng, ifr)
                self.send(resp("416 Range Not Satisfiable",
                               hv + [("Content-Range", "bytes */%d" % len(DL)), ("Content-Length", 0)]))
                return True
            if badstart:
                start += 1
            seen[route] = "%s|%s|206" % (rng, ifr)
            body = DL[start:]
            self.paced(resp("206 Partial Content", hv + [
                ("Content-Range", "bytes %d-%d/%d" % (start, len(DL) - 1, len(DL))),
                ("Content-Length", len(body))]), body)
            return True
        seen[route] = "%s|%s|200" % (rng, ifr)
        if drop and not dropped:
            # Cut the connection 1 MB into the body (once).
            dropped = True
            self.send(resp("200 OK", hv + [("Content-Length", len(DL))], DL[:1024 * 1024]))
            self.request.shutdown(socket.SHUT_RDWR)
            return False
        try:
            self.paced(resp("200 OK", hv + [("Content-Length", len(DL))]), DL)
        except OSError:
            return False
        return True

    def answer(self, path):
        s = self.send
        if path == "/cl":
            s(resp("200 OK", [("Content-Type", "text/html"), ("Content-Length", len(PAGE))], PAGE))
        elif path == "/chunked":
            s(resp("200 OK", [("Transfer-Encoding", "chunked")], chunked(PAGE)))
        elif path == "/gzip":
            s(resp("200 OK", [("Content-Encoding", "gzip"), ("Transfer-Encoding", "chunked")],
                   chunked(gzip.compress(PAGE))))
        elif path == "/deflate-zlib":
            z = zlib.compress(PAGE)
            s(resp("200 OK", [("Content-Encoding", "deflate"), ("Content-Length", len(z))], z))
        elif path == "/deflate-raw":
            c = zlib.compressobj(wbits=-15)
            z = c.compress(PAGE) + c.flush()
            s(resp("200 OK", [("Content-Encoding", "deflate"), ("Content-Length", len(z))], z))
        elif path == "/close":
            s(resp("200 OK", [("Content-Type", "text/html")], PAGE))
            return False
        elif path == "/big":
            n = 10 * 1024 * 1024
            s(resp("200 OK", [("Content-Length", n)]))
            try:
                for _ in range(n // 65536):
                    s(b"a" * 65536)
            except OSError:
                pass
            return False
        elif path == "/bomb":
            z = gzip.compress(b"\0" * (64 * 1024 * 1024), 9)
            s(resp("200 OK", [("Content-Encoding", "gzip"), ("Content-Length", len(z))], z))
        elif path == "/bad-gzip":
            s(resp("200 OK", [("Content-Encoding", "gzip"), ("Content-Length", 9)], b"not gzip!"))
        elif path == "/slow":
            s(resp("200 OK", [("Content-Length", 100)], b"x"))
            time.sleep(10)
            return False
        elif path == "/redir":
            s(resp("302 Found", [("Location", "cl?from=redir"), ("Content-Length", 0)]))
        elif path.startswith("/cl?"):
            s(resp("200 OK", [("Content-Length", len(PAGE))], PAGE))
        elif path == "/continue":
            s(b"HTTP/1.1 100 Continue\r\n\r\n" +
              resp("200 OK", [("Content-Length", 5)], b"hello"))
        elif path == "/hugechunk":
            s(resp("200 OK", [("Transfer-Encoding", "chunked")], b"ffffffffffffffff\r\nabc"))
            return False
        elif path == "/stale":
            # Answers as keep-alive, then drops the connection: the client
            # must notice on its next request and retry on a new one.
            s(resp("200 OK", [("Content-Length", 2)], b"ok"))
            time.sleep(0.2)
            self.request.shutdown(socket.SHUT_RDWR)
            return False
        elif path == "/close-header":
            s(resp("200 OK", [("Content-Length", 2), ("Connection", "close")], b"ok"))
            return False
        elif path == "/204":
            s(resp("204 No Content", []))
        elif path == "/setcookie-redir":
            s(resp("302 Found", [("Location", "/echo-cookie"), ("Set-Cookie", "a=1; Path=/"),
                                 ("Set-Cookie", "b=2; Path=/; Max-Age=60"), ("Content-Length", 0)]))
        elif path == "/echo-cookie":
            body = self.cookie.encode()
            s(resp("200 OK", [("Content-Length", len(body))], body))
        elif path == "/post-echo":
            # "METHOD|Content-Type|body"
            body = ("%s|%s|" % (self.method, self.hdr.get("content-type", ""))).encode() + self.body
            s(resp("200 OK", [("Content-Type", "text/plain"), ("Content-Length", len(body))], body))
        elif path == "/post-303":
            s(resp("303 See Other", [("Location", "/post-echo"), ("Content-Length", 0)]))
        elif path == "/post-302":
            s(resp("302 Found", [("Location", "/post-echo"), ("Content-Length", 0)]))
        elif path == "/post-307":
            s(resp("307 Temporary Redirect", [("Location", "/post-echo"), ("Content-Length", 0)]))
        elif path == "/post-setcookie":
            s(resp("200 OK", [("Set-Cookie", "posted=yes; Path=/"), ("Content-Length", 2)], b"ok"))
        elif path == "/zip":
            # Big non-page body: a PF_FETCH_PAGE client must not read it.
            n = 3 * 1024 * 1024
            try:
                s(resp("200 OK", [("Content-Type", "application/zip"), ("Content-Length", n)]))
                for _ in range(n // 65536):
                    s(b"PK" * 32768)
            except OSError:
                pass
            return False
        elif path == "/attach-html":
            s(resp("200 OK", [("Content-Type", "text/html; charset=utf-8"),
                              ("Content-Disposition", 'attachment; filename="page.html"'),
                              ("Content-Length", len(PAGE))], PAGE))
        elif path == "/json":
            body = b'{"a":1}'
            s(resp("200 OK", [("Content-Type", "Application/JSON; charset=utf-8"),
                              ("Content-Length", len(body))], body))
        elif path == "/dl-cl":
            s(resp("200 OK", [("Content-Type", "application/octet-stream"),
                              ("Content-Length", len(DL))], DL))
        elif path == "/dl-chunked":
            out = b""
            i, sizes = 0, [1, 4096, 70000, 333, 65536]
            while i < len(DL):
                part = DL[i:i + sizes[(i // 7) % len(sizes)]]
                out += b"%x\r\n" % len(part) + part + b"\r\n"
                i += len(part)
            s(resp("200 OK", [("Transfer-Encoding", "chunked")], out + b"0\r\n\r\n"))
        elif path == "/dl-redir":
            junk = b"<html>moved</html>"
            s(resp("302 Found", [("Location", "/dl-cl"), ("Content-Length", len(junk))], junk))
        elif path == "/dl-gzip":
            # Compresses if the client allows it; a download must ask for identity.
            if "gzip" in self.hdr.get("accept-encoding", ""):
                z = gzip.compress(DL[:100000])
                s(resp("200 OK", [("Content-Encoding", "gzip"), ("Content-Length", len(z))], z))
            else:
                s(resp("200 OK", [("Content-Length", 100000)], DL[:100000]))
        elif path == "/dl-slow":
            try:
                s(resp("200 OK", [("Content-Length", len(DL))], DL[:200000]))
                time.sleep(10)
            except OSError:
                pass
            return False
        elif path == "/r/etag":
            return self.ranged("etag", etag='"v1"', lastmod=LASTMOD)
        elif path == "/r/lastmod":        # weak ETag: If-Range must use Last-Modified
            return self.ranged("lastmod", etag='W/"weak"', lastmod=LASTMOD)
        elif path == "/r/novalid":        # no validators at all
            return self.ranged("novalid")
        elif path == "/r/norange":        # ignores Range
            return self.ranged("norange", etag='"n1"', honor=False)
        elif path == "/r/changing":       # a new ETag on every request
            return self.ranged("changing", etag='"c%d"' % (hits.get("changing", 0) + 1))
        elif path == "/r/badstart":       # 206 starting one byte late
            return self.ranged("badstart", etag='"b1"', badstart=True)
        elif path == "/r/drop":           # drops the first connection mid-body
            return self.ranged("drop", etag='"d1"', drop=True)
        elif path.startswith("/seen/"):
            r = path[6:]
            body = ("%s|%d" % (seen.get(r, ""), hits.get(r, 0))).encode()
            s(resp("200 OK", [("Content-Length", len(body))], body))
        elif path == "/dl-trickle":
            # 2 MB, 64 KB every 50 ms (about 1.6 s)
            n = 2 * 1024 * 1024
            try:
                s(resp("200 OK", [("Content-Length", n)]))
                for i in range(0, n, 65536):
                    s(DL[i:i + 65536])
                    time.sleep(0.05)
            except OSError:
                return False
        elif path == "/stats":
            body = str(connections).encode()
            s(resp("200 OK", [("Content-Length", len(body))], body))
        else:
            s(resp("404 Not Found", [("Content-Length", 0)]))
        return True


class Server(socketserver.ThreadingTCPServer):
    allow_reuse_address = True
    daemon_threads = True


if __name__ == "__main__":
    srv = Server(("127.0.0.1", int(sys.argv[1])), H)
    srv.serve_forever()
