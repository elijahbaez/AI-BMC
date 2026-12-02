import { useCallback, useEffect, useState } from "react";

interface TelemetrySample {
  ts: string;
  state: string;
  intake_c: number;
  exhaust_c: number;
  delta_t: number;
  anomaly: number;
  pred_class: string;
  backend: string;
  fpga_cycles: number;
  vbus: boolean;
  fault: string;
}

interface FaultEvent {
  ts: string;
  fault: string;
  delta_t: number;
  exhaust_c: number;
  anomaly: number;
  cutoff_latency_us: number;
}

interface AudioDump {
  seq: number;
  pp: number;
  active: boolean;
  synthetic: boolean;
  features: number[];
}

const API_BASE = import.meta.env.VITE_API_BASE || "http://localhost:8080";

function Sparkline({ values, color, maxVal }: { values: number[]; color: string; maxVal: number }) {
  const width = 420;
  const height = 100;
  if (values.length < 2) {
    return <div className="spark-empty">Awaiting telemetry frames...</div>;
  }
  const points = values
    .map((v, i) => {
      const x = (i / (values.length - 1)) * width;
      const y = height - Math.min(1, Math.max(0, v / maxVal)) * (height - 12) - 6;
      return `${x.toFixed(1)},${y.toFixed(1)}`;
    })
    .join(" ");

  return (
    <svg viewBox={`0 0 ${width} ${height}`} className="sparkline">
      <polyline fill="none" stroke={color} strokeWidth="2.5" points={points} />
    </svg>
  );
}

function SpectrumBars({ dump }: { dump: AudioDump | null }) {
  const width = 640;
  const height = 110;
  if (!dump || dump.features.length !== 64) {
    return <div className="spark-empty">Click "Live Spectrum" or "Snap" to read INMP441 features</div>;
  }
  const barW = width / 64;
  return (
    <svg viewBox={`0 0 ${width} ${height}`} className="sparkline">
      {dump.features.map((v, i) => {
        const norm = Math.min(1, Math.max(0, (v + 64) / 128));
        const h = Math.max(2, norm * (height - 10));
        const color = dump.synthetic ? "#a78bfa" : dump.active ? "#38bdf8" : "#475569";
        return (
          <rect
            key={i}
            x={i * barW + 1}
            y={height - h - 4}
            width={Math.max(1, barW - 2)}
            height={h}
            fill={color}
            rx={1}
          />
        );
      })}
    </svg>
  );
}

