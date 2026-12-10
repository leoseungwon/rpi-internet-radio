"""Shared settings and device identity for the installed product."""
import hashlib
import ipaddress
import json
import os
import re
import secrets
import tempfile
from dataclasses import dataclass, field
from pathlib import Path

CONFIG = Path("/etc/internet-radio/config.json")
IDENTITY = Path("/var/lib/internet-radio/device.json")
RUN = Path("/run/internet-radio")


def atomic_write(path, contents, mode=0o600):
    fd, tmp = tempfile.mkstemp(dir=path.parent)
    try:
        with os.fdopen(fd, "w") as handle:
            os.fchmod(handle.fileno(), mode)
            handle.write(contents)
            handle.flush()
            os.fsync(handle.fileno())
        os.replace(tmp, path)
        directory = os.open(path.parent, os.O_RDONLY)
        try:
            os.fsync(directory)
        finally:
            os.close(directory)
    finally:
        Path(tmp).unlink(missing_ok=True)


@dataclass(frozen=True)
class Config:
    interface: str = "wlan0"
    address: str = "10.42.0.1/24"
    ssid_prefix: str = "Radio-Setup"
    poll_seconds: int = 5
    reconnect_seconds: int = 30
    candidate_seconds: int = 30
    manual_idle_seconds: int = 600
    auto_retry_seconds: int = 120
    setup_press_ms: int = 3000
    reset_press_ms: int = 10000
    led: str = ""
    probe_urls: list = field(default_factory=lambda: [
        "https://connectivitycheck.gstatic.com/generate_204",
        "https://www.debian.org/",
    ])

    @property
    def ip(self):
        return str(ipaddress.ip_interface(self.address).ip)

    @classmethod
    def load(cls, path=CONFIG):
        config = cls(**json.loads(path.read_text())) if path.exists() else cls()
        iface = ipaddress.IPv4Interface(config.address)
        if iface.network.prefixlen != 24 or iface.ip != iface.network[1] or not iface.ip.is_private:
            raise ValueError("address must be the first host of a private IPv4 /24")
        if not re.fullmatch(r"[a-zA-Z0-9_.-]{1,15}", config.interface):
            raise ValueError("invalid Wi-Fi interface")
        if not re.fullmatch(r"[A-Za-z0-9-]{1,19}", config.ssid_prefix):
            raise ValueError("invalid setup SSID prefix")
        if config.led and not re.fullmatch(r"[\w:.-]+", config.led):
            raise ValueError("invalid LED class name")
        if not (1 <= config.poll_seconds <= config.reconnect_seconds and
                5 <= config.candidate_seconds <= 120 and
                config.auto_retry_seconds >= 30 and config.manual_idle_seconds >= 30 and
                500 <= config.setup_press_ms < config.reset_press_ms - 500 <= 60000):
            raise ValueError("invalid network or button timers")
        if (not isinstance(config.probe_urls, list) or len(config.probe_urls) > 4
                or any(not isinstance(url, str) or not url.startswith("https://")
                       for url in config.probe_urls)):
            raise ValueError("probe_urls must contain at most four HTTPS URLs")
        return config


def load_identity(path=IDENTITY):
    return json.loads(path.read_text())


def install_identity(path=IDENTITY):
    if not path.exists():
        seed = secrets.token_bytes(32)
        identity = {"id": hashlib.sha256(seed).hexdigest()[:12].upper(),
                    "password": secrets.token_hex(16)}
        atomic_write(path, json.dumps(identity) + "\n")
    path.chmod(0o600)
    return load_identity(path)


def ssid(config, identity):
    return f"{config.ssid_prefix}-{identity['id']}"
