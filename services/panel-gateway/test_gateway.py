import json
import time
import unittest
from threading import Event
from unittest.mock import Mock

from ha_client import HomeAssistant, websocket_url
from home_assistant import HomeAssistantStream, merge_entities, sensor_state
from lights import LightCommands, RESULT_TOPIC, STATE_TOPIC


class SubscriptionTests(unittest.TestCase):
    def test_merge_updates_attributes_without_losing_unchanged_values(self):
        cache = {}
        allowed = {"light.test"}
        merge_entities(cache, {"a": {
            "light.test": {"s": "on", "a": {"brightness": 100, "hs_color": [4, 75]}},
            "light.other": {"s": "off"},
        }}, allowed)
        merge_entities(cache, {"c": {
            "light.test": {"+": {"a": {"brightness": 200}}, "-": {"a": ["hs_color"]}},
        }}, allowed)
        self.assertEqual(cache, {"light.test": {"s": "on", "a": {"brightness": 200}}})
        merge_entities(cache, {"r": ["light.test"]}, allowed)
        self.assertEqual(cache, {})

    def test_sensor_values_and_tls_url(self):
        self.assertEqual(sensor_state({"s": "NaN"}, ("°C",), "now"), {"status": "unavailable"})
        value = sensor_state({"s": "21.5", "a": {"unit_of_measurement": "°C"}}, ("°C",), "now")
        self.assertEqual(value, {"value": 21.5, "unit": "°C", "status": "fresh", "observed_at": "now"})
        self.assertEqual(websocket_url("https://ha.test/base/"), "wss://ha.test/base/api/websocket")

    def test_service_ack_waits_for_subscribed_state_and_publishes_first(self):
        stopped, broker_ready = Event(), Event()
        commands = LightCommands({"bedroom": "light.test"})
        commands.pending.put((time.monotonic(), "bedroom", "01234567", False, {}))
        broker = Mock()
        broker.is_connected.return_value = True
        published = []
        broker.publish.side_effect = lambda topic, body, **_: published.append((topic, json.loads(body)))

        def publish(client, topic, body):
            if topic == STATE_TOPIC:
                published.append((topic, json.loads(body)))
            return True

        stream = HomeAssistantStream(HomeAssistant("http://ha.test", "token"), {}, commands, broker,
                                     publish, stopped, broker_ready)
        inbound = iter([
            {"type": "auth_required"},
            {"type": "auth_ok"},
            {"id": 1, "type": "event", "event": {"a": {"light.test": {"s": "on"}}}},
            {"id": 2, "type": "result", "success": True},
            {"id": 1, "type": "event", "event": {"c": {"light.test": {"+": {"s": "off"}}}}},
        ])

        def recv(**kwargs):
            message = next(inbound)
            if message.get("event", {}).get("c"):
                self.assertFalse(any(topic == RESULT_TOPIC for topic, _ in published))
                stopped.set()
            return json.dumps(message)

        socket = Mock()
        socket.recv.side_effect = recv
        stream.session(socket, {})
        calls = [json.loads(call.args[0]) for call in socket.send.call_args_list]
        self.assertEqual(calls[-1]["type"], "call_service")
        self.assertEqual(calls[-1]["service"], "turn_off")
        self.assertFalse(published[-2][1]["bedroom"]["on"])
        self.assertEqual(published[-1], (RESULT_TOPIC, {
            "light": "bedroom", "id": "01234567", "status": "confirmed",
        }))

    def test_disconnect_marks_cached_sensor_stale(self):
        stopped = Event()
        commands = LightCommands({"bedroom": "light.test"})
        broker = Mock()
        broker.is_connected.return_value = True
        delivered = []
        stream = HomeAssistantStream(HomeAssistant("http://ha.test", "token"), {}, commands, broker,
                                     lambda client, topic, body: delivered.append((topic, body)),
                                     stopped, Event())
        stream.climate = {"temperature": {"status": "fresh", "value": 22, "observed_at": "earlier"}}
        with unittest.mock.patch("ha_client.connect", side_effect=OSError("offline")):
            with unittest.mock.patch.object(stopped, "wait", side_effect=lambda delay: stopped.set()):
                stream.run()
        self.assertEqual(delivered[0][1], "offline")
        self.assertEqual(json.loads(delivered[1][1])["temperature"]["status"], "stale")
