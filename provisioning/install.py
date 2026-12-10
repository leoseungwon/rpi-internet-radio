"""Pi-only installation, QR labels and the production module loader."""
import argparse
import grp
import hashlib
import ipaddress
import json
import os
import pwd
import shutil
import subprocess
import sys
import tempfile
from dataclasses import asdict
from pathlib import Path

from .config import CONFIG, IDENTITY, Config, atomic_write, install_identity, ssid

BASE = Path("/opt/internet-radio")
UNITS = Path("/etc/systemd/system")
SOURCE = Path(__file__).resolve().parent.parent
MODULES = ("radio_fnd", "radio_lcd", "radio_rotary", "radio_buzzer", "radio_btn")
PACKAGES = ("network-manager", "python3-dbus", "python3-gi", "mpg123", "alsa-utils",
            "dnsmasq-base", "nftables", "curl", "qrencode", "kmod", "ca-certificates")
LEGACY = "internet-radio.service"


def command(*args, **kwargs):
    return subprocess.run(args, check=True, **kwargs)


def wpa_qr(name, password):
    def escape(value):
        return "".join("\\" + char if char in '\\;,:"' else char for char in value)

    return f"WIFI:T:WPA;S:{escape(name)};P:{escape(password)};;"


def generate_qr(config, identity):
    for filename, payload in (("wifi-setup.png", wpa_qr(ssid(config, identity), identity["password"])),
                              ("setup-page.png", f"http://{config.ip}/")):
        fd, filename_tmp = tempfile.mkstemp(dir=IDENTITY.parent)
        os.close(fd)
        temp = Path(filename_tmp)
        try:
            command("qrencode", "-s", "8", "-l", "M", "-o", str(temp), input=payload.encode())
            temp.chmod(0o600)
            os.replace(temp, IDENTITY.parent / filename)
        finally:
            temp.unlink(missing_ok=True)


def validate_artifacts(source):
    release = os.uname().release
    app = (source / "app/radio_app")
    with app.open("rb") as handle:
        header = handle.read(20)
    expected = {"aarch64": 183, "armv7l": 40, "armv8l": 40}.get(os.uname().machine)
    if (header[:4] != b"\x7fELF" or len(header) < 20 or
            int.from_bytes(header[18:20], "little") != expected):
        raise ValueError("radio_app does not match this Pi; cross-compile it first")
    for module in MODULES:
        path = source / "drivers" / (module + ".ko")
        vermagic = command("modinfo", "-F", "vermagic", str(path), capture_output=True, text=True)
        if not vermagic.stdout.split() or vermagic.stdout.split()[0] != release:
            raise ValueError(f"{module}.ko does not match running kernel {release}")


def account(name):
    try:
        grp.getgrnam(name)
    except KeyError:
        command("groupadd", "--system", name)
    try:
        account_info = pwd.getpwnam(name)
        if account_info.pw_gid != grp.getgrnam(name).gr_gid or account_info.pw_uid == 0:
            raise ValueError(f"existing account has unexpected privileges: {name}")
    except KeyError:
        command("useradd", "--system", "--no-create-home", "--gid", name,
                "--shell", "/usr/sbin/nologin", name)


def install_release(source):
    paths = (list((source / "provisioning").glob("*.py")) +
             list((source / "provisioning/web").glob("*")) +
             [source / "app/radio_app", source / "app/channels.txt"] +
             [source / "drivers" / (name + ".ko") for name in MODULES])
    audio = source / "backup_demo.mp3"
    if audio.is_file():
        paths.append(audio)
    hash_release = hashlib.sha256()
    for path in sorted(paths):
        hash_release.update(str(path.relative_to(source)).encode())
        hash_release.update(hashlib.sha256(path.read_bytes()).digest())
    releases = BASE / "releases"
    releases.mkdir(parents=True, exist_ok=True)
    release = releases / hash_release.hexdigest()[:20]
    if not release.exists():
        with tempfile.TemporaryDirectory(dir=releases) as tmp:
            tree = Path(tmp) / "files"
            tree.mkdir(mode=0o755)
            for path in paths:
                destination = tree / path.relative_to(source)
                destination.parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(path, destination)
                destination.chmod(0o755 if path.name == "radio_app" else 0o644)
            if not audio.is_file() and (BASE / "current/backup_demo.mp3").is_file():
                shutil.copyfile(BASE / "current/backup_demo.mp3", tree / "backup_demo.mp3")
            tree.rename(release)
    with tempfile.TemporaryDirectory(dir=BASE) as tmp:
        link = Path(tmp) / "current"
        link.symlink_to(release)
        os.replace(link, BASE / "current")


