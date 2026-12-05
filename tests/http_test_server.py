#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Misbehaving HTTP/1.1 server for tests/test_http.c (localhost only).

Each path exercises one case. Connections are persistent unless the case
says otherwise; /stats reports how many TCP connections were accepted, so
the test can tell whether keep-alive reused one.
"""
import gzip, socket, socketserver, sys, threading, time, zlib

PAGE = b"<html><head><title>T</title></head><body><p>" + b"PocketFox " * 2000 + b"</p></body></html>"
connections = 0
lock = threading.Lock()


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
            path = line.split()[1].decode()
            self.cookie = ""
            while True:
                h = f.readline()
                if h in (b"\r\n", b"\n", b""):
                    break
                if h.lower().startswith(b"cookie:"):
                    self.cookie = h[7:].strip().decode()
            if not self.answer(path):
                return

    def send(self, data):
        self.request.sendall(data)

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
