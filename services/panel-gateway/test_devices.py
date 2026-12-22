import json
import time
import unittest

import devices
import grafana_metrics as gm
from home_assistant import router_state


def row(name, value, **labels):
    return {"metric": {"__name__": name, **labels}, "value": [0, str(value)]}


def fake_query(rows_by_selector):
    def query(expression):
        if expression.startswith("timestamp(up"):
            return [{"metric": {"instance": rows_by_selector["instance"]}, "value": [0, str(time.time())]}]
        if expression.startswith("100 * (1 - avg"):
            return [{"value": [0, "12.34"]}]
        if expression.startswith("100 * rate"):
            return [{"value": [0, "3.2"]}]
        for marker, rows in rows_by_selector["rows"].items():
            if marker in expression:
                return rows
        return []
    return query


def check(test, payload):
    test.assertLess(len(json.dumps(payload, separators=(",", ":"))), 900)
    test.assertLessEqual(len(payload["gauges"]), devices.MAX_GAUGES)
    test.assertLessEqual(len(payload["facts"]), devices.MAX_FACTS)
    for item in payload["facts"]:
        test.assertEqual(len(item), 2)


class DeviceSummaryTests(unittest.TestCase):
    def test_host_with_gpu(self):
        gib = 1024**3
        base = [row("up", 1, instance="ai"), row("node_load1", 0.5, instance="ai"),
                row("node_memory_MemTotal_bytes", 32 * gib, instance="ai"),
                row("node_memory_MemAvailable_bytes", 16 * gib, instance="ai"),
                row("node_filesystem_size_bytes", 500 * gib, instance="ai", mountpoint="/"),
                row("node_filesystem_avail_bytes", 250 * gib, instance="ai", mountpoint="/"),
                row("node_boot_time_seconds", time.time() - 90000, instance="ai")]
        gpu = [row("DCGM_FI_DEV_GPU_UTIL", 40), row("DCGM_FI_DEV_GPU_TEMP", 61),
               row("DCGM_FI_DEV_FB_USED", 2048), row("DCGM_FI_DEV_FB_FREE", 6144)]
        query = fake_query({"instance": "ai", "rows": {"node_load1": base, "nvidia_gpu": gpu}})
        payload = gm._host_summary(query, "ai", gpu=True, gpu_hostname="h")
        check(self, payload)
        self.assertEqual(payload["status"], "online")
        self.assertEqual([g["label"] for g in payload["gauges"]], ["CPU", "RAM", "VRAM"])
        self.assertEqual(payload["gauges"][1]["value"], 50.0)
        self.assertEqual(payload["gauges"][2]["value"], 25.0)
        self.assertIn(["Uptime", "1d 1h"], payload["facts"])

    def test_missing_values_are_null_and_dropped(self):
        payload = gm._pihole_summary(fake_query({"instance": "raspberrypi", "rows": {}}))
        check(self, payload)
        self.assertEqual(payload["status"], "offline")
        self.assertIsNone(devices.gauge("X", float("nan"))["value"])
        self.assertIsNone(devices.fact("a", None))

    def test_ups_on_battery_is_a_warning(self):
        rows = [row("up", 1, instance="synology-ups"),
                row("network_ups_tools_battery_charge", 80),
                row("network_ups_tools_ups_status", 1, flag="OB")]
        payload = gm._ups_summary(fake_query({"instance": "synology-ups", "rows": {"network_ups_tools": rows}}))
        check(self, payload)
        self.assertEqual((payload["level"], payload["headline"]), ("warn", "On battery"))
        self.assertEqual(payload["gauges"][0]["kind"], "level")

    def test_router_summary(self):
        cache = {"sensor.cpu": {"s": "12", "a": {"unit_of_measurement": "%"}},
                 "sensor.n": {"s": "9", "a": {"unit_of_measurement": "Devices"}}}
        payload = router_state(cache, {"cpu": "sensor.cpu", "devices": "sensor.n"}, "now")
        check(self, payload)
        self.assertEqual(payload["headline"], "Online - 9 devices")
        self.assertEqual(router_state({}, {"cpu": "sensor.cpu"}, "now")["status"], "offline")

    def test_history_aligns_samples_and_marks_gaps(self):
        step, count, end = devices.HISTORY_STEP_SECONDS, devices.HISTORY_POINTS, 1_000_000 * 300
        start = end - step * (count - 1)

        class Query:
            def range(self, expression, end_time, step_size, points):
                return [{"values": [[start, "10.4"], [start + 2 * step, "55.5"], [end, "99"],
                                    [end + step, "1"], [start + 3 * step, "nan"]]}]

        points = gm._history_points(Query(), "x", end)
        self.assertEqual(len(points), count)
        self.assertEqual((points[0], points[2], points[-1]), (10.4, 55.5, 99.0))
        self.assertIsNone(points[1])
        self.assertIsNone(points[3])
        payload = devices.history({"CPU": points, "RAM": [None] * count})
        self.assertEqual(payload["series"][0]["points"][:4], [10, -1, 56, -1])
        self.assertLess(len(json.dumps(devices.history({k: [100.0] * count for k in "ABC"}),
                                       separators=(",", ":"))), 800)

    def test_ring_history_samples_once_per_step(self):
        ring = devices.RingHistory(("CPU", "RAM"))
        self.assertTrue(ring.add(1000, {"CPU": 20, "RAM": None}))
        self.assertFalse(ring.add(1100, {"CPU": 30}))
        self.assertTrue(ring.add(1000 + devices.HISTORY_STEP_SECONDS, {"CPU": 30}))
        payload = ring.payload()
        self.assertEqual(payload["series"][0]["points"][-2:], [20, 30])
        self.assertEqual(payload["series"][1]["points"][-2:], [-1, -1])
        self.assertEqual(devices.history_topic("nas"), "panel/v1/state/devices/nas/history")

    def test_every_history_expression_is_nonempty(self):
        hosts = {"home-server": "hs", "ai-pc": "ai"}
        gm._CONTEXT.update(nas_volume="/volume2", asa_pool="3")
        for device_id in ("home-server", "ai-pc", "nas", "ups", "asa", "pihole"):
            expressions = gm._history_expressions(device_id, hosts, "gpu")
            self.assertTrue(expressions, device_id)
            self.assertLessEqual(len(expressions), devices.MAX_GAUGES)

    def test_topics(self):
        self.assertEqual(devices.topic("nas"), "panel/v1/state/devices/nas")
        with self.assertRaises(ValueError):
            devices.topic("x")


if __name__ == "__main__":
    unittest.main()
