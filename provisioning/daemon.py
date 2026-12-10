"""Single owner of Wi-Fi transitions and hardware status."""
import grp
import json
import logging
import os
import re
import select
import signal
import socket
import subprocess
import time
import uuid
from pathlib import Path

from .config import Config, RUN, atomic_write, load_identity
from .controller import Controller, NetworkError, State
from .network import NetworkManager

LOG = logging.getLogger(__name__)
MAX_MESSAGE = 8192
LED_PATTERNS = {
    State.BOOTING: (5, 5),
    State.CONNECTING: (2, 2),
    State.SETUP_MODE: (2, 2, 2, 10),
    State.CONNECTED: (1,),
    State.RECONNECTING: (1, 1, 1, 7),
    State.PROVISIONING: (2, 2),
    State.OFFLINE: (6, 2, 1, 7),
    State.ERROR: (1, 3),
    State.RESETTING: (1, 1),
}


def credentials(data):
    name, password = data.get("ssid"), data.get("password", "")
    security, hidden = data.get("security"), data.get("hidden", False)
    if (not isinstance(name, str) or not 1 <= len(name.encode("utf-8")) <= 32
            or not name.strip() or any(ord(char) < 32 or ord(char) == 127 for char in name)):
        raise ValueError("invalid SSID")
    if not isinstance(hidden, bool) or not isinstance(password, str):
        raise ValueError("invalid credentials")
    if security == "wpa-psk":
        if not (password.isascii() and password.isprintable() and
                (8 <= len(password) <= 63 or re.fullmatch(r"[0-9a-fA-F]{64}", password))):
            raise ValueError("invalid WPA password")
    elif security == "sae":
        if not (1 <= len(password.encode("utf-8")) <= 63 and password.isprintable()):
            raise ValueError("invalid SAE password")
    elif security not in ("open", "owe") or password:
        raise ValueError("unsupported security")
    return {"ssid": name, "password": password, "security": security, "hidden": hidden}


def unix_socket(name, group, kind):
    path = RUN / name
    path.unlink(missing_ok=True)
    local = socket.socket(socket.AF_UNIX, kind)
    local.bind(str(path))
    os.chown(path, 0, grp.getgrnam(group).gr_gid)
    path.chmod(0o660)
    local.setblocking(False)
    return local


class Display:
    def __init__(self, led):
        self.state = None
        self.warning = False
        self.level = None
        self.started = 0
        self.led = Path("/sys/class/leds") / led if led else None
        if self.led:
            try:
                (self.led / "trigger").write_text("none\n")
                self.maximum = int((self.led / "max_brightness").read_text())
            except (OSError, ValueError):
                LOG.warning("configured status LED unavailable; LCD remains available")
                self.led = None

    def publish(self, state, warning):
        if (self.state, self.warning) == (state, warning):
            return
        self.state, self.warning = state, warning
        self.started = time.monotonic()
        atomic_write(RUN / "state", ("RESET_WARNING" if warning else state.value) + "\n", 0o644)

    def update(self):
        if not self.led:
            return
        pattern = LED_PATTERNS[State.RESETTING if self.warning else self.state]
        position = int((time.monotonic() - self.started) * 10) % sum(pattern)
        for index, duration in enumerate(pattern):
            if position < duration:
                break
            position -= duration
        level = self.maximum if index % 2 == 0 else 0
        if level == self.level:
            return
        try:
            (self.led / "brightness").write_text(f"{level}\n")
            self.level = level
        except OSError:
            LOG.warning("status LED stopped responding")
            self.led = None

    def clear(self):
        if self.led:
            try:
                (self.led / "brightness").write_text("0\n")
            except OSError:
                LOG.warning("could not clear status LED")


def poweroff_radio():
    LOG.info("poweroff requested by the Wi-Fi setup page")
    result = subprocess.run(["/usr/bin/systemctl", "--no-block", "poweroff"], check=False)
    if result.returncode:
        LOG.error("poweroff request failed with exit status %d", result.returncode)


