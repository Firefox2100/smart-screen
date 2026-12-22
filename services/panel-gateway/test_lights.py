import unittest

from lights import matches, request_data


class LightCommandTests(unittest.TestCase):
    def test_color_confirmation_accepts_rounding_and_hue_wrap(self):
        on, data = request_data({"on": True, "brightness": 45, "hue": 359, "saturation": 80})
        state = {"available": True, "on": True, "brightness": 46, "hue": 1, "saturation": 81}
        self.assertTrue(matches(state, on, data))
        self.assertFalse(matches({**state, "hue": 90}, on, data))
        self.assertFalse(matches({**state, "on": False}, on, data))

    def test_rejects_invalid_values(self):
        for request in ({"on": 1}, {"on": False, "brightness": 50},
                        {"on": True, "brightness": True}, {"on": True, "hue": 60}):
            with self.subTest(request=request), self.assertRaises(ValueError):
                request_data(request)
