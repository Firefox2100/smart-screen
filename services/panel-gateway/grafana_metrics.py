"""Bounded Prometheus summaries for hosts and infrastructure devices (see devices.py)."""

import json
import logging
import os
import re
import time
from threading import Event
from urllib.error import HTTPError, URLError
from urllib.parse import urlencode
from urllib.request import Request, urlopen

import devices

LOG = logging.getLogger("panel-gateway.grafana")
STALE_AFTER_SECONDS = 180
QUERY_TIMEOUT_SECONDS = 8


class PrometheusQuery:
    def __init__(self, url: str, instance_id: str, token: str):
        self.url = url.rstrip("/") + "/api/v1/query"
        self.auth = (instance_id, token)

    def __call__(self, expression: str) -> list[dict]:
        from base64 import b64encode

        credentials = b64encode(f"{self.auth[0]}:{self.auth[1]}".encode()).decode()
        request = Request(
            self.url + "?" + urlencode({"query": expression}),
            headers={"Authorization": f"Basic {credentials}", "Accept": "application/json"},
        )
        with urlopen(request, timeout=QUERY_TIMEOUT_SECONDS) as response:
            result = json.load(response)
        if result.get("status") != "success":
            raise ValueError("Prometheus query did not succeed")
        return result.get("data", {}).get("result", [])


    def range(self, expression: str, end: float, step: int, points: int) -> list[dict]:
        from base64 import b64encode

        credentials = b64encode(f"{self.auth[0]}:{self.auth[1]}".encode()).decode()
        start = end - step * (points - 1)
        request = Request(
            self.url + "_range?" + urlencode({"query": expression, "start": f"{start:.0f}",
                                              "end": f"{end:.0f}", "step": step}),
            headers={"Authorization": f"Basic {credentials}", "Accept": "application/json"},
        )
        with urlopen(request, timeout=QUERY_TIMEOUT_SECONDS) as response:
            result = json.load(response)
        if result.get("status") != "success":
            raise ValueError("Prometheus range query did not succeed")
        return result.get("data", {}).get("result", [])


def _value(rows: list[dict], metric: str, instance: str, *, mountpoint: str | None = None) -> float | None:
    for row in rows:
        labels = row.get("metric", {})
        if labels.get("__name__") != metric or labels.get("instance") != instance:
            continue
        if mountpoint is not None and labels.get("mountpoint") != mountpoint:
            continue
        try:
            return float(row["value"][1])
        except (KeyError, TypeError, ValueError):
            return None
    return None


def _gpu_values(rows: list[dict], name: str) -> list[float]:
    values = []
    for row in rows:
        if row.get("metric", {}).get("__name__") != name:
            continue
        try:
            values.append(float(row["value"][1]))
        except (KeyError, TypeError, ValueError):
            continue
    return values[:3]


def _sample_timestamp(rows: list[dict], instance: str) -> float | None:
    for row in rows:
        if row.get("metric", {}).get("instance") != instance:
            continue
        try:
            return float(row["value"][1])
        except (KeyError, TypeError, ValueError):
            return None
    return None


def _series(rows: list[dict], metric: str) -> list[dict]:
    return [row for row in rows if row.get("metric", {}).get("__name__") == metric]


def _series_value(row: dict) -> float | None:
    try:
        value = float(row["value"][1])
        return value if value == value and abs(value) != float("inf") else None
    except (KeyError, TypeError, ValueError):
        return None


def _history_points(query: PrometheusQuery, expression: str, end: float) -> list[float | None]:
    """One expression -> HISTORY_POINTS samples on the step grid ending at ``end`` (None = gap)."""
    step, count = devices.HISTORY_STEP_SECONDS, devices.HISTORY_POINTS
    rows = query.range(expression, end, step, count)
    points: list[float | None] = [None] * count
    start = end - step * (count - 1)
    for timestamp, raw in (rows[0].get("values", []) if rows else []):
        try:
            value, slot = float(raw), round((float(timestamp) - start) / step)
        except (TypeError, ValueError):
            continue
        if 0 <= slot < count and value == value and abs(value) != float("inf"):
            points[slot] = value
    return points


