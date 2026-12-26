"""FlashForge Adventurer 5M / 5M Pro, read over the printer's local HTTP API (read-only).

``POST http://<printer>:8898/detail`` with the serial number and the 8-character check code
(the "Device ID" the printer shows beside its LAN-only switch). The printer has to be in LAN-only
mode on firmware 3.1.3 to 5.1.4; later firmware also answers in cloud mode. Nothing here can
start, stop or change a print.

The printer is usually switched off, so unreachable is normal, not a fault: it is published as
``level: idle`` ("Switched off"), which the panel shows grey and the alert rules ignore. The
result goes out as a normal device summary on ``panel/v1/state/devices/printer`` (see
devices.py), with a progress history on its ``/history`` topic.
"""

import json
import logging
import re
import time
import urllib.parse
import urllib.request
from threading import Event

import cameras
import devices

LOG = logging.getLogger("panel-gateway.printer")
TIMEOUT_SECONDS = 4
POLL_ACTIVE_SECONDS = 5    # heating, printing, paused: progress is worth watching
POLL_READY_SECONDS = 15    # on, but idle
POLL_OFF_SECONDS = 30      # not answering
LOST_AFTER_FAILURES = 3    # failures in a row before an active print is reported as lost

ACTIVE = {"heating", "printing", "pausing", "pause", "calibrate_doing", "downloading", "sending",
          "unzipping", "cloud_slicing", "canceling"}


def number(value) -> float | None:
    try:
        result = float(value)
    except (TypeError, ValueError):
        return None
    return result if result == result and abs(result) != float("inf") else None


def clock_text(seconds: float | None) -> str | None:
    if seconds is None or seconds < 0:
        return None
    seconds = int(seconds)
    hours, rest = divmod(seconds, 3600)
    return f"{hours}h {rest // 60:02d}m" if hours else f"{rest // 60}m"


def temperature(current, target) -> str | None:
    now, goal = number(current), number(target)
    if now is None:
        return None
    return f"{now:.0f} / {goal:.0f} C" if goal else f"{now:.0f} C"


def toward(current, target) -> float | None:
    """How far a heater is to its target, as a percentage (None when it is not heating)."""
    now, goal = number(current), number(target)
    if now is None or not goal or goal <= 0:
        return None
    return max(0.0, min(100.0, 100 * now / goal))


def fetch(host: str, serial: str, check_code: str) -> dict:
    """The ``detail`` object, or raises OSError/ValueError (unreachable, rejected, not JSON)."""
    request = urllib.request.Request(
        f"http://{host}:8898/detail",
        data=json.dumps({"serialNumber": serial, "checkCode": check_code}).encode(),
        headers={"Content-Type": "application/json"})
    with urllib.request.urlopen(request, timeout=TIMEOUT_SECONDS) as response:
        body = json.load(response)
    if body.get("code") != 0 or not isinstance(body.get("detail"), dict):
        raise PermissionError(f"printer answered code {body.get('code')}")
    return body["detail"]


FRAME_LIMIT_BYTES = 400_000
CAMERA_ID = "printer"
CAMERA_STATE_TOPIC = f"panel/v1/state/camera/{CAMERA_ID}"


def stream_url(host: str, detail: dict) -> str:
    """The printer's MJPEG address. Only the port is taken from the printer's own answer: the
    host is always the configured one, so a reply can never point the gateway elsewhere."""
    port = 8080
    try:
        reported = int(urllib.parse.urlparse(str(detail.get("cameraStreamUrl") or "")).port or port)
        port = reported if 1024 <= reported <= 65535 else port
    except ValueError:
        pass
    return f"http://{host}:{port}/?action=stream"


def first_frame(url: str) -> bytes:
    """Read an MJPEG (multipart/x-mixed-replace) stream until one whole JPEG has arrived."""
    buffer = b""
    with urllib.request.urlopen(url, timeout=TIMEOUT_SECONDS + 2) as response:
        while len(buffer) < FRAME_LIMIT_BYTES:
            chunk = response.read(4096)
            if not chunk:
                break
            buffer += chunk
            start = buffer.find(b"\xff\xd8")
            if start < 0:
                buffer = buffer[-3:]  # keep a split marker, drop headers
                continue
            length = re.search(rb"Content-Length:\s*(\d{1,7})", buffer[:start], re.I)
            end = start + int(length.group(1)) if length else buffer.find(b"\xff\xd9", start + 2) + 2
            if end > start + 2 and len(buffer) >= end and buffer[end - 2:end] == b"\xff\xd9":
                return buffer[start:end]
    raise ValueError("no complete frame in the printer stream")


class PrinterCamera(cameras.CameraSource):
    """The printer's built-in camera, read only when the panel asks for a still."""

    def __init__(self, host: str, serial: str, check_code: str):
        self.host, self.serial, self.check_code = host, serial, check_code

    def fetch_jpeg(self) -> bytes:
        try:
            detail = fetch(self.host, self.serial, self.check_code)
        except PermissionError as exc:
            raise ValueError(str(exc)) from exc  # wrong code: not "unreachable"
        if not detail.get("cameraStreamUrl"):
            raise ValueError("the printer reports no camera")
        return first_frame(stream_url(self.host, detail))


