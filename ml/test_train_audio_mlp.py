from pathlib import Path

import numpy as np

from train_audio_mlp import generate_dataset, infer_int8, train_float_and_quantize


def test_quantized_mlp_accuracy_above_95_percent() -> None:
    x_train, y_train = generate_dataset(samples_per_class=200, seed=42)
    x_val, y_val = generate_dataset(samples_per_class=100, seed=123)
    w1, b1, w2, b2 = train_float_and_quantize(x_train, y_train, seed=42, epochs=160)
    scores = infer_int8(x_val, w1, b1, w2, b2)
    preds = np.argmax(scores, axis=1)
    acc = float(np.mean(preds == y_val))
    assert acc >= 0.95


def test_generated_header_exists() -> None:
    header = Path("firmware/components/ai_mlp/include/ai_mlp_trained_weights.h")
    assert header.exists()
    text = header.read_text(encoding="utf-8")
    assert "g_trained_w1" in text
    assert "g_trained_b2" in text
