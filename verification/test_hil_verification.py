from pathlib import Path

from hil_runner import run_sil_regression


def test_1000_randomized_hil_fault_seeds() -> None:
    sil_bin = Path("firmware/host_sim/build/aibmc_sil.exe")
    if not sil_bin.exists():
        sil_bin = Path("firmware/host_sim/build/aibmc_sil")
    summary = run_sil_regression(sil_binary=sil_bin, seeds=1000, base_seed=2026)
    assert summary.seeds_run == 1000
    assert summary.mismatches == 0
    assert summary.max_cutoff_latency_ms <= 50
    assert len(summary.scenarios_covered) == 6
