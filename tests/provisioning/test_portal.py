import io
import json
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch

from provisioning.config import Config, install_identity, ssid
from provisioning.controller import State
from provisioning.daemon import credentials, portal_request
from provisioning.install import wpa_qr
from provisioning.network import scan_security
from provisioning.web import PortalHandler


class MemoryHandler(PortalHandler):
    def __init__(self, request, server):
        self.input = io.BytesIO(request)
        self.output = io.BytesIO()
        super().__init__(None, ("10.42.0.20", 1234), server)

    def setup(self):
        self.rfile = self.input
        self.wfile = self.output

    def finish(self):
        pass


class PortalTests(unittest.TestCase):
    def request(self, path, data=None, *, host="10.42.0.1", origin="http://10.42.0.1", code=200):
        body = json.dumps(data).encode() if data else b"{}"
        server = SimpleNamespace(host="10.42.0.1", origin="http://10.42.0.1",
                                 authorize=lambda *_args, **_kwargs: code)
        method = "GET" if data is None else "POST"
        req = (f"{method} {path} HTTP/1.0\r\nHost: {host}\r\nOrigin: {origin}\r\n"
               f"Content-Type: application/json\r\nContent-Length: {len(body)}\r\n"
               "X-Radio-CSRF: valid\r\nCookie: radio_session=valid\r\n\r\n").encode()
        return MemoryHandler(req + body, server).output.getvalue()

    def test_http_response_is_flushed_before_apply(self):
        commands = []

        def call(data):
            commands.append(data["action"])
            if data["action"] == "reserve":
                return {"token": "x"}
            self.assertEqual(commands, ["reserve", "apply"])
            return {"ok": True}

        replies = []
        original = PortalHandler.json_reply

        def reply(handler, code, payload, *args):
            replies.append((commands[:], code))
            return original(handler, code, payload, *args)

        with patch("provisioning.web.ipc", side_effect=call), patch.object(PortalHandler, "json_reply", reply):
            response = self.request("/api/connect", {"password": "never-echo"})
        self.assertEqual(replies, [(["reserve"], 202)])
        self.assertEqual(commands, ["reserve", "apply"])
        self.assertIn(b"202 Accepted", response)
        self.assertNotIn(b"never-echo", response)
        self.assertNotIn(b'"ok"', response)

    def test_cross_origin_and_dns_rebinding_blocked(self):
        with patch("provisioning.web.ipc") as ipc:
            self.assertIn(b"403 Forbidden", self.request("/api/forget", {"id": "x"}, origin="http://evil"))
            self.assertIn(b"403 Forbidden", self.request("/api/forget", {"id": "x"}, host="other"))
            self.assertIn(b"403 Forbidden", self.request("/api/status", host="other"))
            ipc.assert_not_called()

    def test_poweroff_replies_before_shutdown_and_only_works_in_setup_mode(self):
        controller = SimpleNamespace(state=State.SETUP_MODE, pending=None)
        calls = []
        replies = []
        original = PortalHandler.json_reply

        def call(data):
            calls.append(data["action"])
            result, followup = portal_request(controller, data)
            if followup:
                followup()
            return result

        def reply(handler, code, payload, *args):
            replies.append((calls[:], code))
            return original(handler, code, payload, *args)

        with patch("provisioning.web.ipc", side_effect=call), \
                patch.object(PortalHandler, "json_reply", reply), \
                patch("provisioning.daemon.subprocess.run", return_value=SimpleNamespace(returncode=0)) as run:
            self.assertIn(b"403 Forbidden", self.request("/api/poweroff", {}, origin="http://other"))
            run.assert_not_called()
            self.assertIn(b"202 Accepted", self.request("/api/poweroff", {}))
            self.assertEqual(replies[-1], (["poweroff-check"], 202))
            run.assert_called_once_with(["/usr/bin/systemctl", "--no-block", "poweroff"], check=False)
            for state, pending in [(State.CONNECTED, None), (State.SETUP_MODE, "pending")]:
                controller.state = state
                controller.pending = pending
                self.assertIn(b"409 Conflict", self.request("/api/poweroff", {}))
            self.assertEqual(run.call_count, 1)

    def test_bad_token_and_repeat_requests_blocked(self):
        with patch("provisioning.web.ipc") as ipc:
            self.assertIn(b"403 Forbidden", self.request("/api/connect", {"ssid": "a"}, code=403))
            self.assertIn(b"429 Too Many Requests", self.request("/api/connect", {"ssid": "a"}, code=429))
            ipc.assert_not_called()

    def test_captive_probe_only_redirects_to_ap(self):
        response = self.request("/generate_204", host="connectivitycheck.gstatic.com")
        self.assertIn(b"302 Found", response)
        self.assertIn(b"Location: http://10.42.0.1/", response)
        self.assertIn(b"404 Not Found", self.request("/unknown"))

    def test_credentials_validate_utf8_bytes_and_accept_literal_metacharacters(self):
        details = {"ssid": "와이파이", "password": "pass$();word", "security": "wpa-psk", "hidden": False}
        self.assertEqual(credentials(details), details)
        for invalid in ({**details, "ssid": "한" * 11}, {**details, "ssid": "x\x00"},
                        {**details, "password": "bad"}, {**details, "security": "enterprise"},
                        {**details, "hidden": "yes"}, {**details, "security": ["open"]}):
            with self.subTest(invalid=invalid), self.assertRaises(ValueError):
                credentials(invalid)

    def test_device_identity_persists_and_qr_escapes_reserved_characters(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "device.json"
            one = install_identity(path)
            self.assertEqual(one, install_identity(path))
            self.assertEqual(path.stat().st_mode & 0o777, 0o600)
            self.assertNotEqual(one, install_identity(Path(tmp) / "other.json"))
            self.assertTrue(ssid(Config(), one).startswith("Radio-Setup-"))
        self.assertEqual(wpa_qr("a;b", "x:y"), "WIFI:T:WPA;S:a\\;b;P:x\\:y;;")

    def test_scan_security_distinguishes_open_unsupported_and_supported(self):
        self.assertEqual(scan_security(0, 0, 0), "open")
        self.assertEqual(scan_security(1, 0, 0), "unsupported")
        self.assertEqual(scan_security(1, 0, 0x500), "wpa-psk")
        self.assertEqual(scan_security(1, 0, 0x400), "sae")
        self.assertEqual(scan_security(1, 0, 0x800), "owe")


if __name__ == "__main__":
    unittest.main()
