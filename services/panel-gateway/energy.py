"""Home Assistant electricity and gas summary for the panel.

Publishes one retained message to ``panel/v1/state/energy`` every few minutes:

    {"status": "online|offline", "observed_at": "<UTC ISO>", "tariff": "Next Flex",
     "electricity": {"rate": 25.35, "standing": 51.45, "kwh": [14 x kWh|null], "cost": [14 x GBP|null]},
     "gas": {...same...}}

``kwh`` is the use per calendar day (Home Assistant's timezone), oldest first, ending today;
``rate`` and ``standing`` are in pence. ``cost`` is estimated from today's rate and standing
charge, so it is only exact for flat tariffs. Daily use comes from Home Assistant's long-term
statistics for the cumulative meter sensors, so no history is stored by the gateway and the
charts fill in from the day the sensors were added.
"""

import json
import logging
import math
from datetime import datetime, timedelta, timezone
from threading import Event
from zoneinfo import ZoneInfo

from ha_client import HA_ERRORS, HomeAssistant

LOG = logging.getLogger("panel-gateway.energy")
TOPIC = "panel/v1/state/energy"
DAYS = 14
POLL_SECONDS = 300

FUELS = ("electricity", "gas")


def _number(value, minimum, maximum):
    try:
        number = float(value)
    except (TypeError, ValueError):
        return None
    return number if math.isfinite(number) and minimum <= number <= maximum else None


def _state(states: dict, entity: str | None) -> str | None:
    state = states.get(entity or "", {}).get("state")
    return None if state in (None, "unknown", "unavailable", "") else state


def build(entities: dict, states: dict, statistics: dict, tz: ZoneInfo, now: datetime) -> dict:
    """Pure summary builder: ``states`` by entity id, ``statistics`` as Home Assistant returns it."""
    today = now.astimezone(tz).date()
    dates = [today - timedelta(days=DAYS - 1 - i) for i in range(DAYS)]
    result: dict = {"status": "offline", "observed_at": now.astimezone(timezone.utc).isoformat(timespec="seconds")}
    tariff = _state(states, entities.get("tariff"))
    if tariff and len(tariff) <= 24:
        result["tariff"] = tariff
    for fuel in FUELS:
        by_date = {}
        for item in statistics.get(entities.get(fuel, ""), []):
            start, change = item.get("start"), _number(item.get("change"), 0, 100000)
            if start is None or change is None:
                continue
            seconds = start / 1000 if start > 1e11 else start
            by_date[datetime.fromtimestamp(seconds, tz).date()] = change
        rate = _number(_state(states, entities.get(f"{fuel}_rate")), 0, 10)  # GBP/kWh
        standing = _number(_state(states, entities.get(f"{fuel}_standing")), 0, 100)  # GBP/day
        rate_p = None if rate is None else round(rate * 100, 2)
        standing_p = None if standing is None else round(standing * 100, 2)
        kwh = [round(by_date[d], 2) if d in by_date else None for d in dates]
        cost = [None if value is None or rate_p is None else
                round((value * rate_p + (standing_p or 0)) / 100, 2) for value in kwh]
        if rate_p is not None or any(value is not None for value in kwh):
            result["status"] = "online"
        result[fuel] = {"rate": rate_p, "standing": standing_p, "kwh": kwh, "cost": cost}
    return result


def fetch(ha: HomeAssistant, entities: dict) -> dict:
    """One short session: config, current states, then daily statistics."""
    with ha.commands() as call:
        tz = ZoneInfo(call({"type": "get_config"})["time_zone"])
        wanted = set(entities.values())
        states = {item["entity_id"]: item for item in call({"type": "get_states"})
                  if item["entity_id"] in wanted}
        now = datetime.now(tz)
        start = (now - timedelta(days=DAYS + 1)).replace(hour=0, minute=0, second=0, microsecond=0)
        statistic_ids = [entities[fuel] for fuel in FUELS if entities.get(fuel)]
        statistics = call({
            "type": "recorder/statistics_during_period",
            "start_time": start.isoformat(),
            "end_time": (now + timedelta(hours=1)).isoformat(),
            "statistic_ids": statistic_ids,
            "period": "day",
            "types": ["change"],
        }) if statistic_ids else {}
    return build(entities, states, statistics or {}, tz, now)


def run(ha: HomeAssistant, entities: dict, client, publish, stopped: Event) -> None:
    """Poll Home Assistant and publish the retained summary."""
    while not stopped.is_set():
        connected = client.is_connected()
        if connected:
            try:
                payload = fetch(ha, entities)
                LOG.info("Published energy summary (%s)", payload["status"])
            except HA_ERRORS as exc:
                LOG.warning("Energy data unavailable (%s)", type(exc).__name__)
                payload = {"status": "offline",
                           "observed_at": datetime.now(timezone.utc).isoformat(timespec="seconds")}
            publish(client, TOPIC, json.dumps(payload, separators=(",", ":"), allow_nan=False))
        stopped.wait(POLL_SECONDS if connected else 5)  # retry soon while the broker link is coming up