def install_units(source, config):
    for path in (source / "systemd").iterdir():
        target = Path("/etc/udev/rules.d") if path.suffix == ".rules" else UNITS
        content = path.read_text().replace("@IP@", config.ip).replace("@INTERFACE@", config.interface)
        atomic_write(target / path.name, content, 0o644)


def retire_lan_remote():
    listener = UNITS / "internet-radio-remote.socket"
    service = UNITS / "internet-radio-remote.service"
    if listener.exists():
        command("systemctl", "disable", "--now", listener.name)
    if service.exists():
        command("systemctl", "stop", service.name)
    listener.unlink(missing_ok=True)
    service.unlink(missing_ok=True)


def setup_network_files(config):
    network = ipaddress.ip_interface(config.address).network
    domains = ("connectivitycheck.gstatic.com", "connectivitycheck.android.com", "clients3.google.com",
               "captive.apple.com", "www.msftconnecttest.com", "www.msftncsi.com")
    dnsmasq = [f"interface={config.interface}", "bind-interfaces", "except-interface=lo",
               f"listen-address={config.ip}", "no-resolv", "no-hosts",
               "pid-file=/run/internet-radio/dnsmasq.pid",
               "dhcp-leasefile=/run/internet-radio/dnsmasq.leases",
               f"dhcp-range={network[20]},{network[199]},255.255.255.0,15m",
               f"dhcp-option=3,{config.ip}", f"dhcp-option=6,{config.ip}"]
    dnsmasq.extend(f"address=/{domain}/{config.ip}" for domain in domains)
    atomic_write(CONFIG.parent / "dnsmasq.conf", "\n".join(dnsmasq) + "\n", 0o644)
    # Limit this table to the setup address/device. Other system firewall tables are untouched.
    rules = f"""table inet internet_radio_setup {{
    chain input {{
        type filter hook input priority -5; policy accept;
        iifname "{config.interface}" ip saddr {network} ip daddr {config.ip} udp dport {{ 53, 67 }} accept
        iifname "{config.interface}" ip saddr {network} ip daddr {config.ip} tcp dport {{ 53, 80 }} accept
        iifname "{config.interface}" ip daddr {config.ip} drop
    }}
    chain forward {{
        type filter hook forward priority -5; policy accept;
        iifname "{config.interface}" ip saddr {network} drop
        oifname "{config.interface}" ip daddr {network} drop
    }}
}}
"""
    atomic_write(CONFIG.parent / "setup.nft", rules, 0o644)


def load_drivers():
    config = Config.load()
    for module in MODULES:
        if Path(f"/sys/module/{module}").exists():
            if module == "radio_btn":
                params = Path("/sys/module/radio_btn/parameters")
                if not ((params / "setup_ms").exists() and (params / "reset_ms").exists()):
                    raise ValueError("an older radio_btn is loaded; reboot to load the installed drivers")
                if (int((params / "setup_ms").read_text()) != config.setup_press_ms or
                        int((params / "reset_ms").read_text()) != config.reset_press_ms):
                    raise ValueError("button timing changed; reboot to load the new settings")
            continue
        args = (f"setup_ms={config.setup_press_ms}", f"reset_ms={config.reset_press_ms}") \
            if module == "radio_btn" else ()
        command("/usr/sbin/insmod", str(SOURCE / "drivers" / (module + ".ko")), *args)
    command("udevadm", "settle", "--timeout=8")
    group = grp.getgrnam("internet-radio")
    for module in MODULES:
        device = Path("/dev") / module
        os.chown(device, 0, group.gr_gid)
        device.chmod(0o660)