# Remembered from each device's latest summary so the history queries match its gauges.
_CONTEXT: dict[str, object] = {}


def _history_expressions(device_id: str, hosts: dict[str, str], gpu_hostname: str) -> dict[str, str]:
    """PromQL for each gauge of a device, keyed by the gauge label the summary uses."""
    if device_id in hosts:
        selector = f'job="integrations/node_exporter",instance="{hosts[device_id]}"'
        expressions = {
            "CPU": f'100 * (1 - avg(rate(node_cpu_seconds_total{{{selector},mode="idle"}}[5m])))',
            "RAM": f'100 * (1 - sum(node_memory_MemAvailable_bytes{{{selector}}}) '
                   f'/ sum(node_memory_MemTotal_bytes{{{selector}}}))',
        }
        if device_id == "ai-pc":
            gpu = f'job="integrations/nvidia_gpu",Hostname="{gpu_hostname}"'
            expressions["VRAM"] = (f'100 * sum(DCGM_FI_DEV_FB_USED{{{gpu}}}) / (sum(DCGM_FI_DEV_FB_USED{{{gpu}}}) '
                                   f'+ sum(DCGM_FI_DEV_FB_FREE{{{gpu}}}))')
        else:
            mount = f'{selector},mountpoint="/"'
            expressions["DISK"] = (f'max(100 * (1 - node_filesystem_avail_bytes{{{mount}}} '
                                   f'/ node_filesystem_size_bytes{{{mount}}}))')
        return expressions
    if device_id == "nas":
        selector = 'job="integrations/snmp/synology_nas",instance="synology_nas"'
        expressions = {"CPU": f'avg(hrProcessorLoad{{{selector}}})'}
        for label, name in (("RAM", "Physical memory"), ("DISK", _CONTEXT.get("nas_volume"))):
            if name:
                match = f'{selector},hrStorageDescr="{name}"'
                expressions[label] = f'100 * hrStorageUsed{{{match}}} / hrStorageSize{{{match}}}'
        return expressions
    if device_id == "ups":
        selector = 'job="integrations/nut",instance="synology-ups"'
        return {"BAT": f'network_ups_tools_battery_charge{{{selector}}}',
                "LOAD": f'network_ups_tools_ups_load{{{selector}}}'}
    if device_id == "asa":
        selector = 'job="integrations/snmp/cisco_asa",instance="cisco_asa"'
        expressions = {"CPU": f'avg(cpmCPUTotal1minRev{{{selector}}})'}
        if _CONTEXT.get("asa_pool"):
            match = f'{selector},cempMemPoolIndex="{_CONTEXT["asa_pool"]}"'
            expressions["MEM"] = (f'100 * cempMemPoolUsed{{{match}}} '
                                  f'/ (cempMemPoolUsed{{{match}}} + cempMemPoolFree{{{match}}})')
        return expressions
    if device_id == "pihole":
        selector = 'job="integrations/alloy",instance="raspberrypi"'
        return {"AGENT": f'100 * rate(alloy_resources_process_cpu_seconds_total{{{selector}}}[5m])'}
    return {}


def _publish_history(client, publish, query: PrometheusQuery, device_id: str,
                     hosts: dict[str, str], gpu_hostname: str) -> None:
    expressions = _history_expressions(device_id, hosts, gpu_hostname)
    if not expressions:
        return
    step = devices.HISTORY_STEP_SECONDS
    end = time.time() // step * step
    try:
        series = {label: _history_points(query, expression, end)
                  for label, expression in expressions.items()}
    except (HTTPError, URLError, TimeoutError, OSError, ValueError) as exc:
        LOG.warning("Grafana history unavailable for %s (%s)", device_id, type(exc).__name__)
        return
    publish(client, devices.history_topic(device_id),
            json.dumps(devices.history(series), separators=(",", ":")))


def _status(up: float | None, sample_time: float | None, now: float) -> str:
    if up is None or up < 1:
        return "offline"
    if sample_time is None or now - sample_time > STALE_AFTER_SECONDS:
        return "stale"
    return "online"


