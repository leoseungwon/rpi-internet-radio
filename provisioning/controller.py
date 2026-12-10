"""Serial state transitions. The adapter never waits for Wi-Fi activation."""
import logging
from dataclasses import dataclass
from enum import Enum
from time import monotonic

LOG = logging.getLogger(__name__)


class State(str, Enum):
    BOOTING = "BOOTING"
    CONNECTING = "CONNECTING"
    CONNECTED = "CONNECTED"
    RECONNECTING = "RECONNECTING"
    SETUP_MODE = "SETUP_MODE"
    PROVISIONING = "PROVISIONING"
    OFFLINE = "OFFLINE"
    ERROR = "ERROR"
    RESETTING = "RESETTING"


@dataclass(frozen=True)
class Link:
    wifi: bool = False
    wired: bool = False
    internet: bool = False
    hotspot: bool = False

    @property
    def connected(self):
        return self.wifi or self.wired


@dataclass(frozen=True)
class Profile:
    uuid: str
    ssid: str
    path: str
    priority: int = 0
    timestamp: int = 0


class NetworkError(Exception):
    def __init__(self, code):
        super().__init__(code)
        self.code = code


class Controller:
    def __init__(self, network, config, publish=lambda state, warning: None,
                 remember_mode=lambda mode: None, clock=monotonic, restore_mode=None):
        self.network = network
        self.config = config
        self.publish = publish
        self.remember_mode = remember_mode
        self.clock = clock
        self.state = State.BOOTING
        self.link = Link()
        self.mode = restore_mode
        self.last_activity = clock()
        self.last_view = -float("inf")
        self.deadline = 0
        self.next_action = 0
        self.warning_until = 0
        self.dirty = True
        self.error = ""
        self.pending = None
        self.candidate = None
        self.publish(self.state, False)

    def transition(self, state):
        if self.state != state:
            LOG.info("network: %s -> %s", self.state.value, state.value)
            self.state = state
            self.dirty = True
        self.publish(self.state, self.clock() < self.warning_until)

    def set_mode(self, mode):
        self.remember_mode(mode)
        self.mode = mode

    def setup(self, mode, error="", refresh_scan=True):
        self.warning_until = 0
        self.set_mode(mode)
        self.error = error
        self.last_activity = self.clock()
        self.last_view = -float("inf")
        self.next_action = self.last_activity + self.config.auto_retry_seconds
        self.pending = None
        self.transition(State.SETUP_MODE)
        self.network.start_setup(refresh_scan)

    def reconnect(self, first=False):
        self.pending = None
        self.set_mode(None)
        self.transition(State.CONNECTING if first else State.RECONNECTING)
        self.network.stop_setup()
        self.deadline = self.clock() + self.config.reconnect_seconds

    def abandon_candidate(self):
        if self.candidate is not None:
            self.network.discard(self.candidate)
            self.candidate = None

    def button(self, event):
        now = self.clock()
        if event == "W":
            self.warning_until = now + 3
            self.publish(self.state, True)
        elif event == "R":
            self.warning_until = 0
            self.set_mode("reset")
            self.transition(State.RESETTING)
            self.pending = None
            self.abandon_candidate()
            self.network.remove_all_profiles()
            self.setup("auto")
        elif event == "H" and self.state not in {State.PROVISIONING, State.RESETTING} and self.mode != "reset":
            self.setup("manual", refresh_scan=self.state != State.SETUP_MODE)
        elif event == "B" and (self.state == State.SETUP_MODE or
                              (self.state == State.ERROR and self.mode in {"manual", "auto"})):
            self.cancel()

    def cancel(self):
        if self.state not in {State.SETUP_MODE, State.ERROR} or not self.can_cancel():
            return False
        self.warning_until = 0
        self.dirty = True
        self.reconnect()
        return True

    def can_cancel(self):
        return self.link.wired or bool(self.network.profiles()) or self.network.has_saved_wifi()

    def reserve(self, token, credentials):
        if self.state != State.SETUP_MODE or self.pending is not None:
            return False
        self.last_activity = self.clock()
        self.pending = (token, credentials, self.clock() + 8)
        return True

    def apply(self, token):
        if (self.state != State.SETUP_MODE or self.pending is None
                or token != self.pending[0] or self.clock() >= self.pending[2]):
            return False
        _, credentials, _ = self.pending
        self.pending = None
        self.warning_until = 0
        self.transition(State.PROVISIONING)
        self.deadline = self.clock() + self.config.candidate_seconds
        try:
            self.candidate = self.network.begin_candidate(credentials)
        except NetworkError as error:
            self.setup(self.mode or "auto", error.code, refresh_scan=False)
        return True

    def recover(self, error):
        LOG.warning("network operation: %s", error.code)
        self.pending = None
        self.error = error.code
        self.transition(State.ERROR)
        self.next_action = self.clock() + self.config.poll_seconds

    def step(self):
        self.dirty = False
        now = self.clock()
        if self.warning_until and now >= self.warning_until:
            self.warning_until = 0
            self.publish(self.state, False)

        if self.state == State.ERROR:
            if now < self.next_action:
                return
            self.transition(State.BOOTING)

        if self.state == State.BOOTING:
            self.network.reconcile()
            self.candidate = None
            if self.mode == "reset":
                self.network.remove_all_profiles()
                self.setup("auto")
            elif self.mode:
                self.setup(self.mode, self.error)
            else:
                self.link = link = self.network.observe()
                if not link.connected and not self.network.profiles() and not self.network.has_saved_wifi():
                    self.setup("auto")
                else:
                    self.reconnect(first=True)

        self.link = link = self.network.observe()
        if self.state == State.PROVISIONING:
            status = self.network.candidate_status(self.candidate)
            if status == "ready":
                self.network.commit(self.candidate)
                self.candidate = None
                self.set_mode(None)
                self.error = ""
                self.transition(State.CONNECTED if link.internet else State.OFFLINE)
            elif status != "pending" or now >= self.deadline:
                self.abandon_candidate()
                self.setup(self.mode or "auto", "timeout" if status == "pending" else status,
                           refresh_scan=False)
            return

        if self.state == State.SETUP_MODE:
            if self.pending and now >= self.pending[2]:
                self.pending = None
            if not link.hotspot:
                self.network.start_setup(False)
            idle = now - self.last_activity
            if (self.pending is None and idle >= min(self.config.manual_idle_seconds, 90)
                    and self.can_cancel()):
                if self.mode == "manual" and idle >= self.config.manual_idle_seconds:
                    self.reconnect()
                elif (self.mode == "auto" and now >= self.next_action and idle >= 90
                      and now - self.last_view >= 45):
                    self.reconnect()
            return

        if link.connected:
            self.transition(State.CONNECTED if link.internet else State.OFFLINE)
        elif self.state in {State.OFFLINE, State.CONNECTED}:
            self.reconnect()
        elif now >= self.deadline:
            self.setup("auto")