def idle_summary(observed: str, headline: str = "Switched off", level: str = "idle") -> dict:
    return devices.summary("online", observed, level=level, headline=headline)


def summarize(detail: dict, observed: str) -> tuple[dict, str, float | None]:
    """(device summary, the printer's own status word, progress percent while a job is shown)."""
    status = str(detail.get("status", "")).lower()
    progress = number(detail.get("printProgress"))
    percent = None if progress is None else max(0.0, min(100.0, 100 * progress))
    remaining = number(detail.get("estimatedTime"))
    left = clock_text(remaining) if status == "printing" and remaining else None
    name = " ".join(str(detail.get("printFileName") or "").split())
    layer, layers = number(detail.get("printLayer")), number(detail.get("targetPrintLayer"))

    level = "ok"
    shown = percent if status in ("printing", "pausing", "pause", "canceling", "cancel", "completed") else None
    if status == "printing":
        headline = f"Printing {percent:.0f}%" + (f" - {left} left" if left else "") if percent is not None else "Printing"
    elif status == "heating":
        headline = "Heating up"
    elif status in ("pause", "pausing"):
        headline, level = (f"Paused at {percent:.0f}%" if percent is not None else "Paused"), "warn"
    elif status in ("cancel", "canceling"):
        headline, level = "Print cancelled", "warn"
    elif status == "completed":
        headline = "Finished"
    elif status == "error":
        code = " ".join(str(detail.get("errorCode") or "").split())[:20]
        headline, level = f"Error {code}".strip(), "bad"
    elif status == "ready":
        headline = "Ready"
    else:  # busy, calibrating, receiving a file, or a status this code has not met
        headline = "Busy"

    nozzle = (detail.get("rightTemp"), detail.get("rightTargetTemp"))
    bed = (detail.get("platTemp"), detail.get("platTargetTemp"))
    active_job = status in ("printing", "pausing", "pause", "completed", "canceling")
    facts = [
        devices.fact("File", name[:40] if active_job else None),
        devices.fact("Layer", f"{layer:.0f} / {layers:.0f}" if active_job and layer is not None and layers else None),
        devices.fact("Remaining", left),
        devices.fact("Nozzle", temperature(*nozzle)),
        devices.fact("Bed", temperature(*bed)),
        devices.fact("Fan", f"{number(detail.get('coolingFanSpeed')):.0f}%"
                     if status == "printing" and number(detail.get("coolingFanSpeed")) is not None else None),
        devices.fact("Firmware", detail.get("firmwareVersion")),
    ]
    gauges = [
        devices.gauge("PRINT", shown, kind="progress"),
        devices.gauge("NOZZLE", toward(*nozzle), kind="progress"),
        devices.gauge("BED", toward(*bed), kind="progress"),
    ]
    return devices.summary("online", observed, level=level, headline=headline, gauges=gauges,
                           facts=facts), status, shown


def poll_delay(status: str | None) -> int:
    if status is None:
        return POLL_OFF_SECONDS
    return POLL_ACTIVE_SECONDS if status in ACTIVE else POLL_READY_SECONDS


def run(client, publish, stopped: Event, host: str, serial: str, check_code: str) -> None:
    """Poll the printer and publish its device summary until stopped."""
    history = devices.RingHistory(("PRINT",))
    last_status: str | None = None
    failures = 0
    complained = False
    camera_online: bool | None = None
    camera_sent = 0.0
    while not stopped.is_set():
        observed = devices.iso(time.time())
        shown = None
        has_camera = False
        try:
            detail = fetch(host, serial, check_code)
            has_camera = bool(detail.get("cameraStreamUrl"))
            summary, status, shown = summarize(detail, observed)
            last_status, failures, complained = status, 0, False
        except PermissionError as exc:
            if not complained:  # the settings are wrong or LAN-only mode is off; say so once
                LOG.warning("Printer refused the request (%s)", exc)
                complained = True
            summary = idle_summary(observed, "Check code or LAN mode", "warn")
            last_status = None
        except (OSError, ValueError) as exc:  # off, unplugged or busy: normal for this device
            failures += 1
            if last_status in ACTIVE and failures < LOST_AFTER_FAILURES:
                stopped.wait(POLL_ACTIVE_SECONDS)
                continue
            if last_status in ACTIVE:
                summary = devices.summary("stale", observed, level="warn", headline="No reply from printer")
            else:
                summary = idle_summary(observed)
                last_status = None
            LOG.debug("Printer unreachable (%s)", type(exc).__name__)
        if client.is_connected():
            online = has_camera
            if online != camera_online or time.monotonic() - camera_sent > 300:
                camera_online, camera_sent = online, time.monotonic()
                publish(client, CAMERA_STATE_TOPIC,
                        json.dumps(cameras.availability_state(online, observed), separators=(",", ":")))
            publish(client, devices.topic("printer"), json.dumps(summary, separators=(",", ":")))
            if history.add(time.time(), {"PRINT": shown}):
                publish(client, devices.history_topic("printer"),
                        json.dumps(history.payload(), separators=(",", ":")))
        stopped.wait(poll_delay(last_status))
