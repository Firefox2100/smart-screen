import math

STATE_TOPIC = "panel/v1/state/heating"
COMMAND_TOPIC = "panel/v1/command/heating"
RESULT_TOPIC = "panel/v1/response/heating"


def heating_state(data, observed):
    mode = data.get("s")
    if mode not in ("heat", "auto", "off"):
        return {"available": False}
    attrs = data.get("a", {})
    state = {"available": True, "mode": mode, "observed_at": observed}
    action = attrs.get("hvac_action")
    if action in ("heating", "idle", "off", "preheating"):
        state["action"] = action
    for key, name in (("current_temperature", "current"), ("temperature", "target"),
                      ("min_temp", "min"), ("max_temp", "max")):
        value = attrs.get(key)
        if type(value) in (float, int) and math.isfinite(value) and -50 <= value <= 150:
            state[name] = round(value * 10)
    return state


def target_allowed(state, target):
    return (state.get("mode") in ("heat", "auto") and "target" in state and
            "min" in state and "max" in state and state["min"] <= target <= state["max"] and
            target % 5 == 0)
