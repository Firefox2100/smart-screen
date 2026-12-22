import io
import json
import logging
import re
import time
from datetime import UTC, datetime
from queue import Empty, Full, Queue
from urllib.error import HTTPError, URLError

from PIL import Image, ImageOps, UnidentifiedImageError

COMMAND_TOPIC = "panel/v1/command/camera/snapshot"
RESPONSE_TOPIC = "panel/v1/response/camera"
IMAGE_TOPIC = "panel/v1/state/camera/snapshot"
CAMERA_STATE_TOPIC = "panel/v1/state/camera/front-door"
MAX_SOURCE_BYTES = 4 * 1024 * 1024
MAX_OUTPUT_BYTES = 512 * 1024
LOG = logging.getLogger("panel-gateway.cameras")


def camera_state(cache, entities, camera_ip, observed):
    privacy = cache.get(entities.get("privacy", ""), {})
    privacy_value = privacy.get("s")
    result = {
        "privacy_available": privacy_value in ("on", "off"),
        "privacy_enabled": privacy_value == "on",
        "observed_at": observed,
    }
    battery = cache.get(entities.get("battery", ""), {}).get("s")
    try:
        battery_value = float(battery)
    except (TypeError, ValueError):
        battery_value = None
    if battery_value is not None and 0 <= battery_value <= 100:
        result["battery_percent"] = round(battery_value)

    rssi = cache.get(entities.get("rssi", ""), {}).get("s")
    try:
        rssi_value = float(rssi)
    except (TypeError, ValueError):
        rssi_value = None
    if rssi_value is not None and -127 <= rssi_value <= 0:
        result["rssi_dbm"] = round(rssi_value)

    if camera_ip:
        result["ip"] = camera_ip
    return result


def panel_thumbnail(source):
    with Image.open(io.BytesIO(source)) as opened:
        if opened.width < 1 or opened.height < 1 or opened.width > 4096 or opened.height > 3072:
            raise ValueError("camera image dimensions are outside the supported range")
        if opened.width * opened.height > 12_582_912:
            raise ValueError("camera image is too large to decode")
        image = ImageOps.exif_transpose(opened).convert("RGB")
        image.thumbnail((640, 360), Image.Resampling.LANCZOS)
        output = io.BytesIO()
        image.save(output, "JPEG", quality=78, optimize=True, progressive=False, subsampling=2)
    payload = output.getvalue()
    if len(payload) > MAX_OUTPUT_BYTES:
        raise ValueError("resized camera image exceeds the transfer limit")
    return payload


class CameraSnapshots:
    def __init__(self, ha, entity, mqtt_client, stopped):
        self.ha = ha
        self.entity = entity
        self.mqtt = mqtt_client
        self.stopped = stopped
        self.pending = Queue(maxsize=1)

    def connected(self, client, userdata, flags, reason, properties):
        if not reason.is_failure:
            client.subscribe(COMMAND_TOPIC, qos=0)

    def receive(self, client, userdata, message):
        if message.topic != COMMAND_TOPIC or message.retain or len(message.payload) > 128:
            return
        try:
            request = json.loads(message.payload)
        except (ValueError, UnicodeError):
            return
        if not isinstance(request, dict) or request.get("camera") != "front-door":
            return
        request_id = request.get("id")
        if not isinstance(request_id, str) or not re.fullmatch(r"[a-f0-9]{8}", request_id):
            return
        if not self.entity:
            self.respond(request_id, "not_configured", "camera_entity_missing")
            return
        try:
            self.pending.put_nowait((request_id, time.monotonic()))
        except Full:
            self.respond(request_id, "busy", "capture_in_progress")

    def respond(self, request_id, status, error=None, capture_id=None):
        body = {"id": request_id, "status": status}
        if error:
            body["error"] = error
        if capture_id:
            body["capture_id"] = capture_id
        self.mqtt.publish(RESPONSE_TOPIC, json.dumps(body, separators=(",", ":")),
                          qos=0, retain=False)

    def fetch_thumbnail(self):
        source, content_type = self.ha.fetch(
            f"/api/camera_proxy/{self.entity}?time={int(time.time() * 1000)}",
            accept="image/jpeg", timeout=25, limit=MAX_SOURCE_BYTES)
        if content_type not in ("image/jpeg", "application/octet-stream"):
            raise ValueError("home assistant returned a non-JPEG camera response")
        if not source:
            raise ValueError("home assistant camera response is empty")
        return panel_thumbnail(source)

    def capture(self, request_id, received):
        if time.monotonic() - received > 10:
            self.respond(request_id, "failed", "request_expired")
            return
        now = datetime.now(UTC)
        if now.year < 2020:
            self.respond(request_id, "clock_unsynced", "gateway_clock_unsynced")
            return
        capture_id = now.strftime("%Y%m%dT%H%M%SZ")
        self.respond(request_id, "capturing")
        try:
            image = self.fetch_thumbnail()
            topic = f"{IMAGE_TOPIC}/front-door/{request_id}/{capture_id}"
            info = self.mqtt.publish(topic, image, qos=0, retain=False)
            if info.rc != 0:
                raise RuntimeError("mqtt_publish_failed")
            info.wait_for_publish(timeout=10)
            if not info.is_published():
                raise TimeoutError("mqtt_publish_timeout")
        except HTTPError as exc:
            LOG.warning("Camera snapshot request failed (HTTP %d)", exc.code)
            self.respond(request_id, "camera_unavailable", "home_assistant_http_error")
            return
        except (OSError, URLError, TimeoutError, RuntimeError, ValueError,
                UnidentifiedImageError, Image.DecompressionBombError) as exc:
            reason = "camera_unavailable" if isinstance(exc, (OSError, URLError)) else "snapshot_failed"
            LOG.warning("Camera snapshot failed (%s)", type(exc).__name__)
            self.respond(request_id, "failed", reason)
            return
        self.respond(request_id, "complete", capture_id=capture_id)

    def run(self):
        while not self.stopped.is_set():
            try:
                request_id, received = self.pending.get(timeout=0.25)
            except Empty:
                continue
            self.capture(request_id, received)