export default function App() {
  const [samples, setSamples] = useState<TelemetrySample[]>([]);
  const [faults, setFaults] = useState<FaultEvent[]>([]);
  const [connected, setConnected] = useState(false);
  const [audioDump, setAudioDump] = useState<AudioDump | null>(null);
  const [spectrumLive, setSpectrumLive] = useState(false);
  const [busyCmd, setBusyCmd] = useState<string | null>(null);
  const [lastReply, setLastReply] = useState<string>("");

  const sendCommand = useCallback(async (cmd: string, silent = false) => {
    if (!silent) {
      setBusyCmd(cmd);
    }
    try {
      const res = await fetch(`${API_BASE}/api/cmd`, {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify({ cmd }),
      });
      const data = await res.json();
      if (cmd === "AUDIO_DUMP" && data.ok && data.reply?.features) {
        setAudioDump(data.reply as AudioDump);
      }
      if (!silent) {
        setLastReply(`${cmd}\n${JSON.stringify(data, null, 2)}`);
      }
    } catch (err) {
      if (!silent) {
        setLastReply(`${cmd}\nerror: ${String(err)}`);
      }
    } finally {
      if (!silent) {
        setBusyCmd(null);
      }
    }
  }, []);

  useEffect(() => {
    let active = true;
    const loadInitial = async () => {
      try {
        const [telRes, fltRes] = await Promise.all([
          fetch(`${API_BASE}/api/telemetry?limit=60`),
          fetch(`${API_BASE}/api/faults?limit=20`),
        ]);
        if (!active) return;
        if (telRes.ok) {
          const data = await telRes.json();
          setSamples(data.items || []);
          setConnected(true);
        }
        if (fltRes.ok) {
          const fdata = await fltRes.json();
          setFaults(fdata.items || []);
        }
      } catch {
        setConnected(false);
      }
    };
    void loadInitial();

    const wsUrl = API_BASE.replace(/^http/, "ws") + "/ws/telemetry";
    const ws = new WebSocket(wsUrl);
    ws.onopen = () => setConnected(true);
    ws.onclose = () => setConnected(false);
    ws.onmessage = (evt) => {
      try {
        const sample = JSON.parse(evt.data) as TelemetrySample;
        setSamples((prev) => [...prev.slice(-59), sample]);
      } catch {
        // Ignore malformed frame
      }
    };

    const timer = setInterval(() => void loadInitial(), 5000);
    return () => {
      active = false;
      clearInterval(timer);
      ws.close();
    };
  }, []);

  useEffect(() => {
    if (!spectrumLive) return;
    void sendCommand("AUDIO_DUMP", true);
    const id = setInterval(() => void sendCommand("AUDIO_DUMP", true), 250);
    return () => clearInterval(id);
  }, [spectrumLive, sendCommand]);

  const latest = samples[samples.length - 1];
  const stateClass =
    latest?.state === "EMERGENCY_CUTOFF"
      ? "badge-danger"
      : latest?.state === "BURN_IN"
      ? "badge-ok"
      : "badge-idle";

  return (
    <div className="layout">
      <header className="topbar">
        <div>
          <h1>AI-BMC Out-of-Band Hardware Supervisor</h1>
          <p className="subtitle">ESP32-S3 (+5VSB) + Artix-7 RISC-V AI Co-Processor Telemetry</p>
        </div>
        <div className="status-group">
          <span className={`pill ${connected ? "badge-ok" : "badge-idle"}`}>
            {connected ? "COLLECTOR ONLINE" : "COLLECTOR OFFLINE"}
          </span>
          <span className={`pill ${stateClass}`}>{latest?.state ?? "HOST_OFF"}</span>
        </div>
      </header>

      <section className="kpi-grid">
        <div className="card">
          <span className="label">Thermal Differential (ΔT)</span>
          <strong className="metric">{latest ? `${latest.delta_t.toFixed(1)} °C` : "--"}</strong>
          <span className="hint">
            Intake {latest ? `${latest.intake_c.toFixed(1)}°C` : "--"} / Exhaust{" "}
            {latest ? `${latest.exhaust_c.toFixed(1)}°C` : "--"}
          </span>
        </div>
        <div className="card">
          <span className="label">Acoustic Anomaly Score</span>
          <strong className="metric">{latest ? latest.anomaly.toFixed(3) : "--"}</strong>
          <span className="hint">Class: {latest?.pred_class ?? "NORMAL"}</span>
        </div>
        <div className="card">
          <span className="label">Inference Engine</span>
          <strong className="metric">{latest?.backend ?? "LOCAL_ESP_NN"}</strong>
          <span className="hint">Cycles: {latest?.fpga_cycles ?? 0}</span>
        </div>
        <div className="card">
          <span className="label">Host Power & Fault</span>
          <strong className="metric">{latest?.vbus ? "VBUS UP" : "VBUS OFF"}</strong>
          <span className="hint">Fault: {latest?.fault ?? "NONE"}</span>
        </div>
      </section>

      <section className="chart-grid">
        <div className="card">
          <h2>Thermal Differential ΔT (°C)</h2>
          <Sparkline values={samples.map((s) => s.delta_t)} color="#38bdf8" maxVal={40} />
        </div>
        <div className="card">
          <h2>Acoustic Anomaly Probability</h2>
          <Sparkline values={samples.map((s) => s.anomaly)} color="#f97316" maxVal={1.0} />
        </div>
      </section>

      <section className="card">
        <div className="section-head">
          <h2>64-Band Audio Spectrum (INMP441)</h2>
          <div className="btn-row">
            {audioDump && (
              <span className="hint">
                seq={audioDump.seq} pp={audioDump.pp}{" "}
                {audioDump.synthetic ? "(synthetic)" : audioDump.active ? "(active)" : "(silent)"}
              </span>
            )}
            <button onClick={() => void sendCommand("AUDIO_DUMP")}>Snap</button>
            <button
              className={spectrumLive ? "btn-active" : ""}
              onClick={() => setSpectrumLive((v) => !v)}
            >
              {spectrumLive ? "Stop Spectrum" : "Live Spectrum"}
            </button>
          </div>
        </div>
        <SpectrumBars dump={audioDump} />
      </section>

      <section className="card">
        <div className="section-head">
          <h2>Controls</h2>
          <span className="hint">
            {busyCmd ? `Running ${busyCmd}...` : "Unplug PWR_SW from a live PC before testing ESTOP"}
          </span>
        </div>
        <div className="control-grid">
          <div className="control-group">
            <span className="label">Inference</span>
            <div className="btn-row">
              <button disabled={!!busyCmd} onClick={() => void sendCommand("BACKEND LOCAL")}>Local</button>
              <button disabled={!!busyCmd} onClick={() => void sendCommand("BACKEND FPGA")}>FPGA</button>
              <button disabled={!!busyCmd} onClick={() => void sendCommand("AUDIO_WAKE 1")}>Wake On</button>
              <button disabled={!!busyCmd} onClick={() => void sendCommand("AUDIO_WAKE 0")}>Wake Off</button>
            </div>
          </div>
          <div className="control-group">
            <span className="label">Synthetic Audio</span>
            <div className="btn-row">
              <button disabled={!!busyCmd} onClick={() => void sendCommand("AUDIO_INJECT NORMAL")}>Normal</button>
              <button disabled={!!busyCmd} onClick={() => void sendCommand("AUDIO_INJECT WAKE")}>Wake</button>
              <button disabled={!!busyCmd} onClick={() => void sendCommand("AUDIO_INJECT BURN_IN")}>Burn-In</button>
              <button disabled={!!busyCmd} onClick={() => void sendCommand("AUDIO_INJECT ANOMALY")}>Anomaly</button>
            </div>
          </div>
          <div className="control-group">
            <span className="label">Power FSM</span>
            <div className="btn-row">
              <button disabled={!!busyCmd} onClick={() => void sendCommand("BOOT")}>Boot</button>
              <button disabled={!!busyCmd} onClick={() => void sendCommand("START_BURN_IN")}>Start</button>
              <button disabled={!!busyCmd} onClick={() => void sendCommand("STOP_BURN_IN")}>Stop</button>
              <button disabled={!!busyCmd} className="btn-danger" onClick={() => void sendCommand("ESTOP")}>E-Stop</button>
              <button disabled={!!busyCmd} onClick={() => void sendCommand("RESET")}>Reset</button>
              <button disabled={!!busyCmd} onClick={() => void sendCommand("PULSE_TEST 50")}>Pulse Test</button>
            </div>
          </div>
          <div className="control-group">
            <span className="label">FPGA / Diagnostics</span>
            <div className="btn-row">
              <button disabled={!!busyCmd} onClick={() => void sendCommand("FPGA_PROBE")}>Probe</button>
              <button disabled={!!busyCmd} onClick={() => void sendCommand("FPGA_INFER")}>Infer</button>
              <button disabled={!!busyCmd} onClick={() => void sendCommand("FPGA_BENCH 10")}>Bench 10</button>
              <button disabled={!!busyCmd} onClick={() => void sendCommand("SPI_STRESS 200")}>Stress 200</button>
              <button disabled={!!busyCmd} onClick={() => void sendCommand("FAULTS")}>NVS Faults</button>
            </div>
          </div>
        </div>
        {lastReply && <pre className="reply-box">{lastReply}</pre>}
      </section>

      <section className="card">
        <h2>Critical Fault Events</h2>
        {faults.length === 0 ? (
          <p className="hint">No critical faults recorded.</p>
        ) : (
          <table>
            <thead>
              <tr>
                <th>Timestamp</th>
                <th>Fault</th>
                <th>ΔT (°C)</th>
                <th>Exhaust (°C)</th>
                <th>Anomaly</th>
              </tr>
            </thead>
            <tbody>
              {faults.map((f, idx) => (
                <tr key={idx}>
                  <td>{f.ts}</td>
                  <td>{f.fault}</td>
                  <td>{f.delta_t.toFixed(1)}</td>
                  <td>{f.exhaust_c.toFixed(1)}</td>
                  <td>{f.anomaly.toFixed(3)}</td>
                </tr>
              ))}
            </tbody>
          </table>
        )}
      </section>
    </div>
  );
}
