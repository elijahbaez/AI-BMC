from fastapi.testclient import TestClient

from collector import TelemetryStore, create_app, parse_telemetry_line


def test_parse_valid_telemetry_line() -> None:
    line = '{"state":"BURN_IN","delta_t":11.4,"intake_c":26.2,"exhaust_c":37.6,"anomaly":0.03,"fpga_cycles":1420}'
    sample = parse_telemetry_line(line)
    assert sample is not None
    assert sample.state == "BURN_IN"
    assert sample.delta_t == 11.4
    assert sample.fpga_cycles == 1420
    assert sample.anomaly == 0.03


def test_parse_rejects_non_telemetry() -> None:
    assert parse_telemetry_line("not json") is None
    assert parse_telemetry_line('{"pong":true}') is None


def test_collector_ingest_and_fault_recording() -> None:
    store = TelemetryStore(database_url=None)
    app = create_app(store=store, mode="none")
    client = TestClient(app)

    r1 = client.post("/api/ingest", json={"state": "BURN_IN", "delta_t": 12.5, "anomaly": 0.04, "vbus": True})
    assert r1.status_code == 200
    assert r1.json()["ok"] is True

    r2 = client.post(
        "/api/ingest",
        json={"state": "EMERGENCY_CUTOFF", "delta_t": 27.1, "exhaust_c": 61.0, "anomaly": 0.91, "fault": "THERMAL_DELTA_T"},
    )
    assert r2.status_code == 200

    tel = client.get("/api/telemetry").json()["items"]
    assert len(tel) == 2
    faults = client.get("/api/faults").json()["items"]
    assert len(faults) == 1
    assert faults[0]["fault"] == "THERMAL_DELTA_T"


def test_cmd_allowlist_and_sim_audio_dump() -> None:
    app = create_app(store=TelemetryStore(database_url=None), mode="sim")
    client = TestClient(app)

    bad = client.post("/api/cmd", json={"cmd": "RM_RF_ROOT"}).json()
    assert bad["ok"] is False

    dump = client.post("/api/cmd", json={"cmd": "AUDIO_DUMP"}).json()
    assert dump["ok"] is True
    assert len(dump["reply"]["features"]) == 64
