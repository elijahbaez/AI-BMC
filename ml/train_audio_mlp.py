#!/usr/bin/env python3
"""Train and quantize the 64->16->4 INT8 acoustic/voice MLP for AI-BMC.

Produces INT8 weights compatible with the exact fixed-point arithmetic used by
both the ESP32-S3 local inference engine and the Artix-7 RISC-V co-processor:
  hidden[h] = clamp(max(0, b1[h] + sum_i(w1[h][i] * x[i])) >> 7, 0, 127)
  scores[o] = b2[o] + sum_h(w2[o][h] * hidden[h])
"""

from __future__ import annotations

import argparse
import json
from pathlib import Path
import numpy as np

N_IN = 64
N_HID = 16
N_OUT = 4

CLASS_NAMES = [
    "NORMAL",
    "WAKE_BOOT",
    "VOICE_BURN_IN",
    "ANOMALY_RATTLE",
]


def _make_class_prototypes() -> np.ndarray:
    """Create 4 distinct 64-dim spectral/MFCC prototypes in [-64, 64]."""
    idx = np.arange(N_IN, dtype=np.float32)
    protos = np.zeros((N_OUT, N_IN), dtype=np.float32)
    # Class 0: NORMAL - smooth low-frequency fan hum decay
    protos[0] = 28.0 * np.exp(-idx / 18.0) - 8.0
    # Class 1: WAKE_BOOT ("Hey Bench, boot rig") - dual formant peaks
    protos[1] = 36.0 * np.exp(-((idx - 14.0) ** 2) / 36.0) + 24.0 * np.exp(-((idx - 42.0) ** 2) / 40.0) - 10.0
    # Class 2: VOICE_BURN_IN ("Start stress test") - mid-band consonant energy
    protos[2] = 34.0 * np.exp(-((idx - 26.0) ** 2) / 48.0) - 18.0 * np.exp(-((idx - 8.0) ** 2) / 25.0)
    # Class 3: ANOMALY_RATTLE (bearing rattle / cavitation) - high-freq periodic harmonics
    protos[3] = 30.0 * np.sin(idx * 0.65) + 26.0 * np.exp(-((idx - 50.0) ** 2) / 60.0)
    return protos


def generate_dataset(
    samples_per_class: int,
    seed: int = 42,
) -> tuple[np.ndarray, np.ndarray]:
    """Generate synthetic quantized int8_t MFCC feature vectors and labels."""
    rng = np.random.default_rng(seed)
    protos = _make_class_prototypes()
    xs = []
    ys = []
    for cls in range(N_OUT):
        scale = rng.uniform(0.75, 1.25, size=(samples_per_class, 1)).astype(np.float32)
        noise = rng.normal(0.0, 5.5, size=(samples_per_class, N_IN)).astype(np.float32)
        raw = protos[cls][None, :] * scale + noise
        q = np.clip(np.round(raw), -64, 64).astype(np.int8)
        xs.append(q)
        ys.append(np.full(samples_per_class, cls, dtype=np.int64))
    x_all = np.vstack(xs)
    y_all = np.concatenate(ys)
    perm = rng.permutation(len(y_all))
    return x_all[perm], y_all[perm]


def infer_int8(
    x: np.ndarray,
    w1: np.ndarray,
    b1: np.ndarray,
    w2: np.ndarray,
    b2: np.ndarray,
) -> np.ndarray:
    """Bit-exact integer inference matching phase4_soc_fw.c and ai_mlp.c."""
    acc1 = x.astype(np.int32) @ w1.T.astype(np.int32) + b1.astype(np.int32)
    hidden = np.where(acc1 <= 0, 0, np.minimum(acc1 >> 7, 127)).astype(np.int8)
    scores = hidden.astype(np.int32) @ w2.T.astype(np.int32) + b2.astype(np.int32)
    return scores


def train_float_and_quantize(
    x_train: np.ndarray,
    y_train: np.ndarray,
    seed: int = 42,
    epochs: int = 240,
) -> tuple[np.ndarray, np.ndarray, np.ndarray, np.ndarray]:
    """Train float MLP with scaled ReLU matching (>> 7), then symmetric INT8 quantize."""
    rng = np.random.default_rng(seed)
    xf = x_train.astype(np.float32)
    n = len(xf)
    y_onehot = np.eye(N_OUT, dtype=np.float32)[y_train]

    # Parameterize weights directly in near-INT8 scale so ReLU(z / 128) aligns cleanly
    w1 = rng.normal(0.0, 12.0, size=(N_HID, N_IN)).astype(np.float32)
    b1 = np.zeros(N_HID, dtype=np.float32)
    w2 = rng.normal(0.0, 16.0, size=(N_OUT, N_HID)).astype(np.float32)
    b2 = np.zeros(N_OUT, dtype=np.float32)

    lr = 0.08
    batch_size = 64
    for epoch in range(epochs):
        perm = rng.permutation(n)
        for start in range(0, n, batch_size):
            idx = perm[start : start + batch_size]
            xb = xf[idx]
            yb = y_onehot[idx]

            z1 = (xb @ w1.T + b1) / 128.0
            h = np.clip(z1, 0.0, 127.0)
            logits = (h @ w2.T + b2) / 256.0
            logits -= logits.max(axis=1, keepdims=True)
            exp_l = np.exp(logits)
            probs = exp_l / exp_l.sum(axis=1, keepdims=True)

            d_logits = (probs - yb) / len(idx) / 256.0
            d_w2 = d_logits.T @ h
            d_b2 = d_logits.sum(axis=0)

            d_h = d_logits @ w2
            d_z1 = d_h * ((z1 > 0.0) & (z1 < 127.0)) / 128.0
            d_w1 = d_z1.T @ xb
            d_b1 = d_z1.sum(axis=0)

            w1 -= lr * 800.0 * d_w1
            b1 -= lr * 800.0 * d_b1
            w2 -= lr * 800.0 * d_w2
            b2 -= lr * 800.0 * d_b2

            w1 = np.clip(w1, -60.0, 60.0)
            w2 = np.clip(w2, -60.0, 60.0)
        if epoch in (100, 180):
            lr *= 0.5

    w1_q = np.clip(np.round(w1), -64, 64).astype(np.int8)
    b1_q = np.round(b1).astype(np.int32)
    w2_q = np.clip(np.round(w2), -64, 64).astype(np.int8)
    b2_q = np.round(b2).astype(np.int32)
    return w1_q, b1_q, w2_q, b2_q


