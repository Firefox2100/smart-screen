"""Alerts for the panel, derived from the state the gateway already publishes.

The engine watches every retained state message that passes through ``watching(publish)``,
evaluates a few small rules against the latest copy of each topic, and publishes the active
alerts as one retained message on ``panel/v1/state/alerts``:

    {"alerts": [{"id": "ups-battery", "sev": "crit", "t": "UPS on battery, 62%", "at": 1766740000}]}

``sev`` is ``crit``, ``warn`` or ``info``; ``at`` is when the condition became active (Unix
seconds). At most 8 alerts of 40 characters, most severe first, then newest first.

A condition becomes an alert only after it has held for its ``after`` seconds, so a blip does
not raise one. Dismissing an alert hides it until its condition clears and returns; the
panel dismisses with a command and the gateway answers on ``panel/v1/response/alerts``:

    {"id": "0a1b2c3d", "dismiss": "ups-battery"}      # or "all"

State is in memory: after a gateway restart, conditions that still hold are raised again
(after their delay) and earlier dismissals are forgotten.
"""

import json
import logging
import re
import time
from dataclasses import dataclass
from queue import Empty, Full, Queue
from threading import Event, Lock

import devices

LOG = logging.getLogger("panel-gateway.alerts")
STATE_TOPIC = "panel/v1/state/alerts"
COMMAND_TOPIC = "panel/v1/command/alerts"
RESULT_TOPIC = "panel/v1/response/alerts"
AVAILABILITY_TOPIC = "panel/v1/availability/gateway"
CAMERA_TOPIC = "panel/v1/state/camera/front-door"
HEATING_TOPIC = "panel/v1/state/heating"
MAX_ALERTS = 8
MAX_TEXT = 40
SEVERITY_ORDER = {"crit": 0, "warn": 1, "info": 2}
STARTUP_GRACE_SECONDS = 60  # wait for data before the first publish so a restart does not blank the list
EVALUATE_SECONDS = 5

DEVICE_NAMES = {"home-server": "Home server", "ai-pc": "AI PC", "nas": "NAS", "ups": "UPS",
                "asa": "Firewall", "pihole": "Pi-hole", "router": "Router", "printer": "Printer"}


@dataclass(frozen=True)
class Condition:
    key: str          # stable id, lowercase letters, digits and '-', at most 24 characters
    severity: str     # crit | warn | info
    text: str
    after: float = 0  # seconds the condition must hold before it is an alert


def _gauge(device: dict, label: str):
    for item in device.get("gauges", []):
        if item.get("label") == label and isinstance(item.get("value"), (int, float)):
            return item["value"]
    return None


def device_rules(state: dict) -> list[Condition]:
    found = []
    for device_id, name in DEVICE_NAMES.items():
        device = state.get(devices.topic(device_id))
        if not isinstance(device, dict):
            continue
        status, level = device.get("status"), device.get("level", "ok")
        if status == "offline":
            found.append(Condition(f"offline-{device_id}", "crit", f"{name} is offline", after=120))
        elif status == "stale":
            found.append(Condition(f"stale-{device_id}", "warn", f"{name}: no recent data", after=300))
        elif level == "bad":
            headline = device.get("headline") or "needs attention"
            found.append(Condition(f"bad-{device_id}", "crit", f"{name}: {headline}", after=300))
        if device_id == "ups" and status == "online" and device.get("headline") == "On battery":
            charge = _gauge(device, "BAT")
            suffix = "" if charge is None else f", {round(charge)}%"
            found.append(Condition("ups-battery", "crit", "UPS on battery" + suffix))
    return found


def printer_rules(state: dict) -> list[Condition]:
    """A finished print waits to be collected; it clears when the printer is used or switched off."""
    printer = state.get(devices.topic("printer"))
    if isinstance(printer, dict) and printer.get("status") == "online" and printer.get("headline") == "Finished":
        return [Condition("print-finished", "info", "Print finished, ready to collect")]
    return []


def camera_rules(state: dict) -> list[Condition]:
    camera = state.get(CAMERA_TOPIC)
    percent = camera.get("battery_percent") if isinstance(camera, dict) else None
    if isinstance(percent, (int, float)) and not isinstance(percent, bool) and percent < 20:
        return [Condition("camera-battery", "crit" if percent < 10 else "warn",
                          f"Front door camera battery {round(percent)}%", after=60)]
    return []


def heating_rules(state: dict) -> list[Condition]:
    heating = state.get(HEATING_TOPIC)
    if isinstance(heating, dict) and heating.get("available") is False:
        return [Condition("heating-unavailable", "warn", "Heating is not responding", after=300)]
    return []


def link_rules(state: dict) -> list[Condition]:
    if state.get(AVAILABILITY_TOPIC) == "offline":
        return [Condition("ha-link", "warn", "Home Assistant is not responding", after=120)]
    return []


