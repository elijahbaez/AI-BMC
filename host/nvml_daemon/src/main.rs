use std::env;
use std::process::Command;
use std::thread;
use std::time::{Duration, SystemTime, UNIX_EPOCH};

#[derive(Debug)]
struct GpuSample {
    temp_c: f32,
    util_pct: u32,
    power_w: f32,
    fan_pct: u32,
    source: &'static str,
}

fn epoch_ms() -> u128 {
    SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .map(|d| d.as_millis())
        .unwrap_or(0)
}

fn query_nvidia_smi() -> Option<GpuSample> {
    let output = Command::new("nvidia-smi")
        .args([
            "--query-gpu=temperature.gpu,utilization.gpu,power.draw,fan.speed",
            "--format=csv,noheader,nounits",
        ])
        .output()
        .ok()?;
    if !output.status.success() {
        return None;
    }
    let text = String::from_utf8_lossy(&output.stdout);
    let line = text.lines().next()?.trim();
    let cols: Vec<&str> = line.split(',').map(|s| s.trim()).collect();
    if cols.len() < 4 {
        return None;
    }
    Some(GpuSample {
        temp_c: cols[0].parse().unwrap_or(0.0),
        util_pct: cols[1].parse().unwrap_or(0),
        power_w: cols[2].parse().unwrap_or(0.0),
        fan_pct: cols[3].parse().unwrap_or(0),
        source: "nvidia-smi",
    })
}

fn mock_sample(tick: u64) -> GpuSample {
    let wave = ((tick % 10) as f32) * 0.8;
    GpuSample {
        temp_c: 64.0 + wave,
        util_pct: 98,
        power_w: 315.0 + wave * 2.5,
        fan_pct: 68,
        source: "mock",
    }
}

fn main() {
    let args: Vec<String> = env::args().collect();
    let mut stress_cmd: Option<String> = None;
    let mut mock_only = false;
    let mut max_ticks: Option<u64> = None;

    let mut i = 1;
    while i < args.len() {
        match args[i].as_str() {
            "--stress-cmd" if i + 1 < args.len() => {
                stress_cmd = Some(args[i + 1].clone());
                i += 2;
            }
            "--mock" => {
                mock_only = true;
                i += 1;
            }
            "--ticks" if i + 1 < args.len() => {
                max_ticks = args[i + 1].parse().ok();
                i += 2;
            }
            _ => i += 1,
        }
    }

    let mut child = stress_cmd.and_then(|cmd| {
        if cfg!(target_os = "windows") {
            Command::new("cmd").args(["/C", &cmd]).spawn().ok()
        } else {
            Command::new("sh").args(["-c", &cmd]).spawn().ok()
        }
    });

    let mut tick: u64 = 0;
    loop {
        if let Some(limit) = max_ticks {
            if tick >= limit {
                break;
            }
        }
        let sample = if mock_only {
            mock_sample(tick)
        } else {
            query_nvidia_smi().unwrap_or_else(|| mock_sample(tick))
        };
        println!(
            "{{\"ts_ms\":{},\"source\":\"{}\",\"gpu_temp_c\":{:.1},\"gpu_util_pct\":{},\"power_w\":{:.1},\"fan_pct\":{}}}",
            epoch_ms(),
            sample.source,
            sample.temp_c,
            sample.util_pct,
            sample.power_w,
            sample.fan_pct
        );
        tick += 1;
        thread::sleep(Duration::from_secs(1));
    }

    if let Some(ref mut proc_handle) = child {
        let _ = proc_handle.kill();
        let _ = proc_handle.wait();
    }
}
