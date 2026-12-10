import unittest
from unittest.mock import Mock

from provisioning.controller import NetworkError, Profile
from provisioning.network import Candidate, CONNECTION, NetworkManager


def adapter():
    network = object.__new__(NetworkManager)
    network.dbus = Mock()
    network.call = Mock()
    network.settings = lambda groups: groups
    network.set_autoconnect = Mock()
    network.delete = Mock()
    return network


class ProfileTests(unittest.TestCase):
    def setUp(self):
        self.network = adapter()
        self.network.profiles = Mock(return_value=[
            Profile("old-home", "집", "/old-home"),
            Profile("other", "사무실", "/other"),
        ])
        self.candidate = Candidate("/new", "/active", {
            "connection": {"autoconnect": False},
            "802-11-wireless": {"ssid": "집".encode()},
            "802-11-wireless-security": {"psk": "new-password"},
        })

    def test_success_stores_new_profile_before_removing_same_ssid(self):
        recorded = []
        self.network.call.side_effect = lambda *args: recorded.append(args[:3])
        self.network.delete.side_effect = lambda path: recorded.append(path)
        self.network.commit(self.candidate)
        self.assertEqual(recorded, [("/new", CONNECTION, "Update2"), "/old-home"])
        self.assertTrue(self.candidate.settings["connection"]["autoconnect"])

    def test_update_failure_never_deletes_previously_saved_connection(self):
        self.network.call.side_effect = NetworkError("network-manager")
        with self.assertRaises(NetworkError):
            self.network.commit(self.candidate)
        self.network.delete.assert_not_called()
        self.network.set_autoconnect.assert_not_called()

    def test_candidate_validation_never_replaces_old_security_before_commit(self):
        self.network.close_ap = Mock()
        self.network.connection = Mock(return_value={})
        self.network.wireless = Mock(return_value={})
        self.network.activate = Mock(return_value=("/new", "/active"))
        self.network.begin_candidate({"ssid": "집", "security": "wpa-psk",
                                      "password": "new-password", "hidden": False})
        self.network.activate.assert_called_once()
        self.assertEqual(self.network.activate.call_args.kwargs["persist"], "memory")
        self.network.delete.assert_not_called()

    def test_wifi_reset_only_deletes_tagged_saved_profiles(self):
        del self.network.profiles
        self.network.owned_profiles = Mock(return_value=[
            ("/ap", {"connection": {"type": "802-11-wireless"}}, "ap"),
            ("/wired", {"connection": {"type": "802-3-ethernet"}}, "wifi"),
            ("/draft", {"connection": {"type": "802-11-wireless", "uuid": "draft"},
                        "802-11-wireless": {"ssid": b"Testing"}}, "wifi"),
            ("/old-home", {"connection": {"type": "802-11-wireless", "uuid": "home"},
                           "802-11-wireless": {"ssid": b"Home"}}, "wifi"),
        ])
        self.network.properties = lambda path, _: {"Unsaved": path == "/draft"}
        self.network.remove_all_profiles()
        self.network.delete.assert_called_once_with("/old-home")

    def test_fully_authenticated_link_without_ip_is_not_ready(self):
        self.network.active_properties = Mock(return_value={"State": 2})
        self.network.usable_ip = Mock(return_value=False)
        self.assertEqual(self.network.candidate_status(self.candidate), "pending")
        self.network.usable_ip.return_value = True
        self.assertEqual(self.network.candidate_status(self.candidate), "ready")


if __name__ == "__main__":
    unittest.main()
