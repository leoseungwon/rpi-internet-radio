"""NetworkManager D-Bus adapter for a single radio Wi-Fi interface."""
import ipaddress
import logging
import subprocess
import time
import uuid
from concurrent.futures import ThreadPoolExecutor
from dataclasses import dataclass, field

from .config import ssid
from .controller import Link, NetworkError, Profile

LOG = logging.getLogger(__name__)
NM = "org.freedesktop.NetworkManager"
ROOT = "/org/freedesktop/NetworkManager"
SETTINGS = NM + ".Settings"
CONNECTION = SETTINGS + ".Connection"
DEVICE = NM + ".Device"
WIRELESS = DEVICE + ".Wireless"
ACTIVE = NM + ".Connection.Active"
PROPERTIES = "org.freedesktop.DBus.Properties"
OWNER = "io.internet-radio.owner"
ROLE = "io.internet-radio.role"
DBUS_TIMEOUT = 3
PORTAL_UNITS = ("internet-radio-setup.socket", "internet-radio-dhcp.service")


@dataclass
class Candidate:
    profile: str
    active: str
    settings: dict = field(repr=False)


def probe_internet(urls):
    for url in urls:
        try:
            result = subprocess.run(
                ["curl", "--disable", "--silent", "--fail", "--connect-timeout", "2",
                 "--max-time", "3", "--proto", "=https", "--output", "/dev/null",
                 "--write-out", "%{http_code}", "--", url],
                capture_output=True, timeout=4, check=False,
            )
            if result.returncode == 0 and result.stdout.startswith(b"2"):
                return True
        except (OSError, subprocess.TimeoutExpired):
            pass
    return False


def scan_security(flags, wpa, rsn):
    if not (flags & 1 or wpa or rsn):
        return "open"
    if rsn & 0x100:
        return "wpa-psk"
    if rsn & 0x400:
        return "sae"
    if rsn & 0x800:
        return "owe"
    return "unsupported"