def _health(query: PrometheusQuery, rows: list[dict], selector: str, instance: str):
    """Return (status, observed ISO time, now) from the scrape's ``up`` series and sample age."""
    sample_time = _sample_timestamp(query(f'timestamp(up{{{selector}}})'), instance)
    now = time.time()
    up = next((value for row in _series(rows, "up")
               if (value := _series_value(row)) is not None), None)
    return _status(up, sample_time, now), devices.iso(sample_time or now), now


def _first(rows: list[dict], metric: str) -> float | None:
    return next((value for row in _series(rows, metric)
                 if (value := _series_value(row)) is not None), None)


def _mean(values: list[float]) -> float | None:
    return round(sum(values) / len(values), 1) if values else None


def _nas_summary(query: PrometheusQuery) -> dict:
    selector = 'job="integrations/snmp/synology_nas",instance="synology_nas"'
    names = "up|hrProcessorLoad|hrStorageDescr|hrStorageSize|hrStorageUsed|hrStorageAllocationUnits"
    rows = query(f'{{{selector},__name__=~"{names}"}}')
    status, observed, _ = _health(query, rows, selector, "synology_nas")

    cpu_values = [value for row in _series(rows, "hrProcessorLoad")
                  if (value := _series_value(row)) is not None]
    storages: dict[str, dict[str, float]] = {}
    for name in ("hrStorageDescr", "hrStorageSize", "hrStorageUsed", "hrStorageAllocationUnits"):
        for row in _series(rows, name):
            labels = row.get("metric", {})
            descr = labels.get("hrStorageDescr")
            if not descr and name == "hrStorageDescr":
                descr = labels.get("storage") or labels.get("hrStorageName")
            if not descr:
                continue
            value = _series_value(row)
            if value is not None and name != "hrStorageDescr":
                storages.setdefault(descr, {})[name] = value

    def storage_values(descr: str) -> tuple[float, float] | None:
        item = storages.get(descr)
        if not item or not all(key in item for key in
                               ("hrStorageSize", "hrStorageUsed", "hrStorageAllocationUnits")):
            return None
        return item["hrStorageSize"] * item["hrStorageAllocationUnits"], \
            item["hrStorageUsed"] * item["hrStorageAllocationUnits"]

    memory = storage_values("Physical memory")
    volumes = [(name, storage_values(name)) for name in storages
               if re.fullmatch(r"/volume\d+", name)]
    volumes = [(name, values) for name, values in volumes if values and values[0] > 0]
    disk_name, disk = max(volumes, key=lambda item: item[1][0]) if volumes else (None, None)
    _CONTEXT["nas_volume"] = disk_name
    memory_total, memory_used = memory if memory else (None, None)
    disk_total, disk_used = disk if disk else (None, None)
    to_gib = lambda value: None if value is None else value / 1024**3
    facts = [
        devices.fact("Memory", f"{to_gib(memory_used):.1f} / {to_gib(memory_total):.1f} GiB")
        if memory_total else None,
        devices.fact(disk_name or "Volume", f"{to_gib(disk_used):.1f} / {to_gib(disk_total):.1f} GiB")
        if disk_total else None,
    ]
    return devices.summary(status, observed, gauges=[
        devices.gauge("CPU", _mean(cpu_values)),
        # Synology uses spare RAM as cache, so high use is normal there.
        devices.gauge("RAM", devices.percent(memory_used, memory_total), warn=96, bad=99),
        devices.gauge("DISK", devices.percent(disk_used, disk_total), warn=85, bad=95),
    ], facts=facts)


UPS_STATES = (  # (NUT flags, state, headline, level), first match wins
    ({"FSD", "SD"}, "shutting_down", "Shutting down", "bad"),
    ({"LB"}, "low_battery", "Low battery", "bad"),
    ({"OVER"}, "overloaded", "Overloaded", "warn"),
    ({"RB"}, "replace_battery", "Replace battery", "warn"),
    ({"OFF"}, "off", "Off", "warn"),
    ({"BYPASS"}, "bypass", "Bypass", "warn"),
    ({"OB", "DISCHRG"}, "discharging", "On battery", "warn"),
    ({"CHRG"}, "charging", "Charging", "ok"),
    ({"CAL"}, "calibrating", "Calibrating", "ok"),
)


