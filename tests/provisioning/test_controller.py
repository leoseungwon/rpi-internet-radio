import unittest
from dataclasses import replace

from provisioning.config import Config
from provisioning.controller import Controller, Link, NetworkError, Profile, State
from provisioning.daemon import portal_request

HOME = Profile("home", "집", "/home")
OFFICE = Profile("office", "사무실", "/office")
CREDENTIALS = {"ssid": "집", "security": "wpa-psk", "password": "a-good-password", "hidden": False}


class Network:
    def __init__(self, saved=(), link=Link()):
        self.saved = list(saved)
        self.link = link
        self.status = "pending"
        self.operations = []
        self.system_wifi = False

    def profiles(self):
        return self.saved[:]

    def has_saved_wifi(self):
        return self.system_wifi

    def observe(self):
        return self.link

    def reconcile(self):
        self.operations.append("reconcile")

    def start_setup(self, scan):
        self.operations.append(("ap", scan))
        self.link = Link(wired=self.link.wired, hotspot=True)

    def stop_setup(self):
        self.operations.append("sta")
        self.link = replace(self.link, hotspot=False)

    def begin_candidate(self, data):
        self.operations.append(("candidate", data["ssid"]))
        self.link = replace(self.link, hotspot=False)
        return "/candidate"

    def candidate_status(self, candidate):
        return self.status

    def discard(self, candidate):
        self.operations.append(("discard", candidate))

    def commit(self, candidate):
        self.operations.append(("commit", candidate))

    def remove_all_profiles(self):
        self.operations.append("reset")
        self.saved.clear()

    def remove_profile(self, uid):
        for profile in self.saved:
            if profile.uuid == uid:
                self.saved.remove(profile)
                return True
        return False

    def scan(self):
        return [{"ssid": "<local>", "signal": 90, "security": "wpa-psk"}]


