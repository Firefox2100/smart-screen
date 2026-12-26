import json
import unittest
from unittest.mock import Mock

import alerts
import devices
from alerts import AlertEngine


class Clock:
    def __init__(self, now=1_000_000.0):
        self.now = now

    def __call__(self):
        return self.now


def device(status="online", **extra):
    return json.dumps({"status": status, "observed_at": "2026-12-26T10:00:00+00:00", "gauges": [], **extra})


class AlertEngineTests(unittest.TestCase):
    def setUp(self):
        self.clock = Clock()
        self.engine = AlertEngine(clock=self.clock)

    def alerts(self):
        return self.engine.active()

    def test_nothing_wrong_means_no_alerts(self):
        self.engine.observe(devices.topic("nas"), device())
        self.assertEqual(self.alerts(), [])

    def test_offline_device_needs_to_stay_offline(self):
        self.engine.observe(devices.topic("nas"), device("offline"))
        self.assertEqual(self.alerts(), [])  # a blip is not an alert
        self.clock.now += 119
        self.assertEqual(self.alerts(), [])
        self.clock.now += 2
        (alert,) = self.alerts()
        self.assertEqual((alert["id"], alert["sev"], alert["t"]), ("offline-nas", "crit", "NAS is offline"))
        self.assertEqual(alert["at"], 1_000_120)  # when it became an alert, not when first seen

    def test_condition_clearing_resets_the_delay(self):
        topic = devices.topic("nas")
        self.engine.observe(topic, device("offline"))
        self.clock.now += 200
        self.assertEqual(len(self.alerts()), 1)
        self.engine.observe(topic, device())
        self.assertEqual(self.alerts(), [])
        self.engine.observe(topic, device("offline"))
        self.clock.now += 60
        self.assertEqual(self.alerts(), [])  # the 2 minutes start again

    def test_ups_on_battery_is_immediate_and_shows_charge(self):
        gauges = [{"label": "BAT", "value": 61.6}, {"label": "LOAD", "value": 30}]
        self.engine.observe(devices.topic("ups"), device(level="warn", headline="On battery", gauges=gauges))
        (alert,) = self.alerts()
        self.assertEqual((alert["id"], alert["sev"], alert["t"]), ("ups-battery", "crit", "UPS on battery, 62%"))

    def test_bad_level_uses_the_gateways_headline(self):
        self.engine.observe(devices.topic("home-server"), device(level="bad", headline="Disk 97% full"))
        self.clock.now += 301
        (alert,) = self.alerts()
        self.assertEqual(alert["t"], "Home server: Disk 97% full")

    def test_camera_battery_levels(self):
        topic = alerts.CAMERA_TOPIC
        self.engine.observe(topic, json.dumps({"battery_percent": 55}))
        self.assertEqual(self.alerts(), [])
        self.engine.observe(topic, json.dumps({"battery_percent": 15}))
        self.clock.now += 61
        self.assertEqual([(a["sev"], a["t"]) for a in self.alerts()],
                         [("warn", "Front door camera battery 15%")])
        self.engine.observe(topic, json.dumps({"battery_percent": 8}))
        self.assertEqual(self.alerts()[0]["sev"], "crit")

    def test_most_severe_first_then_newest_and_capped(self):
        self.engine.observe(alerts.HEATING_TOPIC, json.dumps({"available": False}))
        self.engine.observe(devices.topic("ups"), device(level="warn", headline="On battery"))
        self.clock.now += 300
        for index, device_id in enumerate(("nas", "asa")):
            self.engine.observe(devices.topic(device_id), device("offline"))
            self.clock.now += 130 + index
        order = [a["id"] for a in self.alerts()]
        self.assertEqual(order[:3], ["offline-asa", "offline-nas", "ups-battery"])
        self.assertEqual(order[3], "heating-unavailable")

        many = AlertEngine(rules=(lambda state: [alerts.Condition(f"c{i}", "info", "x") for i in range(20)],),
                           clock=self.clock)
        self.assertEqual(len(many.active()), alerts.MAX_ALERTS)

    def test_alert_leaves_by_itself_when_the_condition_clears(self):
        topic = devices.topic("ups")
        self.engine.observe(topic, device(level="warn", headline="On battery"))
        self.assertEqual([a["id"] for a in self.alerts()], ["ups-battery"])
        self.engine.wake.clear()
        self.engine.observe(topic, device(headline="Charging"))
        self.assertTrue(self.engine.wake.is_set())  # the publisher re-checks straight away
        self.assertEqual(self.alerts(), [])

    def test_dismissed_alert_stays_hidden_until_the_condition_clears(self):
        topic = devices.topic("ups")
        self.engine.observe(topic, device(level="warn", headline="On battery"))
        self.assertEqual(len(self.alerts()), 1)
        self.assertTrue(self.engine.dismiss("ups-battery"))
        self.assertEqual(self.alerts(), [])
        self.engine.observe(topic, device(headline="On line"))  # power back
        self.assertEqual(self.alerts(), [])
        self.engine.observe(topic, device(level="warn", headline="On battery"))  # a new outage
        self.assertEqual(len(self.alerts()), 1)

    def test_dismiss_all_and_unknown(self):
        self.engine.observe(devices.topic("ups"), device(level="warn", headline="On battery"))
        self.engine.observe(alerts.HEATING_TOPIC, json.dumps({"available": False}))
        self.clock.now += 400
        self.assertFalse(self.engine.dismiss("nothing-here"))
        self.assertTrue(self.engine.dismiss("all"))
        self.assertEqual(self.alerts(), [])

    def test_availability_is_plain_text(self):
        self.engine.observe(alerts.AVAILABILITY_TOPIC, "offline")
        self.clock.now += 121
        self.assertEqual([a["id"] for a in self.alerts()], ["ha-link"])
        self.engine.observe(alerts.AVAILABILITY_TOPIC, "online")
        self.assertEqual(self.alerts(), [])

    def test_unwatched_topics_and_bad_json_are_ignored(self):
        self.engine.observe("panel/v1/state/devices/nas/history", "{" * 10)
        self.engine.observe(devices.topic("nas"), "{not json")
        self.assertEqual(self.engine.state, {})

    def test_payload_is_small(self):
        for device_id in alerts.DEVICE_NAMES:
            self.engine.observe(devices.topic(device_id), device("offline"))
        self.clock.now += 200
        self.assertLess(len(self.engine.payload()), 900)
        self.assertEqual(json.loads(self.engine.payload())["alerts"][0]["sev"], "crit")