def _ups_summary(query: PrometheusQuery) -> dict:
    selector = 'job="integrations/nut",instance="synology-ups"'
    names = "up|network_ups_tools_battery_charge|network_ups_tools_battery_voltage|network_ups_tools_input_voltage|network_ups_tools_ups_load|network_ups_tools_ups_status"
    rows = query(f'{{{selector},__name__=~"{names}"}}')
    status, observed, _ = _health(query, rows, selector, "synology-ups")
    flags = {row.get("metric", {}).get("flag", "") for row in _series(rows, "network_ups_tools_ups_status")
             if (_series_value(row) or 0) > 0}
    charge = _first(rows, "network_ups_tools_battery_charge")
    if charge is not None and not 0 <= charge <= 100:
        charge = None

    headline, level = "Status unknown", "warn"
    if status == "online":
        for match, _, text, severity in UPS_STATES:
            if flags & match:
                headline, level = text, severity
                break
        else:
            if "OL" in flags:
                headline, level = ("Charged" if charge is not None and charge >= 99 else "On line"), "ok"
    voltage = lambda name: _first(rows, name)
    battery_v, input_v = voltage("network_ups_tools_battery_voltage"), voltage("network_ups_tools_input_voltage")
    return devices.summary(status, observed, level=level, headline=headline, gauges=[
        devices.gauge("BAT", charge, kind="level", warn=50, bad=25),
        devices.gauge("LOAD", _first(rows, "network_ups_tools_ups_load"), warn=80, bad=95),
    ], facts=[
        devices.fact("Battery", None if battery_v is None else f"{battery_v:.1f} V"),
        devices.fact("Input", None if input_v is None else f"{input_v:.0f} V"),
    ])


def _asa_summary(query: PrometheusQuery) -> dict:
    selector = 'job="integrations/snmp/cisco_asa",instance="cisco_asa"'
    names = "up|sysUpTime|cpmCPUTotal1minRev|cempMemPoolUsed|cempMemPoolFree|ifOperStatus"
    rows = query(f'{{{selector},__name__=~"{names}"}}')
    status, observed, _ = _health(query, rows, selector, "cisco_asa")

    cpu_values = [value for row in _series(rows, "cpmCPUTotal1minRev")
                  if (value := _series_value(row)) is not None and 0 <= value <= 100]
    pool_values: dict[str, dict[str, float]] = {}
    for name, key in (("cempMemPoolUsed", "used"), ("cempMemPoolFree", "free")):
        for row in _series(rows, name):
            value = _series_value(row)
            pool = row.get("metric", {}).get("cempMemPoolIndex")
            if pool and value is not None and value >= 0:
                pool_values.setdefault(pool, {})[key] = value
    pools = [(int(pool), item["used"], item["free"]) for pool, item in pool_values.items()
             if "used" in item and "free" in item and item["used"] + item["free"] > 0]
    pool_index, memory_used, memory_free = max(pools, key=lambda item: item[1] + item[2]) \
        if pools else (None, None, None)
    memory_total = memory_used + memory_free if memory_used is not None else None
    _CONTEXT["asa_pool"] = pool_index
    interfaces: dict[str, bool] = {}
    for row in _series(rows, "ifOperStatus"):
        name = row.get("metric", {}).get("ifName")
        value = _series_value(row)
        if name in {"outside", "inside", "server-port", "servers"} and value is not None:
            interfaces[name] = value == 1

    uptime = _first(rows, "sysUpTime")
    wan_down = interfaces.get("outside") is False
    mib = lambda value: value / 1024**2
    return devices.summary(
        status, observed, level="warn" if wan_down else "ok",
        headline="Online - WAN link down" if wan_down and status == "online" else None,
        gauges=[
            devices.gauge("CPU", _mean(cpu_values)),
            devices.gauge("MEM", devices.percent(memory_used, memory_total)),
        ],
        facts=[
            devices.fact("WAN (outside)", devices.updown(interfaces.get("outside"))),
            devices.fact("LAN (inside)", devices.updown(interfaces.get("inside"))),
            devices.fact("Server port", devices.updown(interfaces.get("server-port"))),
            devices.fact("Servers", devices.updown(interfaces.get("servers"))),
            devices.fact(f"Memory pool {pool_index}" if pool_index else "Memory pool",
                         f"{mib(memory_used):.0f} / {mib(memory_total):.0f} MiB" if memory_total else None),
            devices.fact("Uptime", devices.duration(uptime / 100 if uptime is not None else None)),
        ])


