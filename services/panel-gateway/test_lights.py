import unittest

from lights import light_state, matches, request_data


class LightCommandTests(unittest.TestCase):
    def test_color_confirmation_accepts_rounding_and_hue_wrap(self):
        on, data = request_data({"on": True, "brightness": 45, "hue": 359, "saturation": 80})
        state = {"available": True, "on": True, "brightness": 46, "hue": 1, "saturation": 81}
        self.assertTrue(matches(state, on, data))
        self.assertFalse(matches({**state, "hue": 90}, on, data))
        self.assertFalse(matches({**state, "on": False}, on, data))

    def test_colour_temperature_command_and_confirmation(self):
        on, data = request_data({"on": True, "brightness": 60, "kelvin": 2700})
        self.assertEqual(data, {"brightness_pct": 60, "color_temp_kelvin": 2700})
        state = {"available": True, "on": True, "brightness": 60, "kelvin": 2650}
        self.assertTrue(matches(state, on, data))
        self.assertFalse(matches({**state, "kelvin": 4000}, on, data))
        self.assertFalse(matches({k: v for k, v in state.items() if k != "kelvin"}, on, data))

    def test_state_reports_white_or_colour_mode(self):
        white = light_state({"s": "on", "a": {"color_mode": "color_temp", "color_temp_kelvin": 5515,
                                              "min_color_temp_kelvin": 2500, "max_color_temp_kelvin": 6500,
                                              "hs_color": [28.0, 12.7], "brightness": 255}}, "t")
        self.assertEqual((white["mode"], white["kelvin"], white["kmin"], white["kmax"]), ("white", 5515, 2500, 6500))
        colour = light_state({"s": "on", "a": {"color_mode": "hs", "hs_color": [120, 80]}}, "t")
        self.assertEqual((colour["mode"], colour["hue"]), ("color", 120))
        self.assertNotIn("mode", light_state({"s": "on", "a": {}}, "t"))

    def test_rejects_invalid_values(self):
        for request in ({"on": 1}, {"on": False, "brightness": 50},
                        {"on": True, "brightness": True}, {"on": True, "hue": 60},
                        {"on": True, "kelvin": 20}, {"on": True, "kelvin": 3000, "hue": 10, "saturation": 5},
                        {"on": False, "kelvin": 3000}):
            with self.subTest(request=request), self.assertRaises(ValueError):
                request_data(request)