class CommandTests(unittest.TestCase):
    def test_parse_command(self):
        good = json.dumps({"id": "0a1b2c3d", "dismiss": "ups-battery"}).encode()
        self.assertEqual(alerts.parse_command(good), {"id": "0a1b2c3d", "dismiss": "ups-battery"})
        self.assertEqual(alerts.parse_command(json.dumps({"id": "0a1b2c3d", "dismiss": "all"}).encode())["dismiss"], "all")
        for bad in ({"id": "xyz", "dismiss": "all"}, {"id": "0a1b2c3d"}, {"id": "0a1b2c3d", "dismiss": "Bad Id"},
                    {"id": "0a1b2c3d", "dismiss": "a" * 30}, {"id": "0a1b2c3d", "dismiss": 5}):
            self.assertIsNone(alerts.parse_command(json.dumps(bad).encode()))
        self.assertIsNone(alerts.parse_command(b"not json"))

    def test_receive_queues_dismissal_and_ignores_retained(self):
        engine = AlertEngine()
        client = Mock()
        message = Mock(topic=alerts.COMMAND_TOPIC, retain=False,
                       payload=json.dumps({"id": "0a1b2c3d", "dismiss": "all"}).encode())
        engine.receive(client, None, message)
        self.assertEqual(engine.commands.get_nowait()["dismiss"], "all")
        message.retain = True
        engine.receive(client, None, message)
        self.assertTrue(engine.commands.empty())

    def test_watching_passes_through_and_observes(self):
        engine = AlertEngine()
        publish = Mock(return_value=True)
        watched = engine.watching(publish)
        self.assertTrue(watched("client", alerts.AVAILABILITY_TOPIC, "offline"))
        publish.assert_called_once_with("client", alerts.AVAILABILITY_TOPIC, "offline")
        self.assertEqual(engine.state[alerts.AVAILABILITY_TOPIC], "offline")


if __name__ == "__main__":
    unittest.main()
