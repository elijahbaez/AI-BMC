import { useEffect, useState } from "react";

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

export default function App() {
  const [samples, setSamples] = useState<TelemetrySample[]>([]);
  const [faults, setFaults] = useState<FaultEvent[]>([]);
  const [connected, setConnected] = useState(false);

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