def _pihole_summary(query: PrometheusQuery) -> dict:
    selector = 'job="integrations/alloy",instance="raspberrypi"'
    rows = query(f'{{{selector},__name__=~"up|alloy_resources_process_resident_memory_bytes"}}')
    status, observed, _ = _health(query, rows, selector, "raspberrypi")
    cpu_rows = query(f'100 * rate(alloy_resources_process_cpu_seconds_total{{{selector}}}[5m])')
    cpu = _series_value(cpu_rows[0]) if cpu_rows else None
    memory = _value(rows, "alloy_resources_process_resident_memory_bytes", "raspberrypi")
    return devices.summary(
        status, observed, headline="Alloy online" if status == "online" else None,
        gauges=[devices.gauge("AGENT", cpu if cpu is not None and 0 <= cpu <= 100 else None)],
        facts=[
            devices.fact("Alloy memory", f"{memory / 1024**2:.1f} MiB" if memory is not None and memory >= 0 else None),
            devices.fact("Scope", "Collector only"),
        ])


def _host_summary(query: PrometheusQuery, instance: str, *, gpu: bool, gpu_hostname: str) -> dict:
    selector = f'job="integrations/node_exporter",instance="{instance}"'
    names = "node_load1|node_memory_MemTotal_bytes|node_memory_MemAvailable_bytes|node_filesystem_size_bytes|node_filesystem_avail_bytes|node_boot_time_seconds|up"
    base = query(f'{{{selector},__name__=~"{names}"}}')
    cpu_rows = query(f'100 * (1 - avg(rate(node_cpu_seconds_total{{{selector},mode="idle"}}[5m])))')
    status, observed, now = _health(query, base, selector, instance)

    total = _value(base, "node_memory_MemTotal_bytes", instance)
    available = _value(base, "node_memory_MemAvailable_bytes", instance)
    disk_total = _value(base, "node_filesystem_size_bytes", instance, mountpoint="/")
    disk_free = _value(base, "node_filesystem_avail_bytes", instance, mountpoint="/")
    boot = _value(base, "node_boot_time_seconds", instance)
    load = _value(base, "node_load1", instance)
    try:
        cpu = float(cpu_rows[0]["value"][1])
    except (IndexError, KeyError, TypeError, ValueError):
        cpu = None
    memory_used = total - available if total is not None and available is not None else None
    disk_used = disk_total - disk_free if disk_total and disk_free is not None else None
    gauges = [
        devices.gauge("CPU", cpu),
        devices.gauge("RAM", devices.percent(memory_used, total)),
    ]
    # Most useful first: a tile shows as many facts as it has room for.
    facts = [
        devices.fact("Load (1 min)", None if load is None else f"{load:.2f}"),
        devices.fact("Uptime", devices.duration(now - boot if boot is not None else None)),
        devices.fact("Memory", f"{memory_used / 1024**3:.1f} / {total / 1024**3:.1f} GiB"
                     if memory_used is not None else None),
        devices.fact("Root disk", f"{devices.percent(disk_used, disk_total):.0f}% of "
                     f"{disk_total / 1024**3:.0f} GiB" if disk_used is not None else None),
    ]
    if gpu:
        gpu_rows = query(f'{{job="integrations/nvidia_gpu",Hostname="{gpu_hostname}",__name__=~"DCGM_FI_DEV_GPU_UTIL|DCGM_FI_DEV_GPU_TEMP|DCGM_FI_DEV_FB_USED|DCGM_FI_DEV_FB_FREE"}}')
        util = _gpu_values(gpu_rows, "DCGM_FI_DEV_GPU_UTIL")
        temps = _gpu_values(gpu_rows, "DCGM_FI_DEV_GPU_TEMP")
        used = _gpu_values(gpu_rows, "DCGM_FI_DEV_FB_USED")  # MiB
        free = _gpu_values(gpu_rows, "DCGM_FI_DEV_FB_FREE")
        vram_total = sum(used + free) if used and len(used) == len(free) else None
        gauges.append(devices.gauge("VRAM", devices.percent(sum(used), vram_total) if used else None))
        facts[:0] = [
            devices.fact("GPU load", f"{sum(util) / len(util):.0f}%" if util else None),
            devices.fact("GPU temp", f"{max(temps):.0f} C" if temps else None),
        ]
        facts += [
            devices.fact("VRAM", f"{sum(used) / 1024:.1f} / {vram_total / 1024:.1f} GiB" if vram_total else None),
            devices.fact("GPUs", str(min(3, max(len(util), len(temps), len(used)))) if util or used else None),
        ]
    else:
        gauges.append(devices.gauge("DISK", devices.percent(disk_used, disk_total), warn=85, bad=95))
    return devices.summary(status, observed, gauges=gauges, facts=facts)


