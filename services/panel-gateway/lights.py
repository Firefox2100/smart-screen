import json
import math
import re
import time
from queue import Full, Queue
from threading import Event

import heating

COMMAND_TOPIC = "panel/v1/command/light"
STATE_TOPIC = "panel/v1/state/lights"
RESULT_TOPIC = "panel/v1/response/light"
CAMERA_PRIVACY_COMMAND_TOPIC = "panel/v1/command/camera/privacy"
CAMERA_PRIVACY_RESULT_TOPIC = "panel/v1/response/camera/privacy"


def light_state(data, observed):
    attrs = data.get("a", {})
    if data.get("s") not in ("on", "off"):
        return {"available": False}
    state = {
        "available": True,
        "on": data["s"] == "on",
        "observed_at": observed,
    }
    brightness = attrs.get("brightness")
    if type(brightness) is int and 1 <= brightness <= 255:
        state["brightness"] = max(1, round(brightness * 100 / 255))
    hs = attrs.get("hs_color")
    if isinstance(hs, list) and len(hs) == 2 and all(
        type(value) in (int, float) and math.isfinite(value) for value in hs
    ) and 0 <= hs[0] <= 360 and 0 <= hs[1] <= 100:
        state["hue"], state["saturation"] = map(round, hs)
    # Warm and cool whites are a colour temperature, not a hue; hs_color is only derived from it then.
    mode = attrs.get("color_mode")
    state["mode"] = "white" if mode == "color_temp" else "color" if mode in ("hs", "rgb", "rgbw", "rgbww", "xy") else None
    if state["mode"] is None:
        del state["mode"]
    for key, attribute in (("kelvin", "color_temp_kelvin"), ("kmin", "min_color_temp_kelvin"),
                           ("kmax", "max_color_temp_kelvin")):
        value = attrs.get(attribute)
        if type(value) in (int, float) and math.isfinite(value) and 1000 <= value <= 12000:
            state[key] = round(value)
    return state


def request_data(request):
    on = request.get("on")
    if type(on) is not bool:
        raise ValueError("invalid power")
    data = {}
    if "brightness" in request:
        brightness = request["brightness"]
        if not on or type(brightness) is not int or not 1 <= brightness <= 100:
            raise ValueError("invalid brightness")
        data["brightness_pct"] = brightness
    if "kelvin" in request:
        kelvin = request["kelvin"]
        if not on or "hue" in request or "saturation" in request or type(kelvin) is not int or not (
            1000 <= kelvin <= 12000
        ):
            raise ValueError("invalid colour temperature")
        data["color_temp_kelvin"] = kelvin
    if "hue" in request or "saturation" in request:
        hue, saturation = request.get("hue"), request.get("saturation")
        if not on or type(hue) is not int or type(saturation) is not int or not (
            0 <= hue <= 360 and 0 <= saturation <= 100
        ):
            raise ValueError("invalid color")
        data["hs_color"] = [hue, saturation]
    return on, data


def matches(state, on, data):
    if not state.get("available") or state["on"] != on:
        return False
    if "brightness_pct" in data and abs(state.get("brightness", -100) - data["brightness_pct"]) > 2:
        return False
    if "color_temp_kelvin" in data and abs(state.get("kelvin", -10000) - data["color_temp_kelvin"]) > 200:
        return False
    if "hs_color" in data:
        hue, saturation = data["hs_color"]
        distance = abs(state.get("hue", hue) - hue) % 360
        if (saturation > 5 and ("hue" not in state or min(distance, 360 - distance) > 5)
                or abs(state.get("saturation", -100) - saturation) > 5):
            return False
    return True


class LightCommands:
    def __init__(self, entities, heater=None, camera_privacy=None):
        self.entities = entities
        self.heater = heater
        self.camera_privacy = camera_privacy
        self.pending = Queue(maxsize=3)
        self.online = Event()

    def connected(self, client, userdata, flags, reason, properties):
        if not reason.is_failure:
            if self.entities:
                client.subscribe(COMMAND_TOPIC, qos=0)
            if self.heater:
                client.subscribe(heating.COMMAND_TOPIC, qos=0)
            if self.camera_privacy:
                client.subscribe(CAMERA_PRIVACY_COMMAND_TOPIC, qos=0)

    def receive(self, client, userdata, message):
        if message.retain or len(message.payload) > 256:
            return
        try:
            request = json.loads(message.payload)
            if not isinstance(request, dict):
                return
            light, request_id = request.get("light"), request.get("id")
            if not isinstance(request_id, str):
                return
            if not re.fullmatch(r"[a-f0-9]{8}", request_id):
                return
            if message.topic == heating.COMMAND_TOPIC and self.heater:
                light, on = "heating", None
                target = request.get("target")
                if type(target) is not int or not -500 <= target <= 1500 or target % 5:
                    return
                data = {"temperature": target / 10}
            elif message.topic == CAMERA_PRIVACY_COMMAND_TOPIC and self.camera_privacy:
                light, on = "camera_privacy", request.get("enabled")
                if type(on) is not bool:
                    return
                data = {}
            elif message.topic == COMMAND_TOPIC and isinstance(light, str) and light in self.entities:
                on, data = request_data(request)
            else:
                return
            if not self.online.is_set():
                self.respond(client, light, request_id, "failed")
                return
            self.pending.put_nowait((time.monotonic(), light, request_id, on, data))
        except Full:
            self.respond(client, light, request_id, "busy")
        except (ValueError, UnicodeError):
            return

    @staticmethod
    def respond(client, light, request_id, status):
        if light == "heating":
            topic = heating.RESULT_TOPIC
            payload = {"light": light, "id": request_id, "status": status}
        elif light == "camera_privacy":
            topic = CAMERA_PRIVACY_RESULT_TOPIC
            payload = {"id": request_id, "status": status}
        else:
            topic = RESULT_TOPIC
            payload = {"light": light, "id": request_id, "status": status}
        client.publish(topic, json.dumps(payload), qos=0)

