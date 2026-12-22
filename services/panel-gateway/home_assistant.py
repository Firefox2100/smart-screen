import json
import logging
import math
import time
from dataclasses import dataclass
from datetime import UTC, datetime
from queue import Empty

import devices
import heating
from cameras import CAMERA_STATE_TOPIC, camera_state
from ha_client import HA_ERRORS, HomeAssistant, authenticate
from lights import STATE_TOPIC as LIGHT_TOPIC, light_state, matches

CLIMATE_TOPIC = "panel/v1/state/climate/room"
AVAILABILITY_TOPIC = "panel/v1/availability/gateway"
LOG = logging.getLogger("panel-gateway.ha")
ROUTER_STATE_TOPIC = devices.topic("router")
ROUTER_HISTORY_TOPIC = devices.history_topic("router")


def merge_entities(cache, event, allowed):
    for entity, state in event.get("a", {}).items():
        if entity in allowed:
            cache[entity] = {"s": state.get("s"), "a": dict(state.get("a", {}))}
    for entity, change in event.get("c", {}).items():
        if entity not in cache:
            continue
        state = cache[entity]
        added, removed = change.get("+", {}), change.get("-", {})
        if "s" in added:
            state["s"] = added["s"]
        state["a"].update(added.get("a", {}))
        for attribute in removed.get("a", ()):
            state["a"].pop(attribute, None)
    for entity in event.get("r", ()):
        cache.pop(entity, None)


def sensor_state(data, units, observed):
    attrs = data.get("a", {})
    unit = attrs.get("unit_of_measurement")
    try:
        value = float(data.get("s"))
    except (ValueError, TypeError):
        return {"status": "unavailable"}
    if unit not in units or not math.isfinite(value):
        return {"status": "unavailable"}
    return {"status": "fresh", "value": value, "unit": unit, "observed_at": observed}


def router_state(cache, entities, observed):
    """Build the unified device summary (see devices.py) for the ASUSWRT router."""
    specifications = {
        "cpu": (("%",), 0, 100),
        "memory": (("%",), 0, 100),
        "download": (("Mbit/s", "Mbps"), 0, 100000),
        "upload": (("Mbit/s", "Mbps"), 0, 100000),
        "uptime": (("s",), 0, 4294967295),
        "temperature": (("°C", "C"), -20, 150),
        "devices": (("Devices",), 0, 1024),
    }
    values = {}
    for key, (units, minimum, maximum) in specifications.items():
        entity = entities.get(key)
        reading = sensor_state(cache.get(entity, {}), units, observed) if entity else {}
        value = reading.get("value")
        if reading.get("status") == "fresh" and minimum <= value <= maximum:
            values[key] = value
    last_boot = None
    if entities.get("last_boot"):
        state = cache.get(entities["last_boot"], {}).get("s")
        if isinstance(state, str) and len(state) <= 32 and state not in ("unknown", "unavailable"):
            last_boot = state[:19].replace("T", " ")
    online = "cpu" in values or "memory" in values
    count = round(values["devices"]) if "devices" in values else None
    speed = lambda key: None if key not in values else f"{values[key]:.2f} Mbit/s"
    return devices.summary(
        "online" if online else "offline", observed,
        headline=f"Online - {count} devices" if online and count is not None else None,
        gauges=[devices.gauge("CPU", values.get("cpu")), devices.gauge("RAM", values.get("memory"))],
        facts=[
            devices.fact("Download", speed("download")),
            devices.fact("Upload", speed("upload")),
            devices.fact("Devices", count),
            devices.fact("CPU temp", f"{values['temperature']:.1f} C" if "temperature" in values else None),
            devices.fact("Uptime", devices.duration(values.get("uptime"))),
            devices.fact("Last boot", last_boot),
        ])


@dataclass
class PendingAction:
    light: str
    request_id: str
    on: bool | None
    data: dict
    before: dict
    deadline: float
    accepted: bool = False


