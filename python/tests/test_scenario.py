from voip_utility import Endpoint, Scenario
from voip_utility.results import CommandResult


def _ivr_scenario():
    return (
        Scenario("IVR",
                 caller=Endpoint("alice", "sip:8000@pbx"),
                 receiver=Endpoint("bob", auto_answer=True))
        .make_call(expect="accepted", timeout_ms=10000)
        .expect_state("connected", max_ms=5000)
        .expect_audio(min_level_db=-35, min_duration_ms=1500, window_ms=8000)
        .send_dtmf("1", inter_digit_ms=150)
        .play_audio("three_beeps.wav", role="receiver")
        .expect_beep(count=3, frequency=1000, tolerance=150, window_ms=10000)
        .expect_hangup(max_ms=30000)
    )


def test_scenario_structure():
    d = _ivr_scenario().to_dict()
    assert d["name"] == "IVR"
    assert d["caller"] == {"account": "alice", "uri": "sip:8000@pbx"}
    assert d["receiver"] == {"account": "bob", "auto_answer": True}
    assert "steps" in d
    actions = [s["action"] for s in d["steps"]]
    assert actions == [
        "make_call", "expect_state", "expect_audio", "send_dtmf",
        "play_audio", "expect_beep", "expect_hangup",
    ]


def test_role_only_emitted_for_receiver():
    steps = _ivr_scenario().to_dict()["steps"]
    make_call = steps[0]
    play_audio = steps[4]
    assert "role" not in make_call            # caller is the default
    assert play_audio["role"] == "receiver"


def test_none_params_dropped():
    step = Scenario("x", Endpoint("a", "sip:b")).make_call().to_dict()["steps"][0]
    # timeout_ms/label were None -> not present
    assert step == {"action": "make_call", "expect": "accepted"}


def test_empty_scenario_raises():
    import pytest
    with pytest.raises(ValueError, match="no steps"):
        Scenario("x", Endpoint("a", "sip:b")).to_dict()


class _FakeClient:
    """Captures run_test and returns canned JSONL events."""

    def __init__(self, events, ok=True, rc=0):
        self.events = events
        self.ok = ok
        self.rc = rc
        self.last_scenario = None

    def run_test(self, scenario, timeout=None, json_output=True):
        self.last_scenario = scenario
        return CommandResult(command="test", ok=self.ok, returncode=self.rc,
                             stdout="", stderr="", events=self.events)


def test_run_parses_step_results():
    events = [
        {"type": "step_started", "step": "make_call"},
        {"type": "step_completed", "step": "make_call", "passed": True},
        {"type": "step_completed", "step": "expect_beep", "passed": False,
         "reason": "only 2 beeps"},
        {"type": "test_completed", "test": "IVR", "passed": False},
    ]
    client = _FakeClient(events, ok=False, rc=1)
    result = _ivr_scenario().run(client)

    assert result.passed is False
    assert result.returncode == 1
    assert [s.name for s in result.steps] == ["make_call", "expect_beep"]
    assert result.failed_step.name == "expect_beep"
    assert result.failed_step.reason == "only 2 beeps"
    # The dict form was handed to the client.
    assert client.last_scenario["name"] == "IVR"