class NetworkManager:
    def __init__(self, config, identity, wake):
        import dbus
        from dbus.mainloop.glib import DBusGMainLoop

        self.dbus = dbus
        self.bus = dbus.SystemBus(mainloop=DBusGMainLoop())
        self.config = config
        self.identity = identity
        self.wake = wake
        self.ap_profile = "/"
        self.ap_active = "/"
        self.ap_preparing = False
        self.ap_deadline = 0
        self.scan_deadline = 0
        self.scan_before = -1
        self.scan_cache = []
        self.scan_read_at = 0
        self.portal_running = False
        self.portal_check_after = 0
        self.worker = ThreadPoolExecutor(max_workers=1)
        self.probe = None
        self.probe_key = None
        self.probe_started = 0
        self.internet = False
        self.bus.add_signal_receiver(self.changed, signal_name="PropertiesChanged",
                                     dbus_interface=PROPERTIES, bus_name=NM)
        self.bus.add_signal_receiver(self.changed, signal_name="NameOwnerChanged",
                                     dbus_interface="org.freedesktop.DBus", arg0=NM)

    def changed(self, interface, *args):
        if interface in (NM, DEVICE, ACTIVE, WIRELESS, NM + ".IP4Config", NM + ".IP6Config"):
            self.wake()

    def call(self, path, interface, method, *args):
        try:
            proxy = self.bus.get_object(NM, path, introspect=False)
            return getattr(self.dbus.Interface(proxy, interface), method)(*args, timeout=DBUS_TIMEOUT)
        except self.dbus.DBusException as exc:
            name = exc.get_dbus_name() or ""
            if name.endswith(("UnknownDevice", "UnknownObject")):
                code = "wifi-unavailable"
            elif name.endswith(("PermissionDenied", "AccessDenied", "NotAuthorized")):
                code = "permission"
            else:
                code = "network-manager"
            raise NetworkError(code) from None

    def properties(self, path, interface):
        return self.call(path, PROPERTIES, "GetAll", interface)

    def device(self):
        return self.call(ROOT, NM, "GetDeviceByIpIface", self.config.interface)

    def object_path(self, path):
        return self.dbus.ObjectPath(path)

    def settings(self, groups):
        return self.dbus.Dictionary({
            key: self.dbus.Dictionary(value, signature="sv") for key, value in groups.items()
        }, signature="sa{sv}")

    def owned_profiles(self):
        for path in self.call(ROOT + "/Settings", SETTINGS, "ListConnections"):
            try:
                settings = self.call(path, CONNECTION, "GetSettings")
            except NetworkError as error:
                if error.code != "wifi-unavailable":
                    raise
                continue
            tag = settings.get("user", {}).get("data", {})
            if tag.get(OWNER) == self.identity["id"]:
                yield str(path), settings, tag.get(ROLE)

    def profiles(self):
        profiles = []
        for path, settings, role in self.owned_profiles():
            con = settings["connection"]
            if role != "wifi" or con["type"] != "802-11-wireless":
                continue
            if self.properties(path, CONNECTION).get("Unsaved", True):
                continue
            raw = bytes(settings["802-11-wireless"]["ssid"])
            profiles.append(Profile(str(con["uuid"]), raw.decode("utf-8", "replace"), path,
                                    int(con.get("autoconnect-priority", 0)),
                                    int(con.get("timestamp", 0))))
        return sorted(profiles, key=lambda profile: (profile.priority, profile.timestamp), reverse=True)

    def has_saved_wifi(self):
        for path in self.call(ROOT + "/Settings", SETTINGS, "ListConnections"):
            try:
                settings = self.call(path, CONNECTION, "GetSettings")
            except NetworkError as error:
                if error.code != "wifi-unavailable":
                    raise
                continue
            con = settings["connection"]
            wifi = settings.get("802-11-wireless", {})
            if (con["type"] == "802-11-wireless" and con.get("autoconnect", True)
                    and con.get("interface-name", self.config.interface) == self.config.interface
                    and wifi and wifi.get("mode", "infrastructure") == "infrastructure"):
                return True
        return False

    def activate(self, groups, path, *, persist):
        options = self.dbus.Dictionary({"persist": persist, "bind-activation": "dbus-client"},
                                       signature="sv")
        profile, active, _ = self.call(
            ROOT, NM, "AddAndActivateConnection2", self.settings(groups),
            path, self.object_path("/"), options,
        )
        return str(profile), str(active)

    def connection(self, name, role):
        return {"connection": {"id": name, "type": "802-11-wireless", "uuid": str(uuid.uuid4()),
                               "interface-name": self.config.interface, "autoconnect": False},
                "user": {"data": self.dbus.Dictionary({OWNER: self.identity["id"], ROLE: role},
                                                     signature="ss")}}

    def wireless(self, name, **fields):
        return {"ssid": self.dbus.ByteArray(name.encode("utf-8")), **fields}

    def set_autoconnect(self, enabled):
        path = self.device()
        self.call(path, PROPERTIES, "Set", DEVICE, "Autoconnect",
                  self.dbus.Boolean(enabled, variant_level=1))
        return path

    def stop_portal(self):
        self.systemctl("stop", "internet-radio-setup.service", *PORTAL_UNITS)
        self.portal_running = False

    def systemctl(self, verb, *units):
        try:
            subprocess.run(["systemctl", verb, *units], check=True, timeout=8,
                           stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL,
                           stderr=subprocess.DEVNULL)
        except (OSError, subprocess.TimeoutExpired, subprocess.CalledProcessError):
            raise NetworkError("portal") from None

    def ensure_portal(self):
        now = time.monotonic()
        if self.portal_running and now < self.portal_check_after:
            return
        self.systemctl("start", *PORTAL_UNITS)
        self.portal_running = True
        self.portal_check_after = now + 15

    def active_properties(self, path):
        try:
            return self.properties(path, ACTIVE)
        except NetworkError as error:
            if error.code == "wifi-unavailable":
                return {}
            raise

    def deactivate(self, path):
        if path != "/" and self.active_properties(path):
            try:
                self.call(ROOT, NM, "DeactivateConnection", self.object_path(path))
            except NetworkError as error:
                if self.active_properties(path):
                    raise error

    def delete(self, path):
        try:
            self.call(path, CONNECTION, "Delete")
        except NetworkError as error:
            if error.code != "wifi-unavailable":
                raise

    def close_ap(self):
        self.stop_portal()
        self.deactivate(self.ap_active)
        # Volatile profiles disappear at deactivation.
        self.ap_active = self.ap_profile = "/"
        self.ap_preparing = False

    def stop_setup(self):
        if self.ap_preparing or self.ap_active != "/" or self.portal_running:
            self.close_ap()
        try:
            self.set_autoconnect(True)
        except NetworkError as error:
            if error.code != "wifi-unavailable":
                raise

    def reconcile(self):
        self.close_ap()
        for path, _, role in list(self.owned_profiles()):
            if role == "ap" or self.properties(path, CONNECTION).get("Unsaved", False):
                self.delete(path)

    def request_scan(self, path):
        self.scan_before = int(self.properties(path, WIRELESS).get("LastScan", -1))
        try:
            self.call(path, WIRELESS, "RequestScan", self.dbus.Dictionary({}, signature="sv"))
        except NetworkError:
            # NetworkManager may reject a scan while its device is busy.
            return False
        return True

    def read_scan(self, path):
        best = {}
        for ap in self.call(path, WIRELESS, "GetAllAccessPoints"):
            try:
                attrs = self.properties(ap, NM + ".AccessPoint")
            except NetworkError as error:
                if error.code != "wifi-unavailable":
                    raise
                continue
            try:
                name = bytes(attrs.get("Ssid", b"")).decode("utf-8")
            except UnicodeDecodeError:
                continue
            if not name or "\x00" in name:
                continue
            security = scan_security(*(int(attrs.get(key, 0))
                                       for key in ("Flags", "WpaFlags", "RsnFlags")))
            key = (name, security)
            entry = {"ssid": name, "strength": int(attrs.get("Strength", 0)), "security": security}
            if key not in best or entry["strength"] > best[key]["strength"]:
                best[key] = entry
        return sorted(best.values(), key=lambda entry: -entry["strength"])[:80]

    def scan(self, force=False):
        # Cached results remain available while the radio is operating as an AP.
        # A refresh reads the driver cache and never forces an on-channel interruption.
        now = time.monotonic()
        if not force and now - self.scan_read_at < self.config.poll_seconds:
            return self.scan_cache
        self.scan_read_at = now
        try:
            fresh = self.read_scan(self.device())
            if fresh:
                self.scan_cache = fresh
        except NetworkError:
            pass
        return self.scan_cache

    def start_setup(self, refresh_scan):
        path = self.device()
        if self.ap_active != "/":
            active = self.active_properties(self.ap_active)
            state = int(active.get("State", 0))
            if state in (1, 2) and time.monotonic() < self.ap_deadline:
                return
            if state == 2 and self.usable_ip(active):
                return
            self.close_ap()
            raise NetworkError("hotspot")

        now = time.monotonic()
        if not self.ap_preparing:
            self.set_autoconnect(False)
            if refresh_scan:
                self.scan(force=True)
                if self.request_scan(path):
                    self.scan_deadline = now + 4
                    self.ap_preparing = True
                    return
        if self.ap_preparing:
            last_scan = int(self.properties(path, WIRELESS).get("LastScan", -1))
            if last_scan <= self.scan_before and now < self.scan_deadline:
                return
            self.scan(force=True)

        name = ssid(self.config, self.identity)
        groups = self.connection(name, "ap")
        groups["802-11-wireless"] = self.wireless(name, mode="ap", band="bg")
        groups["802-11-wireless-security"] = {
            "key-mgmt": "wpa-psk", "psk": self.identity["password"],
            "proto": self.dbus.Array(["rsn"], signature="s"),
        }
        cidr = ipaddress.ip_interface(self.config.address)
        groups["ipv4"] = {
            "method": "manual", "never-default": True,
            "address-data": self.dbus.Array([
                self.dbus.Dictionary({"address": str(cidr.ip), "prefix": self.dbus.UInt32(24)},
                                     signature="sv"),
            ], signature="a{sv}"),
        }
        groups["ipv6"] = {"method": "disabled"}
        self.ap_profile, self.ap_active = self.activate(groups, path, persist="volatile")
        self.ap_preparing = False
        self.ap_deadline = now + 20

    def begin_candidate(self, credentials):
        self.close_ap()
        path = self.set_autoconnect(False)
        groups = self.connection("Internet Radio " + credentials["ssid"], "wifi")
        groups["802-11-wireless"] = self.wireless(credentials["ssid"], mode="infrastructure",
                                                  hidden=credentials["hidden"])
        security = credentials["security"]
        if security != "open":
            groups["802-11-wireless-security"] = {"key-mgmt": security}
            if security == "wpa-psk":
                groups["802-11-wireless-security"]["proto"] = self.dbus.Array(["rsn"], signature="s")
            if security != "owe":
                groups["802-11-wireless-security"].update(psk=credentials["password"],
                                                          **{"psk-flags": self.dbus.UInt32(0)})
        groups["ipv4"] = {"method": "auto", "may-fail": True}
        groups["ipv6"] = {"method": "auto", "may-fail": True}
        profile, active = self.activate(groups, path, persist="memory")
        return Candidate(profile, active, groups)

    def usable_ip(self, active):
        for family in ("4", "6"):
            path = active.get(f"Ip{family}Config", "/")
            if path == "/":
                continue
            try:
                attrs = self.properties(path, NM + f".IP{family}Config")
            except NetworkError as error:
                if error.code != "wifi-unavailable":
                    raise
                continue
            for item in attrs.get("AddressData", ()):
                address = ipaddress.ip_address(str(item["address"]))
                if not (address.is_link_local or address.is_unspecified):
                    return True
        return False

    def candidate_status(self, candidate):
        active = self.active_properties(candidate.active)
        if active.get("State") == 2 and self.usable_ip(active):
            return "ready"
        if active.get("State") in (1, 2):
            return "pending"
        device_props = self.properties(self.device(), DEVICE)
        reason = int(device_props.get("StateReason", (0, 0))[1])
        if reason in (7, 8, 9, 10, 11):
            return "authentication"
        if reason == 53:
            return "ssid-unavailable"
        if reason in (5, 15, 16, 17):
            return "dhcp"
        return "connection-failed"

    def discard(self, candidate):
        self.deactivate(candidate.active)
        self.delete(candidate.profile)

    def commit(self, candidate):
        groups = candidate.settings
        old_profiles = self.profiles()
        groups["connection"]["autoconnect"] = True
        # Update2 receives the original settings, including the new secret, in D-Bus only.
        self.call(candidate.profile, CONNECTION, "Update2", self.settings(groups),
                  self.dbus.UInt32(1), self.dbus.Dictionary({}, signature="sv"))
        name = bytes(groups["802-11-wireless"]["ssid"]).decode("utf-8")
        for profile in old_profiles:
            if profile.ssid == name and profile.path != candidate.profile:
                try:
                    self.delete(profile.path)
                except NetworkError:
                    LOG.warning("previous profile retained after replacement")
        try:
            self.set_autoconnect(True)
        except NetworkError:
            LOG.warning("saved profile; device autoconnect will be restored on restart")

    def remove_profile(self, uid):
        profile = next((item for item in self.profiles() if item.uuid == uid), None)
        if profile is None:
            return False
        self.delete(profile.path)
        return True

    def remove_all_profiles(self):
        for profile in self.profiles():
            self.delete(profile.path)

    def assess_internet(self, key, nm_state):
        if key != self.probe_key:
            self.probe_key = key
            self.internet = False
            self.probe_started = 0
        if not key:
            return False
        if self.probe is not None and self.probe.done():
            future_key, result = self.probe.result()
            self.probe = None
            if future_key == key:
                self.internet = result
                self.wake()
        now = time.monotonic()
        if not self.config.probe_urls:
            return nm_state == 4
        if self.probe is None and now - self.probe_started >= self.config.poll_seconds:
            self.probe_started = now
            urls = self.config.probe_urls
            self.probe = self.worker.submit(lambda: (key, probe_internet(urls)))
            self.probe.add_done_callback(lambda _: self.wake())
        return self.internet

    def observe(self):
        props = self.properties(ROOT, NM)
        wifi = wired = hotspot = False
        key = []
        for path in props.get("ActiveConnections", ()):
            active = self.active_properties(path)
            if active.get("State") != 2 or not self.usable_ip(active):
                continue
            if str(path) == self.ap_active:
                hotspot = True
                continue
            if active.get("Type") == "802-11-wireless":
                # A second wireless interface or an unrelated AP does not control this radio.
                con_path = active.get("Connection", "/")
                try:
                    settings = self.call(con_path, CONNECTION, "GetSettings")
                    devices = active.get("Devices", ())
                    if (settings.get("802-11-wireless", {}).get("mode", "infrastructure")
                            != "infrastructure" or self.device() not in devices):
                        continue
                except NetworkError as error:
                    if error.code == "wifi-unavailable":
                        continue
                    raise
                if self.ap_active == "/" and not self.ap_preparing:
                    wifi = True
                    key.append(str(path))
            elif active.get("Type") == "802-3-ethernet":
                wired = True
                key.append(str(path))
        if hotspot:
            self.ensure_portal()
        internet = self.assess_internet(tuple(sorted(key)), props.get("Connectivity", 0))
        return Link(wifi, wired, internet, hotspot)
