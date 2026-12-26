import json
import unittest
from datetime import datetime
from zoneinfo import ZoneInfo

import weather

TZ = ZoneInfo("Europe/London")
NOW = datetime(2026, 12, 26, 20, 0, tzinfo=TZ)
STATE = {"state": "rainy", "attributes": {
    "temperature": 11.6, "temperature_unit": "°C", "apparent_temperature": 9.0, "humidity": 87,
    "wind_speed": 21.0, "wind_gust_speed": 34.0, "wind_speed_unit": "km/h", "uv_index": 0}}


def hour(i, **extra):
    return {"datetime": f"2026-12-26T{i % 24:02d}:00:00Z" if i < 24 else f"2026-12-27T{i - 24:02d}:00:00Z",
            "temperature": 5.0 + i, "precipitation_probability": 10, "condition": "sunny", **extra}


class WeatherTests(unittest.TestCase):
    def build(self, state=STATE, hourly=None, daily=None):
        return weather.build(state, [hour(i) for i in range(18, 60)] if hourly is None else hourly,
                             [{"datetime": f"2026-12-{26 + i}T07:00:00Z" if i < 6 else f"2027-01-0{i - 5}T07:00:00Z",
                               "temperature": 9.0, "templow": 3.0, "precipitation_probability": 40,
                               "condition": "rainy"} for i in range(10)] if daily is None else daily, TZ, NOW)

    def test_summary_is_bounded_and_complete(self):
        payload = self.build()
        self.assertEqual(payload["status"], "online")
        self.assertEqual(payload["now"], {"c": "rainy", "t": 11.6, "feels": 9.0, "hum": 87, "wind": 21,
                                          "gust": 34, "uv": 0})
        self.assertEqual((len(payload["hours"]["c"]), len(payload["days"])), (24, 7))
        self.assertEqual(payload["days"][0], {"d": "Sat", "c": "rainy", "hi": 9.0, "lo": 3.0, "p": 40})
        self.assertLess(len(json.dumps(payload, separators=(",", ":"))), 1000)  # the panel's message limit
        self.assertEqual(payload["hours"]["h"], 20)

    def test_units_are_converted(self):
        state = {"state": "sunny", "attributes": {"temperature": 50, "temperature_unit": "°F",
                                                   "wind_speed": 10, "wind_speed_unit": "mph"}}
        payload = self.build(state, [], [])
        self.assertEqual((payload["now"]["t"], payload["now"]["wind"]), (10.0, 16))

    def test_missing_fields_are_omitted_and_unknown_conditions_are_safe(self):
        payload = self.build(hourly=[{"datetime": "2026-12-26T21:00:00Z", "condition": "tornado"},
                                     {"datetime": "garbage"}], daily=[])
        self.assertEqual(payload["hours"], {"h": 21, "t": [None], "p": [None], "c": "?"})

    def test_unavailable_entity_is_offline(self):
        for state in (None, {"state": "unavailable", "attributes": {}}):
            self.assertEqual(self.build(state)["status"], "offline")

    def test_past_forecast_entries_are_dropped(self):
        payload = self.build(hourly=[hour(0), hour(19), hour(21)])
        self.assertEqual((payload["hours"]["h"], len(payload["hours"]["c"])), (21, 1))

    def test_a_gap_ends_the_hours(self):
        payload = self.build(hourly=[hour(21), hour(22), hour(25)])
        self.assertEqual(len(payload["hours"]["c"]), 2)


if __name__ == "__main__":
    unittest.main()