class HomeAssistantStream:
    def __init__(self, ha: HomeAssistant, sensors, commands, mqtt_client, publish, stopped,
                 broker_ready, camera_details=None, router_entities=None):
        self.ha = ha
        self.sensors = sensors
        self.commands = commands
        self.mqtt = mqtt_client
        self.publish = publish
        self.stopped = stopped
        self.broker_ready = broker_ready
        self.allowed = {entity for entity, _ in sensors.values()} | set(commands.entities.values())
        if commands.heater:
            self.allowed.add(commands.heater)
        if commands.camera_privacy:
            self.allowed.add(commands.camera_privacy)
        self.camera_details = camera_details or {}
        self.router_entities = router_entities or {}
        self.router_history = devices.RingHistory(("CPU", "RAM"))  # no Grafana source for the router
        self.allowed.update(self.router_entities.values())
        self.allowed.update(self.camera_details.get(key) for key in ("privacy", "battery", "rssi")
                            if self.camera_details.get(key))
        self.climate = {}

    def send_snapshot(self, cache):
        observed = datetime.now(UTC).isoformat(timespec="seconds")
        self.climate = {
            name: sensor_state(cache.get(entity, {}), units, observed)
            for name, (entity, units) in self.sensors.items()
        }
        lights = {
            name: light_state(cache.get(entity, {}), observed)
            for name, entity in self.commands.entities.items()
        }
        if self.commands.heater:
            lights["heating"] = heating.heating_state(cache.get(self.commands.heater, {}), observed)
        if self.commands.camera_privacy:
            lights["camera_privacy"] = light_state(
                cache.get(self.commands.camera_privacy, {}), observed)
        if self.mqtt.is_connected():
            self.publish(self.mqtt, CLIMATE_TOPIC, json.dumps(self.climate, allow_nan=False))
            if self.commands.entities:
                light_payload = {key: lights[key] for key in self.commands.entities}
                self.publish(self.mqtt, LIGHT_TOPIC, json.dumps(light_payload, allow_nan=False))
            if self.commands.heater:
                self.publish(self.mqtt, heating.STATE_TOPIC, json.dumps(lights["heating"], allow_nan=False))
            if self.camera_details:
                payload = camera_state(cache, self.camera_details, self.camera_details.get("ip", ""), observed)
                self.publish(self.mqtt, CAMERA_STATE_TOPIC, json.dumps(payload, allow_nan=False))
            if self.router_entities:
                payload = router_state(cache, self.router_entities, observed)
                self.publish(self.mqtt, ROUTER_STATE_TOPIC, json.dumps(payload, allow_nan=False))
                if payload["status"] == "online" and self.router_history.add(
                        time.time(), {gauge["label"]: gauge["value"] for gauge in payload["gauges"]}):
                    self.publish(self.mqtt, ROUTER_HISTORY_TOPIC,
                                 json.dumps(self.router_history.payload(), allow_nan=False))
        return lights

    def send_action(self, socket, pending, next_id, states):
        try:
            received, light, request_id, on, data = self.commands.pending.get_nowait()
        except Empty:
            return next_id
        if time.monotonic() - received > 10 or not self.mqtt.is_connected():
            self.commands.respond(self.mqtt, light, request_id, "timeout")
        elif any(action.light == light for action in pending.values()):
            self.commands.respond(self.mqtt, light, request_id, "busy")
        elif light == "heating" and not heating.target_allowed(states.get(light, {}), round(data["temperature"] * 10)):
            self.commands.respond(self.mqtt, light, request_id, "failed")
        else:
            if light == "heating":
                domain, entity, service = "climate", self.commands.heater, "set_temperature"
            elif light == "camera_privacy":
                domain, entity, service = "switch", self.commands.camera_privacy, "turn_on" if on else "turn_off"
            else:
                domain, entity, service = "light", self.commands.entities[light], "turn_on" if on else "turn_off"
            pending[next_id] = PendingAction(
                light, request_id, on, data, dict(states.get(light, {})), time.monotonic() + 85
            )
            socket.send(json.dumps({
                "id": next_id, "type": "call_service", "domain": domain,
                "service": service, "target": {"entity_id": entity},
                "service_data": data,
            }))
            next_id += 1
        return next_id

    def session(self, socket, pending):
        authenticate(socket, self.ha.token)
        socket.send(json.dumps({
            "id": 1, "type": "subscribe_entities", "entity_ids": sorted(self.allowed),
        }))
        cache, lights = {}, {}
        initialized = False
        initial_deadline = time.monotonic() + 10
        next_id, heartbeat = 2, 0
        while not self.stopped.is_set():
            try:
                msg = json.loads(socket.recv(timeout=0.2))
            except TimeoutError:
                msg = {}
            kind, msg_id = msg.get("type"), msg.get("id")
            changed = False
            if kind == "event" and msg_id == 1:
                merge_entities(cache, msg["event"], self.allowed)
                changed = True
                if not initialized:
                    LOG.info("Home Assistant subscription ready for %d entities", len(cache))
                    self.commands.online.set()
                initialized = True
            elif kind == "result" and msg_id == 1 and not msg.get("success"):
                raise ValueError("Home Assistant rejected entity subscription")
            elif kind == "result" and msg_id in pending:
                action = pending[msg_id]
                if msg.get("success"):
                    action.accepted = True
                else:
                    self.commands.respond(self.mqtt, action.light, action.request_id, "failed")
                    del pending[msg_id]

            now = time.monotonic()
            if not initialized:
                if now > initial_deadline:
                    raise TimeoutError("no initial entity snapshot")
                continue
            broker_reconnected = self.broker_ready.is_set()
            if changed or now >= heartbeat or broker_reconnected:
                self.broker_ready.clear()
                lights = self.send_snapshot(cache)
                if self.mqtt.is_connected() and (now >= heartbeat or broker_reconnected):
                    self.publish(self.mqtt, AVAILABILITY_TOPIC, "online")
                heartbeat = now + 15 if now >= heartbeat else heartbeat
            for action_id, action in list(pending.items()):
                reported = lights.get(action.light, {})
                matched = (reported.get("target") == round(action.data["temperature"] * 10)
                           if action.light == "heating" else matches(reported, action.on, action.data))
                readback_changed = (action.light != "heating" and matched and
                                    not matches(action.before, action.on, action.data))
                if matched and (action.accepted or readback_changed):
                    status = "confirmed"
                elif now >= action.deadline:
                    status = "timeout"
                else:
                    continue
                self.commands.respond(self.mqtt, action.light, action.request_id, status)
                del pending[action_id]
            next_id = self.send_action(socket, pending, next_id, lights)

    def run(self):
        delay = 1
        while not self.stopped.is_set():
            pending = {}
            started = time.monotonic()
            try:
                with self.ha.connect(open_timeout=8, close_timeout=2,
                             ping_interval=10, ping_timeout=10, max_size=256 * 1024) as socket:
                    self.session(socket, pending)
            except HA_ERRORS as exc:
                LOG.warning("Home Assistant WebSocket interrupted (%s)", type(exc).__name__)
            finally:
                self.commands.online.clear()
                if self.mqtt.is_connected():
                    self.publish(self.mqtt, AVAILABILITY_TOPIC, "offline")
                    stale = {name: {**reading, "status": "stale"} if "value" in reading else reading
                             for name, reading in self.climate.items()}
                    if stale:
                        self.publish(self.mqtt, CLIMATE_TOPIC, json.dumps(stale, allow_nan=False))
                    for action in pending.values():
                        self.commands.respond(self.mqtt, action.light, action.request_id, "failed")
                while True:
                    try:
                        _, light, request_id, _, _ = self.commands.pending.get_nowait()
                    except Empty:
                        break
                    self.commands.respond(self.mqtt, light, request_id, "failed")
            if time.monotonic() - started > 30:
                delay = 1
            self.stopped.wait(delay)
            delay = min(30, delay * 2)