class ControllerTests(unittest.TestCase):
    def boot(self, saved=(), link=Link(), restore_mode=None, online_system_wifi=False):
        self.now = 100.0
        self.states, self.modes = [], []
        self.nm = Network(saved, link)
        self.nm.system_wifi = online_system_wifi
        self.controller = Controller(self.nm, Config(), self.record, self.modes.append,
                                     lambda: self.now, restore_mode)
        self.controller.step()
        return self.controller

    def record(self, state, warning):
        self.states.append((state, warning))

    def tick(self, seconds=0):
        self.now += seconds
        self.controller.step()

    def submit(self, controller):
        self.assertTrue(controller.reserve("request", CREDENTIALS))
        self.assertEqual(controller.state, State.SETUP_MODE)
        self.assertFalse(controller.reserve("duplicate", CREDENTIALS))
        self.assertTrue(controller.apply("request"))
        self.assertEqual(controller.state, State.PROVISIONING)

    def test_first_boot_waits_indefinitely_in_setup(self):
        controller = self.boot()
        self.assertEqual(controller.state, State.SETUP_MODE)
        self.tick(3600)
        self.assertEqual(controller.state, State.SETUP_MODE)
        self.assertTrue(self.nm.link.hotspot)

    def test_existing_wifi_and_reboot_no_ap(self):
        controller = self.boot([HOME], Link(wifi=True, internet=True))
        self.assertEqual(controller.state, State.CONNECTED)
        self.assertFalse(self.nm.link.hotspot)
        self.assertNotIn(("ap", True), self.nm.operations)

    def test_system_wifi_is_left_intact_and_gets_time_to_connect(self):
        controller = self.boot(online_system_wifi=True)
        self.assertEqual(controller.state, State.CONNECTING)
        self.nm.link = Link(wifi=True, internet=True)
        self.tick(5)
        self.assertEqual(controller.state, State.CONNECTED)
        self.assertFalse(self.nm.link.hotspot)

    def test_moved_places_accepts_another_saved_connection(self):
        controller = self.boot([HOME, OFFICE])
        self.tick(10)
        self.nm.link = Link(wifi=True, internet=True)
        self.tick(4)
        self.assertEqual(controller.state, State.CONNECTED)
        self.assertEqual(self.nm.saved, [HOME, OFFICE])

    def test_boot_path_falls_back_after_30_seconds(self):
        controller = self.boot([HOME, OFFICE])
        self.tick(29.9)
        self.assertEqual(controller.state, State.CONNECTING)
        self.tick(0.1)
        self.assertEqual(controller.state, State.SETUP_MODE)
        self.assertEqual(self.nm.saved, [HOME, OFFICE])

    def test_short_disconnect_recovers_without_ap(self):
        controller = self.boot([HOME], Link(wifi=True, internet=True))
        self.nm.link = Link()
        self.tick()
        self.assertEqual(controller.state, State.RECONNECTING)
        self.tick(28)
        self.nm.link = Link(wifi=True, internet=True)
        self.tick(1)
        self.assertEqual(controller.state, State.CONNECTED)
        self.assertNotIn(("ap", True), self.nm.operations)

    def test_long_disconnect_uses_auto_setup_and_respects_visible_page(self):
        controller = self.boot([HOME], Link(wifi=True, internet=True))
        self.nm.link = Link()
        self.tick()
        self.tick(30)
        self.assertEqual(controller.state, State.SETUP_MODE)
        self.tick(100)
        portal_request(controller, {"action": "heartbeat"})
        self.tick(25)
        self.assertEqual(controller.state, State.SETUP_MODE)
        self.tick(21)
        self.assertEqual(controller.state, State.RECONNECTING)

    def test_internet_only_loss_does_not_trigger_setup(self):
        controller = self.boot([HOME], Link(wifi=True, internet=True))
        self.nm.link = Link(wifi=True)
        self.tick(5)
        self.assertEqual(controller.state, State.OFFLINE)
        self.tick(3600)
        self.assertFalse(self.nm.link.hotspot)
        self.nm.link = Link(wifi=True, internet=True)
        self.tick(5)
        self.assertEqual(controller.state, State.CONNECTED)

    def test_wired_normal_and_manual_setup(self):
        controller = self.boot(link=Link(wired=True, internet=True), saved=[HOME])
        self.assertEqual(controller.state, State.CONNECTED)
        controller.button("H")
        self.assertEqual(controller.state, State.SETUP_MODE)
        self.assertTrue(self.nm.link.wired)
        self.tick(100)
        self.assertEqual(controller.state, State.SETUP_MODE)
        controller.button("B")
        self.assertEqual(controller.state, State.RECONNECTING)
        self.assertFalse(self.nm.link.hotspot)

    def test_manual_timeout_restores_previous_autoconnect(self):
        controller = self.boot([HOME], Link(wifi=True, internet=True))
        controller.button("H")
        self.tick(599)
        self.assertEqual(controller.state, State.SETUP_MODE)
        self.tick(1)
        self.assertEqual(controller.state, State.RECONNECTING)
        self.assertEqual(self.nm.saved, [HOME])

    def test_authenticated_ip_saves_profile_even_if_internet_is_down(self):
        controller = self.boot()
        self.submit(controller)
        self.nm.status = "ready"
        self.nm.link = Link(wifi=True)
        self.tick()
        self.assertIn(("commit", "/candidate"), self.nm.operations)
        self.assertEqual(controller.state, State.OFFLINE)
        self.assertIsNone(controller.mode)

    def test_success_autoplays_when_online(self):
        controller = self.boot()
        self.submit(controller)
        self.nm.status = "ready"
        self.nm.link = Link(wifi=True, internet=True)
        self.tick()
        self.assertEqual(controller.state, State.CONNECTED)

    def test_invalid_password_preserves_old_profile_and_restores_ap(self):
        controller = self.boot([HOME], Link(wifi=True, internet=True))
        controller.button("H")
        self.submit(controller)
        self.nm.status = "authentication"
        self.tick(1)
        self.assertIn(("discard", "/candidate"), self.nm.operations)
        self.assertEqual(controller.error, "authentication")
        self.assertTrue(self.nm.link.hotspot)
        self.assertEqual(self.nm.saved, [HOME])
        self.assertEqual(controller.mode, "manual")
        self.submit(controller)
        self.nm.status = "ready"
        self.nm.link = Link(wifi=True, internet=True)
        self.tick()
        self.assertEqual(controller.state, State.CONNECTED)

    def test_timeout_and_abandoned_http_request(self):
        controller = self.boot()
        controller.reserve("lost-response", CREDENTIALS)
        self.tick(9)
        self.assertFalse(controller.apply("lost-response"))
        self.assertTrue(self.nm.link.hotspot)
        self.submit(controller)
        self.tick(30)
        self.assertEqual(controller.error, "timeout")
        self.assertTrue(self.nm.link.hotspot)

    def test_reset_interrupts_provisioning_and_resumes_after_restart(self):
        controller = self.boot([HOME, OFFICE], Link(wifi=True, internet=True))
        controller.button("H")
        self.submit(controller)
        controller.button("W")
        self.assertEqual(self.states[-1], (State.PROVISIONING, True))
        controller.button("R")
        self.assertIn(State.RESETTING, [state for state, _ in self.states])
        self.assertIn("reset", self.modes)
        self.assertEqual(self.nm.saved, [])
        self.assertEqual(controller.state, State.SETUP_MODE)
        controller = self.boot([HOME], restore_mode="reset")
        self.assertEqual(self.nm.saved, [])
        self.assertEqual(controller.state, State.SETUP_MODE)

    def test_manual_mode_survives_controller_restart(self):
        controller = self.boot([HOME], restore_mode="manual")
        self.assertEqual(controller.state, State.SETUP_MODE)
        self.assertEqual(controller.mode, "manual")
        self.assertTrue(self.nm.link.hotspot)

    def test_network_manager_error_backoff_and_reconcile(self):
        controller = self.boot([HOME], Link(wifi=True, internet=True))
        controller.recover(NetworkError("network-manager"))
        self.tick(4)
        self.assertEqual(controller.state, State.ERROR)
        self.tick(1)
        self.assertEqual(controller.state, State.CONNECTED)
        self.assertEqual(self.nm.operations.count("reconcile"), 2)

    def test_api_cannot_act_outside_setup_or_delete_system_profile(self):
        controller = self.boot([HOME], Link(wifi=True, internet=True))
        response, _ = portal_request(controller, {"action": "forget", "id": HOME.uuid})
        self.assertEqual(response["error"], "unavailable")
        controller.button("H")
        response, _ = portal_request(controller, {"action": "forget", "id": "system"})
        self.assertEqual(response["error"], "profile-missing")
        self.assertEqual(self.nm.saved, [HOME])
        response, _ = portal_request(controller, {"action": "forget", "id": HOME.uuid})
        self.assertTrue(response["ok"])
        self.assertFalse(self.nm.saved)


if __name__ == "__main__":
    unittest.main()