def format_c_header(
    w1: np.ndarray,
    b1: np.ndarray,
    w2: np.ndarray,
    b2: np.ndarray,
) -> str:
    """Emit C header with trained INT8 weights."""
    def fmt_mat(arr: np.ndarray) -> str:
        rows = []
        for r in arr:
            rows.append("    { " + ", ".join(f"{int(v):4d}" for v in r) + " }")
        return ",\n".join(rows)

    def fmt_vec(arr: np.ndarray) -> str:
        return "    " + ", ".join(f"{int(v):4d}" for v in arr)

    return f"""#ifndef AI_BMC_TRAINED_WEIGHTS_H
#define AI_BMC_TRAINED_WEIGHTS_H

#include <stdint.h>

/* Auto-generated by ml/train_audio_mlp.py */
static const int8_t g_trained_w1[{N_HID}][{N_IN}] = {{
{fmt_mat(w1)}
}};

static const int32_t g_trained_b1[{N_HID}] = {{
{fmt_vec(b1)}
}};

static const int8_t g_trained_w2[{N_OUT}][{N_HID}] = {{
{fmt_mat(w2)}
}};

static const int32_t g_trained_b2[{N_OUT}] = {{
{fmt_vec(b2)}
}};

#endif /* AI_BMC_TRAINED_WEIGHTS_H */
"""


def load_jsonl_dataset(path: Path, seed: int = 42) -> tuple[np.ndarray, np.ndarray, np.ndarray, np.ndarray]:
    """Load real captured JSONL samples from record_samples.py and split 80/20."""
    xs = []
    ys = []
    for line in path.read_text(encoding="utf-8").splitlines():
        line = line.strip()
        if not line:
            continue
        rec = json.loads(line)
        feats = rec.get("features", [])
        if len(feats) != N_IN:
            continue
        xs.append(np.clip(np.asarray(feats, dtype=np.int32), -64, 64).astype(np.int8))
        ys.append(int(rec["class_id"]))
    if len(xs) < 16:
        raise SystemExit(f"Need at least 16 valid samples in {path}, found {len(xs)}")
    x_all = np.vstack(xs)
    y_all = np.asarray(ys, dtype=np.int64)
    rng = np.random.default_rng(seed)
    perm = rng.permutation(len(y_all))
    split = max(1, int(len(y_all) * 0.8))
    train_idx, val_idx = perm[:split], perm[split:]
    if len(val_idx) == 0:
        val_idx = train_idx
    return x_all[train_idx], y_all[train_idx], x_all[val_idx], y_all[val_idx]


def main() -> int:
    parser = argparse.ArgumentParser(description="Train & quantize AI-BMC 64->16->4 INT8 MLP.")
    parser.add_argument(
        "--dataset",
        type=Path,
        default=None,
        help="Optional JSONL dataset captured by ml/record_samples.py",
    )
    parser.add_argument(
        "--header-out",
        type=Path,
        default=Path("firmware/components/ai_mlp/include/ai_mlp_trained_weights.h"),
    )
    parser.add_argument(
        "--json-out",
        type=Path,
        default=Path("ml/artifacts/trained_weights.json"),
    )
    args = parser.parse_args()

    if args.dataset is not None:
        x_train, y_train, x_val, y_val = load_jsonl_dataset(args.dataset, seed=42)
    else:
        x_train, y_train = generate_dataset(samples_per_class=400, seed=42)
        x_val, y_val = generate_dataset(samples_per_class=150, seed=99)

    w1_q, b1_q, w2_q, b2_q = train_float_and_quantize(x_train, y_train, seed=42)
    scores_val = infer_int8(x_val, w1_q, b1_q, w2_q, b2_q)
    preds = np.argmax(scores_val, axis=1)
    acc = float(np.mean(preds == y_val))

    args.header_out.parent.mkdir(parents=True, exist_ok=True)
    args.header_out.write_text(format_c_header(w1_q, b1_q, w2_q, b2_q), encoding="utf-8")

    args.json_out.parent.mkdir(parents=True, exist_ok=True)
    args.json_out.write_text(
        json.dumps(
            {
                "n_in": N_IN,
                "n_hid": N_HID,
                "n_out": N_OUT,
                "classes": CLASS_NAMES,
                "val_accuracy": acc,
                "w1": w1_q.tolist(),
                "b1": b1_q.tolist(),
                "w2": w2_q.tolist(),
                "b2": b2_q.tolist(),
            },
            indent=2,
        ),
        encoding="utf-8",
    )
    print(f"INT8 quantized validation accuracy: {acc * 100:.2f}% ({args.header_out})")
    if acc < 0.90:
        raise SystemExit(f"Validation accuracy {acc:.3f} below 0.90 threshold")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
