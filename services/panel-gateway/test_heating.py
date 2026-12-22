import time
import unittest
from threading import Event
from unittest.mock import Mock

from heating import heating_state, target_allowed
from ha_client import HomeAssistant
from home_assistant import HomeAssistantStream
from lights import LightCommands


class HeatingTests(unittest.TestCase):
    def test_reports_current_target_and_activity_separately(self):
        data = {"s": "heat", "a": {"current_temperature": 24.1, "temperature": 24,
                                    "min_temp": 5, "max_temp": 32, "hvac_action": "idle"}}
        state = heating_state(data, "now")
        self.assertEqual((state["current"], state["target"], state["action"]), (241, 240, "idle"))
        self.assertTrue(target_allowed(state, 235))
        for target in (45, 236, 325):
            self.assertFalse(target_allowed(state, target))
        self.assertFalse(target_allowed({**state, "mode": "off"}, 235))

    def test_sends_only_the_target_to_the_configured_entity(self):
        commands = LightCommands({}, "climate.test")
        commands.pending.put((time.monotonic(), "heating", "01234567", None, {"temperature": 21.5}))
        stream = HomeAssistantStream(HomeAssistant("http://ha.test", "token"), {}, commands, Mock(),
                                     Mock(), Event(), Event())
        socket = Mock()
        states = {"heating": {"mode": "auto", "target": 200, "min": 50, "max": 320}}
        pending = {}
        self.assertEqual(stream.send_action(socket, pending, 2, states), 3)
        socket.send.assert_called_once_with(
            '{"id": 2, "type": "call_service", "domain": "climate", "service": "set_temperature", '
            '"target": {"entity_id": "climate.test"}, "service_data": {"temperature": 21.5}}'
        )
        self.assertEqual(pending[2].light, "heating")
