"""Unified, bounded device summary shared by every monitored device.

Each device publishes one retained JSON object to ``panel/v1/state/devices/<id>``:

    {"status": "online|stale|offline", "observed_at": "<UTC ISO>",
     "level": "ok|warn|bad|idle",         # optional; judgement the panel cannot derive; idle = not in use
     "headline": "Online - 4 devices",    # optional status line (<= 40 chars)
     "gauges": [{"label": "CPU", "value": 12.3, "kind": "load", "warn": 80, "bad": 90}],
     "facts": [["Root disk", "41% of 457 GiB"]]}

Gauges are 0-100 percentages (``null`` means unavailable); ``kind`` is ``load`` (high is
bad, the default), ``level`` (low is bad, e.g. a battery) or ``progress`` (neutral: never turns
amber or red, e.g. a print job). ``warn`` and ``bad`` override the default thresholds. A device
that is switched off on purpose publishes ``level: idle`` (shown grey, never an alert).
The gateway words the facts, so the panel has no per-device code.
"""

import math
from datetime import datetime, timezone

TOPIC_PREFIX = "panel/v1/state/devices/"
DEVICE_IDS = ("home-server", "ai-pc", "nas", "ups", "asa", "pihole", "router", "printer")
# Per-device topics used before the unified contract; cleared so stale retained copies go away.
LEGACY_TOPICS = (
    "panel/v1/state/devices/host/home-server",
    "panel/v1/state/devices/host/ai-pc",
    "panel/v1/state/devices/nas/synology",
    "panel/v1/state/devices/ups/synology",
    "panel/v1/state/devices/firewall/cisco-asa",
    "panel/v1/state/devices/network/pi-hole",
    "panel/v1/state/devices/network/asus-router",
)
MAX_GAUGES = 3
MAX_FACTS = 8
HISTORY_POINTS = 48
HISTORY_STEP_SECONDS = 300  # 48 points x 5 min = the last four hours


def topic(device_id: str) -> str:
    if device_id not in DEVICE_IDS:
        raise ValueError("unknown device id")
    return TOPIC_PREFIX + device_id


def history_topic(device_id: str) -> str:
    return topic(device_id) + "/history"


def history(series: dict[str, list[int]], step: int = HISTORY_STEP_SECONDS) -> dict:
    """Recent gauge history, oldest first: whole percents, -1 where no sample exists.

    Published retained to ``<device topic>/history``, at most three series of 48 points, so
    the panel can draw a chart as soon as it connects. Series are matched to gauges by label.
    """
    return {"step": step, "series": [
        {"label": label[:7], "points": [max(-1, min(100, round(v))) if v is not None else -1
                                        for v in points[-HISTORY_POINTS:]]}
        for label, points in list(series.items())[:MAX_GAUGES]]}


class RingHistory:
    """In-memory history for a device the gateway samples itself (no Prometheus source)."""

    def __init__(self, labels: tuple[str, ...], step: int = HISTORY_STEP_SECONDS):
        self.step = step
        self.series = {label: [None] * HISTORY_POINTS for label in labels}
        self.next_sample = 0.0

    def add(self, now: float, values: dict) -> bool:
        """Record one sample per step; returns True when a new point was added."""
        if now < self.next_sample:
            return False
        self.next_sample = now + self.step
        for label, points in self.series.items():
            points.append(_number(values.get(label)))
            del points[0]
        return True

    def payload(self) -> dict:
        return history(self.series, self.step)


def iso(timestamp: float) -> str:
    return datetime.fromtimestamp(timestamp, timezone.utc).isoformat(timespec="seconds")


def _number(value) -> float | None:
    if isinstance(value, bool) or not isinstance(value, (int, float)) or not math.isfinite(value):
        return None
    return float(value)


def gauge(label: str, value, *, kind: str = "load", warn: float | None = None,
          bad: float | None = None) -> dict:
    number = _number(value)
    result = {"label": label[:7], "value": None if number is None else round(max(0.0, min(100.0, number)), 1)}
    if kind != "load":
        result["kind"] = kind
    if warn is not None:
        result["warn"] = warn
    if bad is not None:
        result["bad"] = bad
    return result


def fact(label: str, value) -> list[str] | None:
    """A label/value line, or None when the value is missing so callers can pass it through."""
    if value is None or value == "":
        return None
    return [label[:16], str(value)[:40]]


def summary(status: str, observed: str, *, level: str = "ok", headline: str | None = None,
            gauges=(), facts=()) -> dict:
    result = {"status": status, "observed_at": observed}
    if level != "ok":
        result["level"] = level
    if headline:
        result["headline"] = headline[:40]
    result["gauges"] = list(gauges)[:MAX_GAUGES]
    result["facts"] = [item for item in facts if item][:MAX_FACTS]
    return result


def percent(used: float | None, total: float | None) -> float | None:
    if used is None or not total:
        return None
    return round(100 * used / total, 1)


def gib(value: float | None) -> str | None:
    return None if value is None else f"{value:.1f} GiB"


def duration(seconds: float | None) -> str | None:
    if seconds is None or seconds < 0:
        return None
    days, rest = divmod(int(seconds), 86400)
    hours, rest = divmod(rest, 3600)
    minutes = rest // 60
    if days:
        return f"{days}d {hours}h"
    return f"{hours}h {minutes}m" if hours else f"{minutes}m"


def updown(value: bool | None) -> str | None:
    return None if value is None else ("up" if value else "down")
