#!/usr/bin/env python3
"""Forward the phone's apk requests to the Alpine CDN.

The phone reaches the host directly (10.0.0.1 on the USB Ethernet link), but
the host has no NAT for it and the workstation's sudo needs a password. So
instead of routing, this listens on 10.0.0.1:8000 and streams each request to
https://cdn.alpinelinux.org, letting apk on the phone talk to the real repos:

    apk --repository http://10.0.0.1:8000/v3.25/main add <pkg>

Only GET/HEAD are allowed and only cdn.alpinelinux.org is fetched.
"""

import http.server
import sys
import urllib.request

UPSTREAM = "https://cdn.alpinelinux.org"


class Proxy(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        self._forward("GET")

    def do_HEAD(self):
        self._forward("HEAD")

    def _forward(self, method):
        request = urllib.request.Request(UPSTREAM + self.path, method=method)
        try:
            with urllib.request.urlopen(request, timeout=30) as answer:
                body = answer.read() if method == "GET" else b""
                self.send_response(answer.status)
                for name in ("Content-Type", "Content-Length", "Last-Modified", "ETag"):
                    value = answer.headers.get(name)
                    if value:
                        self.send_header(name, value)
                self.end_headers()
                if body:
                    self.wfile.write(body)
        except urllib.error.HTTPError as error:
            self.send_error(error.code, error.reason)
        except Exception as error:  # report the reason on the phone's console
            sys.stderr.write(f"{method} {self.path}: {error}\n")
            self.send_error(502, str(error))

    def log_message(self, pattern, *args):
        sys.stderr.write("%s %s\n" % (self.address_string(), pattern % args))


if __name__ == "__main__":
    port = int(sys.argv[1]) if len(sys.argv) > 1 else 8000
    server = http.server.ThreadingHTTPServer(("10.0.0.1", port), Proxy)
    print(f"apk proxy on http://10.0.0.1:{port} -> {UPSTREAM}", flush=True)
    server.serve_forever()
