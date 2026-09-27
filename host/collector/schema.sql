CREATE TABLE IF NOT EXISTS telemetry_samples (
    id BIGSERIAL PRIMARY KEY,
    ts TIMESTAMPTZ NOT NULL DEFAULT NOW(),
    state TEXT NOT NULL,
    intake_c REAL NOT NULL,
    exhaust_c REAL NOT NULL,
    delta_t REAL NOT NULL,
    anomaly REAL NOT NULL,
    pred_class TEXT NOT NULL DEFAULT 'NORMAL',
    backend TEXT NOT NULL DEFAULT 'LOCAL_ESP_NN',
    fpga_cycles INTEGER NOT NULL DEFAULT 0,
    vbus BOOLEAN NOT NULL DEFAULT FALSE,
    fault TEXT NOT NULL DEFAULT 'NONE'
);

CREATE INDEX IF NOT EXISTS idx_telemetry_ts ON telemetry_samples (ts DESC);

CREATE TABLE IF NOT EXISTS fault_events (
    id BIGSERIAL PRIMARY KEY,
    ts TIMESTAMPTZ NOT NULL DEFAULT NOW(),
    fault TEXT NOT NULL,
    delta_t REAL NOT NULL,
    exhaust_c REAL NOT NULL,
    anomaly REAL NOT NULL,
    cutoff_latency_us INTEGER NOT NULL DEFAULT 0
);