def _publish_device(client, publish, device_id: str, label: str, build, query) -> None:
    try:
        payload = build(query)
        if publish(client, devices.topic(device_id), json.dumps(payload, separators=(",", ":"))):
            LOG.info("Published Grafana metrics for %s (%s)", label, payload["status"])
    except (HTTPError, URLError, TimeoutError, OSError, ValueError) as exc:
        LOG.warning("Grafana metrics unavailable for %s (%s)", label, type(exc).__name__)


def run(client, publish, stopped: Event) -> None:
    """Poll Grafana and publish retained host and infrastructure summaries."""
    try:
        query = PrometheusQuery(
            os.environ["GRAFANA_QUERY_URL"],
            os.environ["GRAFANA_INSTANCE_ID"],
            os.environ["GRAFANA_GATEWAY_TOKEN"],
        )
        hosts = {
            "home-server": os.environ["GRAFANA_HOME_SERVER_INSTANCE"],
            "ai-pc": os.environ["GRAFANA_AI_PC_INSTANCE"],
        }
        gpu_hostname = os.environ["GRAFANA_AI_GPU_HOSTNAME"]
        period = max(15, min(300, int(os.environ.get("GRAFANA_POLL_SECONDS", "30"))))
        if any(not re.fullmatch(r"[A-Za-z0-9_.:-]+", value)
               for value in (*hosts.values(), gpu_hostname)):
            raise ValueError("Grafana metric label values contain unsupported characters")
    except (KeyError, ValueError):
        LOG.exception("Grafana metrics configuration is incomplete or invalid")
        return

    builders = [
        (key, key, lambda q, key=key, instance=instance: _host_summary(
            q, instance, gpu=key == "ai-pc", gpu_hostname=gpu_hostname))
        for key, instance in hosts.items()
    ] + [
        ("nas", "Synology NAS", _nas_summary),
        ("ups", "Synology UPS", _ups_summary),
        ("asa", "Cisco ASA", _asa_summary),
        ("pihole", "Pi-hole Alloy agent", _pihole_summary),
    ]
    next_history = 0.0
    while not stopped.is_set():
        if client.is_connected():
            for device_id, label, build in builders:
                _publish_device(client, publish, device_id, label, build, query)
            if time.monotonic() >= next_history:
                next_history = time.monotonic() + devices.HISTORY_STEP_SECONDS
                for device_id, _, _ in builders:
                    _publish_history(client, publish, query, device_id, hosts, gpu_hostname)
        stopped.wait(period)
