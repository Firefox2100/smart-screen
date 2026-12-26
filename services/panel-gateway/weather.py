"""Home Assistant weather summary for the panel.

Publishes one retained message to ``panel/v1/state/weather`` every ten minutes:

    {"status": "online|offline", "observed_at": "<UTC ISO>",
     "now": {"c": "rainy", "t": 11.2, "feels": 9.0, "hum": 87, "wind": 34, "gust": 60, "uv": 0},
     "hours": {"h": 19, "t": [24 x 5.1], "p": [24 x 0], "c": "nnccrr..."},
     "days": [up to 7 x {"d": "Sat", "hi": 11.6, "lo": 4.1, "p": 75, "c": "rainy"}]}

Temperatures are Celsius, wind km/h, ``p`` is the chance of rain in percent. ``hours`` holds consecutive
hours as parallel arrays (``h`` is the local hour of the first, so the panel needs no time zone, ``c`` one
character per hour, see ``HOUR_CODES``); this keeps the whole message under the panel's 1 KB limit.
``c`` elsewhere is a Home Assistant weather condition or ``unknown``. Fields a weather integration does
not provide are omitted or ``null``. Only the forecast of one
``weather.*`` entity is used, so any integration works.
"""

import json
import logging
import math
from datetime import datetime, timezone
from threading import Event
from zoneinfo import ZoneInfo

from ha_client import HA_ERRORS, HomeAssistant

LOG = logging.getLogger("panel-gateway.weather")
TOPIC = "panel/v1/state/weather"
POLL_SECONDS = 600
HOURS = 24
DAYS = 7

CONDITIONS = {"clear-night", "cloudy", "exceptional", "fog", "hail", "lightning", "lightning-rainy",
              "partlycloudy", "pouring", "rainy", "snowy", "snowy-rainy", "sunny", "windy", "windy-variant"}
HOUR_CODES = {"sunny": "s", "clear-night": "n", "partlycloudy": "p", "cloudy": "c", "rainy": "r", "pouring": "R",
              "snowy": "w", "snowy-rainy": "x", "hail": "x", "lightning": "t", "lightning-rainy": "t",
              "fog": "f", "windy": "d", "windy-variant": "d"}
MAX_BYTES = 1000  # the panel drops anything of 1 KB or more
WIND_TO_KMH = {"km/h": 1.0, "mph": 1.609344, "m/s": 3.6, "kn": 1.852, "ft/s": 1.09728}


def _number(value, minimum, maximum, digits=1):
    try:
        number = float(value)
    except (TypeError, ValueError):
        return None
    if not math.isfinite(number) or not minimum <= number <= maximum:
        return None
    return round(number, digits) if digits else int(round(number))


def _celsius(value, unit):
    number = _number(value, -100, 300)
    if number is None:
        return None
    return _number((number - 32) * 5 / 9 if unit == "°F" else number, -90, 70)


def _kmh(value, unit):
    number = _number(value, 0, 1000, 3)
    factor = WIND_TO_KMH.get(unit or "km/h")
    return None if number is None or factor is None else _number(number * factor, 0, 500, 0)


def _condition(value):
    return value if value in CONDITIONS else "unknown"


def _local(stamp, tz):
    try:
        return datetime.fromisoformat(str(stamp).replace("Z", "+00:00")).astimezone(tz)
    except ValueError:
        return None


def _put(target: dict, key: str, value) -> None:
    if value is not None:
        target[key] = value


def build(state: dict | None, hourly: list, daily: list, tz: ZoneInfo, now: datetime) -> dict:
    """Pure summary builder from the entity state and its hourly and daily forecasts."""
    result: dict = {"status": "offline", "observed_at": now.astimezone(timezone.utc).isoformat(timespec="seconds")}
    attributes = (state or {}).get("attributes", {})
    if not state or state.get("state") in ("unavailable", "unknown", None):
        return result
    unit = attributes.get("temperature_unit")
    wind_unit = attributes.get("wind_speed_unit")
    current = {"c": _condition(state["state"])}
    _put(current, "t", _celsius(attributes.get("temperature"), unit))
    _put(current, "feels", _celsius(attributes.get("apparent_temperature"), unit))
    _put(current, "hum", _number(attributes.get("humidity"), 0, 100, 0))
    _put(current, "wind", _kmh(attributes.get("wind_speed"), wind_unit))
    _put(current, "gust", _kmh(attributes.get("wind_gust_speed"), wind_unit))
    _put(current, "uv", _number(attributes.get("uv_index"), 0, 20, 0))
    if "t" in current:
        result["status"] = "online"
    result["now"] = current

    first = now.astimezone(tz).replace(minute=0, second=0, microsecond=0)
    hours = {"t": [], "p": [], "c": ""}
    previous = None
    for item in hourly:
        when = _local(item.get("datetime"), tz)
        if when is None or when < first:
            continue
        if previous is not None and (when - previous).total_seconds() != 3600:
            break  # the arrays assume consecutive hours
        if previous is None:
            hours["h"] = when.hour
        previous = when
        hours["t"].append(_celsius(item.get("temperature"), unit))
        hours["p"].append(_number(item.get("precipitation_probability"), 0, 100, 0))
        hours["c"] += HOUR_CODES.get(item.get("condition"), "?")
        if len(hours["c"]) == HOURS:
            break
    result["hours"] = hours

    days = []
    for item in daily:
        when = _local(item.get("datetime"), tz)
        if when is None or when.date() < now.astimezone(tz).date():
            continue
        entry = {"d": when.strftime("%a"), "c": _condition(item.get("condition"))}
        _put(entry, "hi", _celsius(item.get("temperature"), unit))
        _put(entry, "lo", _celsius(item.get("templow"), unit))
        _put(entry, "p", _number(item.get("precipitation_probability"), 0, 100, 0))
        days.append(entry)
        if len(days) == DAYS:
            break
    result["days"] = days
    while len(json.dumps(result, separators=(",", ":"))) >= MAX_BYTES and days:
        days.pop()
    return result


def _forecast(call, entity: str, kind: str) -> list:
    """One forecast list, or [] when the integration does not support that kind."""
    try:
        answer = call({"type": "call_service", "domain": "weather", "service": "get_forecasts",
                       "service_data": {"type": kind}, "target": {"entity_id": entity},
                       "return_response": True})
        return answer["response"][entity]["forecast"]
    except (ValueError, KeyError, TypeError):
        return []


def fetch(ha: HomeAssistant, entity: str) -> dict:
    """One short session: config, the entity's state, then both forecasts."""
    with ha.commands() as call:
        tz = ZoneInfo(call({"type": "get_config"})["time_zone"])
        state = next((item for item in call({"type": "get_states"}) if item["entity_id"] == entity), None)
        hourly = _forecast(call, entity, "hourly")
        daily = _forecast(call, entity, "daily")
    return build(state, hourly, daily, tz, datetime.now(tz))


def run(ha: HomeAssistant, entity: str, client, publish, stopped: Event) -> None:
    """Poll Home Assistant and publish the retained summary."""
    while not stopped.is_set():
        connected = client.is_connected()
        if connected:
            try:
                payload = fetch(ha, entity)
                LOG.info("Published weather summary (%s)", payload["status"])
            except HA_ERRORS as exc:
                LOG.warning("Weather unavailable (%s)", type(exc).__name__)
                payload = {"status": "offline",
                           "observed_at": datetime.now(timezone.utc).isoformat(timespec="seconds")}
            publish(client, TOPIC, json.dumps(payload, separators=(",", ":"), allow_nan=False))
        stopped.wait(POLL_SECONDS if connected else 5)
