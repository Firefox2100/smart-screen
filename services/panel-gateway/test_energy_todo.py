import json
import unittest
import unittest.mock
from datetime import datetime, timezone
from zoneinfo import ZoneInfo

import energy
import todo
from ha_client import HomeAssistant


class EnergyTests(unittest.TestCase):
    def test_daily_use_cost_and_gaps(self):
        tz = ZoneInfo("Europe/London")
        now = datetime(2026, 12, 18, 15, 0, tzinfo=tz)
        day = lambda d, v: {"start": int(datetime(2026, 12, d, tzinfo=tz).timestamp() * 1000), "change": v}
        entities = {"electricity": "sensor.e", "electricity_rate": "sensor.er", "electricity_standing": "sensor.es",
                    "gas": "sensor.g", "tariff": "sensor.t"}
        states = {"sensor.er": {"state": "0.25"}, "sensor.es": {"state": "0.5"}, "sensor.t": {"state": "Flex"}}
        payload = energy.build(entities, states, {"sensor.e": [day(17, 8.0), day(18, 2.5), day(16, None)]}, tz, now)
        self.assertEqual((payload["status"], payload["tariff"]), ("online", "Flex"))
        electricity = payload["electricity"]
        self.assertEqual((len(electricity["kwh"]), electricity["kwh"][-2:], electricity["rate"]), (14, [8.0, 2.5], 25.0))
        self.assertEqual(electricity["cost"][-2:], [2.5, 1.12])  # kWh x rate + standing charge
        self.assertEqual(electricity["kwh"][0], None)
        self.assertEqual(payload["gas"]["kwh"], [None] * 14)
        self.assertLess(len(json.dumps(payload)), 900)

    def test_nothing_known_is_offline(self):
        payload = energy.build({}, {}, {}, ZoneInfo("UTC"), datetime.now(timezone.utc))
        self.assertEqual(payload["status"], "offline")


class TodoTests(unittest.TestCase):
    def test_payload_orders_open_first_and_stays_small(self):
        items = [{"uid": str(i), "summary": f"Item {i} " + "x" * 40, "status": "completed" if i % 3 == 0 else "needs_action"}
                 for i in range(30)]
        payload, shown = todo.list_payload(0, "Shopping list", items)
        self.assertLessEqual(len(payload["items"]), todo.MAX_ITEMS)
        self.assertEqual([item["d"] for item in payload["items"]], sorted(item["d"] for item in payload["items"]))
        self.assertTrue(all(len(item["t"]) <= todo.MAX_TEXT for item in payload["items"]))
        self.assertLess(len(json.dumps(payload, ensure_ascii=False, separators=(",", ":")).encode()), 1000)
        self.assertEqual(len(shown), len(payload["items"]))

    def test_commands(self):
        good = json.dumps({"id": "0a1b2c3d", "slot": 0, "text": "Milk", "done": True}).encode()
        self.assertEqual(todo.parse_command(good, 1)["done"], True)
        self.assertEqual(todo.parse_command(json.dumps({"id": "0a1b2c3d", "slot": 0, "add": " Eggs\n "}).encode(), 1)["add"], "Eggs")
        for bad in ({"id": "x", "slot": 0, "add": "a"}, {"id": "0a1b2c3d", "slot": 1, "add": "a"},
                    {"id": "0a1b2c3d", "slot": 0, "add": "  "}, {"id": "0a1b2c3d", "slot": 0, "text": "a"}):
            self.assertIsNone(todo.parse_command(json.dumps(bad).encode(), 1))
        self.assertIsNone(todo.parse_command(b"not json", 1))

    def test_apply_resolves_text_to_item_and_rejects_stale(self):
        lists = todo.TodoLists(HomeAssistant("http://ha.test", "t"), ["todo.x"])
        calls = []
        lists.ha.rest = lambda path, body=None: calls.append((path, body))
        lists.published[0] = [{"uid": "u1", "t": "Milk", "d": False}]
        self.assertEqual(lists.apply({"slot": 0, "text": "Milk", "done": True, "id": "0a1b2c3d"}), "done")
        self.assertEqual(calls[-1], ("/api/services/todo/update_item",
                                     {"entity_id": "todo.x", "item": "u1", "status": "completed"}))
        self.assertEqual(lists.apply({"slot": 0, "text": "Bread", "done": True, "id": "0a1b2c3d"}), "failed")
        self.assertEqual(lists.apply({"slot": 0, "add": "Eggs", "id": "0a1b2c3d"}), "done")


class HomeAssistantClientTests(unittest.TestCase):
    def test_urls_keep_a_base_path_and_query(self):
        ha = HomeAssistant("https://ha.test/base/", "t")
        self.assertEqual(ha.websocket_url, "wss://ha.test/base/api/websocket")
        with unittest.mock.patch("ha_client.urlopen") as opened:
            response = opened.return_value.__enter__.return_value
            response.read.return_value = b'{"ok": 1}'
            self.assertEqual(ha.rest("/api/services/todo/get_items?return_response", {}), {"ok": 1})
            self.assertEqual(opened.call_args.args[0].full_url,
                             "https://ha.test/base/api/services/todo/get_items?return_response")

    def test_credentials_in_the_url_are_refused(self):
        with self.assertRaises(ValueError):
            HomeAssistant("http://user:pw@ha.test", "t")


if __name__ == "__main__":
    unittest.main()