RULES = (device_rules, printer_rules, camera_rules, heating_rules, link_rules)
WATCHED = frozenset({devices.topic(device_id) for device_id in DEVICE_NAMES} |
                    {CAMERA_TOPIC, HEATING_TOPIC, AVAILABILITY_TOPIC})  # the only topics the rules read


def parse_command(raw: bytes) -> dict | None:
    try:
        request = json.loads(raw)
    except (ValueError, UnicodeError):
        return None
    if not isinstance(request, dict) or not isinstance(request.get("id"), str):
        return None
    target = request.get("dismiss")
    if not re.fullmatch(r"[a-f0-9]{8}", request["id"]) or not isinstance(target, str):
        return None
    if target != "all" and not re.fullmatch(r"[a-z0-9-]{1,24}", target):
        return None
    return {"id": request["id"], "dismiss": target}


class AlertEngine:
    def __init__(self, rules=RULES, clock=time.time):
        self.rules = rules
        self.clock = clock
        self.state: dict[str, object] = {}
        self.first_true: dict[str, float] = {}
        self.dismissed: set[str] = set()
        self.commands: Queue = Queue(maxsize=4)
        self.lock = Lock()
        self.wake = Event()
        self.started = clock()
        self._raised: set[str] = set()

    # --- state in ---
    def observe(self, topic: str, payload) -> None:
        if topic not in WATCHED:
            return
        if isinstance(payload, (bytes, bytearray)):
            payload = payload.decode(errors="replace")
        value = payload
        if isinstance(payload, str) and payload[:1] == "{":
            try:
                value = json.loads(payload)
            except ValueError:
                return
        with self.lock:
            self.state[topic] = value
            self._track(self.clock())
        self.wake.set()  # re-check now, so an alert whose condition cleared leaves the panel within a second

    def watching(self, publish):
        """Wrap the gateway's publish so every state message is also seen by the rules."""
        def watched(client, topic, payload):
            self.observe(topic, payload)
            return publish(client, topic, payload)
        return watched

    # --- evaluation ---
    def _track(self, now: float) -> dict[str, Condition]:
        """Start and stop each condition's clock (lock held); returns the conditions that hold."""
        conditions = {}
        for rule in self.rules:
            for condition in rule(self.state):
                conditions[condition.key] = condition
        for key in list(self.first_true):
            if key not in conditions:
                del self.first_true[key]
                self.dismissed.discard(key)  # a dismissal lasts only as long as the condition
        for key in conditions:
            self.first_true.setdefault(key, now)
        return conditions

    def active(self, now: float | None = None) -> list[dict]:
        now = self.clock() if now is None else now
        with self.lock:
            conditions = self._track(now)
            raised = [(c, self.first_true[key] + c.after) for key, c in conditions.items()
                      if now - self.first_true[key] >= c.after]
            self._raised = {c.key for c, _ in raised}
            visible = [(c, at) for c, at in raised if c.key not in self.dismissed]
        visible.sort(key=lambda item: (SEVERITY_ORDER[item[0].severity], -item[1]))
        return [{"id": c.key, "sev": c.severity, "t": " ".join(c.text.split())[:MAX_TEXT], "at": int(at)}
                for c, at in visible[:MAX_ALERTS]]

    def payload(self, now: float | None = None) -> str:
        return json.dumps({"alerts": self.active(now)}, ensure_ascii=False, separators=(",", ":"))

    def dismiss(self, target: str) -> bool:
        self.active()  # refresh which alerts are raised
        with self.lock:
            keys = set(self._raised) if target == "all" else {target} & self._raised
            self.dismissed |= keys
        self.wake.set()
        return bool(keys)

    # --- panel side ---
    def connected(self, client, userdata, flags, reason, properties):
        if not reason.is_failure:
            client.subscribe(COMMAND_TOPIC, qos=0)

    def receive(self, client, userdata, message):
        if message.topic != COMMAND_TOPIC or message.retain or len(message.payload) > 128:
            return
        command = parse_command(message.payload)
        if command is None:
            return
        try:
            self.commands.put_nowait(command)
        except Full:
            self.respond(client, command["id"], "busy")

    @staticmethod
    def respond(client, request_id: str, status: str) -> None:
        client.publish(RESULT_TOPIC, json.dumps({"id": request_id, "status": status}), qos=0)

    def run(self, client, publish, stopped: Event) -> None:
        published = None
        while not stopped.is_set():
            try:
                while True:
                    command = self.commands.get_nowait()
                    done = self.dismiss(command["dismiss"])
                    self.respond(client, command["id"], "done" if done else "unknown")
            except Empty:
                pass
            if not client.is_connected():
                published = None  # publish again after a reconnect
            elif self.clock() - self.started >= STARTUP_GRACE_SECONDS:
                body = self.payload()
                if body != published and publish(client, STATE_TOPIC, body):
                    published = body
                    LOG.info("Published %d alert(s)", len(json.loads(body)["alerts"]))
            self.wake.wait(EVALUATE_SECONDS)
            self.wake.clear()