def portal_request(controller, data):
    if controller.state != State.SETUP_MODE:
        return {"error": "unavailable"}, None
    action = data.get("action")
    if action == "status":
        controller.last_activity = controller.clock()
        profiles = [{"id": profile.uuid, "ssid": profile.ssid}
                    for profile in controller.network.profiles()]
        return {"networks": controller.network.scan(), "profiles": profiles,
                "last_error": controller.error, "can_cancel": controller.can_cancel()}, None
    if action == "heartbeat":
        controller.last_view = controller.clock()
        return {"ok": True}, None
    if action == "reserve":
        settings = credentials(data)
        token = str(uuid.uuid4())
        if controller.reserve(token, settings):
            return {"token": token}, None
        return {"error": "busy"}, None
    if action == "apply":
        token = data.get("token")
        return {"ok": True}, lambda: controller.apply(token)
    if action in ("cancel-check", "cancel"):
        if controller.pending or not controller.can_cancel():
            return {"error": "busy"}, None
        return {"ok": True}, controller.cancel if action == "cancel" else None
    if action in ("poweroff-check", "poweroff"):
        if controller.pending:
            return {"error": "busy"}, None
        return {"ok": True}, poweroff_radio if action == "poweroff" else None
    if action == "forget":
        controller.last_activity = controller.clock()
        if controller.pending:
            return {"error": "busy"}, None
        deleted = controller.network.remove_profile(data.get("id"))
        return ({"ok": True} if deleted else {"error": "profile-missing"}), None
    return {"error": "invalid"}, None


def serve_ipc(listener, controller):
    client, _ = listener.accept()
    followup = None
    with client:
        client.settimeout(0.4)
        try:
            with client.makefile("rb") as handle:
                raw = handle.readline(MAX_MESSAGE + 1)
            if not raw.endswith(b"\n") or len(raw) > MAX_MESSAGE:
                return
            data = json.loads(raw)
            if not isinstance(data, dict):
                return
            try:
                result, followup = portal_request(controller, data)
            except ValueError:
                result = {"error": "invalid"}
            client.sendall(json.dumps(result, ensure_ascii=True).encode() + b"\n")
        except (OSError, ValueError):
            return
    if followup:
        followup()


def main():
    from gi.repository import GLib

    logging.basicConfig(level=logging.INFO, format="%(message)s")
    config = Config.load()
    identity = load_identity()
    running = True

    def halt(*_):
        nonlocal running
        running = False

    signal.signal(signal.SIGTERM, halt)
    signal.signal(signal.SIGINT, halt)
    marker = RUN / "setup-mode"
    reset_marker = Path("/var/lib/internet-radio/reset-pending")
    restore = ("reset" if reset_marker.exists() else
               marker.read_text().strip() if marker.exists() else None)
    if restore not in {"manual", "auto", "reset"}:
        restore = None

    def remember(mode):
        if mode == "reset":
            atomic_write(reset_marker, "reset\n")
        if mode:
            atomic_write(marker, mode + "\n")
        else:
            marker.unlink(missing_ok=True)
        if mode != "reset":
            reset_marker.unlink(missing_ok=True)

    display = Display(config.led)
    network = NetworkManager(config, identity, lambda: setattr(controller, "dirty", True))
    controller = Controller(network, config, display.publish, remember, restore_mode=restore)
    portal = unix_socket("portal.sock", "radio-portal", socket.SOCK_STREAM)
    button = unix_socket("button.sock", "internet-radio", socket.SOCK_DGRAM)
    portal.listen(8)
    context = GLib.MainContext.default()
    next_poll = 0
    with portal, button:
        while running:
            for _ in range(32):
                if not context.pending():
                    break
                context.iteration(False)
            try:
                readable, _, _ = select.select([portal, button], [], [], 0.1)
                if button in readable:
                    value = button.recv(8)
                    if value in (b"B", b"H", b"W", b"R"):
                        controller.button(value.decode("ascii"))
                if portal in readable:
                    serve_ipc(portal, controller)
                now = time.monotonic()
                if now >= next_poll or (controller.dirty and controller.state != State.ERROR):
                    try:
                        controller.step()
                    finally:
                        next_poll = time.monotonic() + config.poll_seconds
                display.update()
            except NetworkError as error:
                controller.recover(error)
                next_poll = time.monotonic() + config.poll_seconds
    display.clear()


if __name__ == "__main__":
    main()