def active(unit):
    return subprocess.run(["systemctl", "is-active", "--quiet", unit], check=False).returncode == 0


def install(args):
    if not Path("/run/systemd/system").is_dir() or os.geteuid() != 0:
        raise ValueError("installation requires root and a running systemd on the Pi")
    if args.install_deps:
        command("apt-get", "update")
        command("apt-get", "install", "-y", *PACKAGES)
    import dbus  # noqa: F401 -- check Pi dependencies before installing files
    from gi.repository import GLib  # noqa: F401

    if active(LEGACY):
        raise ValueError(f"{LEGACY} is active; stop the older player manually before installing")
    if subprocess.run(["systemctl", "is-enabled", "--quiet", LEGACY], check=False).returncode == 0:
        raise ValueError(f"{LEGACY} is enabled; disable the old boot service before installing")
    validate_artifacts(SOURCE)
    config = Config.load()
    command("systemctl", "is-active", "--quiet", "NetworkManager.service")
    ap = command("nmcli", "-g", "WIFI-PROPERTIES.AP", "device", "show", config.interface,
                 env={**os.environ, "LC_ALL": "C"}, capture_output=True, text=True)
    if ap.stdout.strip() != "yes":
        raise ValueError(f"AP mode unavailable on {config.interface}")
    for program in ("qrencode", "curl", "mpg123", "amixer", "nft", "dnsmasq"):
        if not shutil.which(program):
            raise ValueError(f"missing dependency: {program}; use --install-deps")
    CONFIG.parent.mkdir(parents=True, exist_ok=True)
    if not CONFIG.exists():
        atomic_write(CONFIG, json.dumps(asdict(config), indent=2) + "\n", 0o644)
    CONFIG.chmod(0o644)
    IDENTITY.parent.mkdir(parents=True, mode=0o700, exist_ok=True)
    IDENTITY.parent.chmod(0o700)
    identity = install_identity()
    account("internet-radio")
    account("radio-portal")
    install_release(SOURCE)
    install_units(SOURCE, config)
    retire_lan_remote()
    setup_network_files(config)
    generate_qr(config, identity)
    command("udevadm", "control", "--reload-rules")
    command("systemctl", "daemon-reload")
    command("systemctl", "enable", "internet-radio-network.service", "internet-radio-player.service")
    if args.start:
        command("systemctl", "start", "internet-radio-network.service", "internet-radio-player.service")
    print(f"설정용 Wi-Fi: {ssid(config, identity)}")
    print(f"설정 페이지: http://{config.ip}/")
    print(f"제품 QR: {IDENTITY.parent}/wifi-setup.png 및 setup-page.png (관리자 전용)")
    if not args.start:
        print("부팅 자동 실행을 등록했습니다. 유선 연결이나 콘솔에서 다음 부팅을 확인하세요.")
    if not (BASE / "current/backup_demo.mp3").is_file():
        print("CH99 음원이 없습니다. 원본 배포 폴더에 backup_demo.mp3를 두고 다시 설치하세요.")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("action", choices=("install", "load-drivers", "qr"))
    parser.add_argument("--install-deps", action="store_true")
    parser.add_argument("--start", action="store_true")
    args = parser.parse_args()
    try:
        if args.action == "install":
            install(args)
        elif args.action == "load-drivers":
            load_drivers()
        else:
            generate_qr(Config.load(), install_identity())
    except (OSError, ValueError, ImportError, subprocess.CalledProcessError) as error:
        print(f"설치 또는 실행 실패: {error}", file=sys.stderr)
        raise SystemExit(1) from None


if __name__ == "__main__":
    main()
