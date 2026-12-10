"""Unprivileged mobile web server, listening only on a systemd-provided AP socket."""
import hmac
import json
import os
import secrets
import socket
import time
from http.cookies import CookieError, SimpleCookie
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from ipaddress import ip_address, ip_interface
from pathlib import Path
from threading import BoundedSemaphore, Lock
from urllib.parse import urlsplit

from .config import Config, RUN

ASSETS = Path(__file__).with_name("web")
PROBES = {"/generate_204", "/gen_204", "/hotspot-detect.html", "/library/test/success.html",
          "/connecttest.txt", "/ncsi.txt", "/canonical.html", "/success.txt"}
MAX_POST = 2048


def ipc(message):
    with socket.socket(socket.AF_UNIX) as channel:
        channel.settimeout(8)
        channel.connect(str(RUN / "portal.sock"))
        channel.sendall(json.dumps(message, ensure_ascii=True).encode() + b"\n")
        with channel.makefile("rb") as response:
            return json.loads(response.readline(100_000))


class PortalServer(ThreadingHTTPServer):
    daemon_threads = True
    request_queue_size = 12

    def __init__(self, fd, config):
        super().__init__((config.ip, 80), PortalHandler, bind_and_activate=False)
        self.socket.close()
        self.socket = socket.socket(fileno=fd)
        self.network = ip_interface(config.address).network
        self.host = config.ip
        self.origin = "http://" + config.ip
        self.sessions = {}
        self.lock = Lock()
        self.slots = BoundedSemaphore(12)

    def verify_request(self, request, client_address):
        return ip_address(client_address[0]) in self.network

    def process_request(self, request, client_address):
        if not self.slots.acquire(blocking=False):
            self.shutdown_request(request)
            return
        super().process_request(request, client_address)

    def process_request_thread(self, request, client_address):
        try:
            super().process_request_thread(request, client_address)
        finally:
            self.slots.release()

    def session(self):
        now = time.monotonic()
        with self.lock:
            self.sessions = {key: value for key, value in self.sessions.items()
                             if value[1] > now}
            if len(self.sessions) >= 64:
                self.sessions.pop(next(iter(self.sessions)))
            key, csrf = secrets.token_urlsafe(24), secrets.token_urlsafe(24)
            self.sessions[key] = [csrf, now + 900, 0]
            return key, csrf

    def authorize(self, key, token, limit=True):
        with self.lock:
            session = self.sessions.get(key)
            now = time.monotonic()
            if (not session or session[1] <= now or not token.isascii()
                    or not hmac.compare_digest(session[0], token)):
                return 403
            if limit and now - session[2] < 1.2:
                return 429
            if limit:
                session[2] = now
            return 200


class PortalHandler(BaseHTTPRequestHandler):
    def setup(self):
        self.request.settimeout(4)
        super().setup()

    def log_message(self, *_):
        # Neither URLs nor bodies enter journald.
        pass

    def reply(self, code, body=b"", mime="text/plain; charset=utf-8", headers=()):
        self.send_response(code)
        self.send_header("Content-Type", mime)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.send_header("X-Content-Type-Options", "nosniff")
        self.send_header("Referrer-Policy", "no-referrer")
        self.send_header("Content-Security-Policy",
                         "default-src 'self'; object-src 'none'; base-uri 'none'; frame-ancestors 'none'")
        for header, value in headers:
            self.send_header(header, value)
        self.end_headers()
        self.wfile.write(body)
        self.wfile.flush()

    def json_reply(self, code, obj, headers=()):
        self.reply(code, json.dumps(obj, ensure_ascii=True).encode(), "application/json", headers)

    def local_host(self):
        return self.headers.get("Host") in (self.server.host, self.server.host + ":80")

    def do_GET(self):
        path = urlsplit(self.path).path
        if path in PROBES:
            self.reply(302, headers=(("Location", self.server.origin + "/"),))
        elif not self.local_host():
            self.reply(403)
        elif path in ("/", "/app.js", "/style.css"):
            file, mime = {
                "/": ("index.html", "text/html; charset=utf-8"),
                "/app.js": ("app.js", "text/javascript; charset=utf-8"),
                "/style.css": ("style.css", "text/css; charset=utf-8"),
            }[path]
            self.reply(200, (ASSETS / file).read_bytes(), mime)
        elif path == "/api/session":
            key, csrf = self.server.session()
            self.json_reply(200, {"csrf": csrf}, (
                ("Set-Cookie", f"radio_session={key}; Path=/; HttpOnly; SameSite=Strict"),
            ))
        elif path == "/api/status":
            try:
                self.json_reply(200, ipc({"action": "status"}))
            except (OSError, ValueError):
                self.json_reply(503, {"error": "unavailable"})
        else:
            self.reply(404)

    def do_POST(self):
        if (not self.local_host() or self.headers.get("Origin") != self.server.origin
                or self.headers.get_content_type() != "application/json"):
            self.json_reply(403, {"error": "forbidden"})
            return
        try:
            cookie = SimpleCookie(self.headers.get("Cookie", ""))
            session = cookie["radio_session"].value
        except (CookieError, KeyError):
            self.json_reply(403, {"error": "forbidden"})
            return
        token = self.headers.get("X-Radio-CSRF", "")
        code = self.server.authorize(session, token, limit=self.path != "/api/heartbeat")
        if code != 200:
            self.json_reply(code, {"error": "busy" if code == 429 else "forbidden"})
            return
        try:
            if self.headers.get("Transfer-Encoding") or len(self.headers.get_all("Content-Length", ())) != 1:
                raise ValueError
            length = int(self.headers["Content-Length"])
            if not 0 < length <= MAX_POST:
                raise ValueError
            data = json.loads(self.rfile.read(length))
            if not isinstance(data, dict):
                raise ValueError
        except (ValueError, OSError):
            self.json_reply(400, {"error": "invalid"})
            return

        try:
            if self.path == "/api/connect":
                result = ipc({**data, "action": "reserve"})
                if "token" in result:
                    self.json_reply(202, {"pending": True})
                    # HTTP response has been flushed before asking the daemon to tear down the AP.
                    ipc({"action": "apply", "token": result["token"]})
                else:
                    self.json_reply(409, result)
            elif self.path in ("/api/cancel", "/api/poweroff"):
                action = self.path.removeprefix("/api/")
                result = ipc({"action": action + "-check"})
                if result.get("ok"):
                    self.json_reply(202, {"pending": True})
                    ipc({"action": action})
                else:
                    self.json_reply(409, result)
            elif self.path == "/api/forget":
                result = ipc({"id": data.get("id"), "action": "forget"})
                self.json_reply(200 if result.get("ok") else 409, result)
            elif self.path == "/api/heartbeat":
                self.json_reply(200, ipc({"action": "heartbeat"}))
            else:
                self.reply(404)
        except (OSError, ValueError):
            self.close_connection = True

    def handle_expect_100(self):
        self.reply(417)
        return False


def main():
    if int(os.environ.get("LISTEN_PID", "0")) != os.getpid() or os.environ.get("LISTEN_FDS") != "1":
        raise SystemExit("the portal requires its systemd socket")
    with PortalServer(3, Config.load()) as server:
        server.serve_forever()


if __name__ == "__main__":
    main()
