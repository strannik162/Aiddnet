#!/usr/bin/env python3
"""Матрица 10 конфигов от Stage1 89k. Каждый третий конфиг — с человеческой тенью."""
import os
import subprocess
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TRAIN = os.path.join(REPO, "ai_sumo", "train.py")
PRESETS = os.path.join(REPO, "ai_sumo", "presets")
BASE = os.path.join(REPO, "models", "stage1_89000.pt")
GHOST = os.path.join(REPO, "ai_sumo", "ghost.pt")

TOP6 = ";".join([
    os.path.join(REPO, "..", "ddnet_old_models_2026-11-04", "checkpoints", "ppo_sumo_night_8450k.pt"),
    os.path.join(REPO, "models", "2026-11-04_13-36", "ppo_sumo.pt"),
    os.path.join(REPO, "..", "ddnet_old_models_2026-11-04", "checkpoints", "ppo_sumo_night_8450k.pt"),
    os.path.join(REPO, "models", "2026-12-02_20-10", "ppo_sumo.pt"),
    os.path.join(REPO, "models", "2026-11-04_13-10", "ppo_sumo.pt"),
    os.path.join(REPO, "models", "2026-11-04_17-36", "ppo_sumo.pt"),
])
TOP10 = TOP6 + ";" + ";".join([
    os.path.join(REPO, "models", "2026-11-04_12-46", "ppo_sumo.pt"),
    os.path.join(REPO, "models", "2026-12-01_18-10", "ppo_sumo.pt"),
    os.path.join(REPO, "models", "2026-12-03_23-11_controlled", "ppo_sumo.pt"),
    os.path.join(REPO, "models", "2026-10-31_10-17", "ppo_sumo.pt"),
])

CONFIGS = [
    ("01_rush",          "fixed", TOP6,  0.0, 0.004, 101),
    ("02_aggressive",    "fixed", TOP6,  0.0, 0.003, 102),
    ("03_balanced",      "ghost", TOP6,  0.30, 0.003, 103),
    ("04_defensive",     "fixed", TOP10, 0.0, 0.003, 104),
    ("05_ultra_defensive","fixed",TOP10, 0.0, 0.002, 105),
    ("06_patient",       "ghost", TOP10, 0.20, 0.002, 106),
    ("07_outcome_only",  "fixed", TOP6,  0.0, 0.003, 107),
    ("08_high_shaping",  "fixed", TOP6,  0.0, 0.005, 108),
    ("09_hook_control",  "ghost", TOP6,  0.15, 0.003, 109),
    ("10_soft_loss",     "fixed", TOP10, 0.0, 0.004, 110),
]

TARGET = 23784000  # 22 784 000 + 1 000 000 на конфиг


def run_one(name, mode, opp, ghost_mix, ent, seed):
    ckpt_dir = os.path.join(REPO, "models", "matrix90_" + name)
    log_dir = os.path.join(REPO, "ai_sumo", "logs_matrix90_" + name)
    cmd = [
        sys.executable, TRAIN,
        "--map", "block",
        "--workers", "12",
        "--minutes", "0",
        "--shaping", "1",
        "--frameskip", "2",
        "--max-ticks", "500",
        "--seed", str(seed),
        "--opponent", mode,
        "--update-threads", "4",
        "--epochs", "2",
        "--lr", "0.00005",
        "--ent-coef", str(ent),
        "--stop-key", "0",
        "--save-every", "100",
        "--parallel-opp", "0",
        "--inf-threads", "1",
        "--total-steps", str(TARGET),
        "--reset-value",
        "--resume", BASE,
        "--checkpoint-dir", ckpt_dir,
        "--log-dir", log_dir,
        "--rewards-file", os.path.join(PRESETS, name + ".txt"),
        "--export", "0",
    ]
    if mode == "ghost":
        cmd += ["--ghost-file", GHOST, "--ghost-mix", str(ghost_mix),
                "--league-size", "9" if name in ("06_patient",) else "6",
                "--opponent-update", "20"]
    else:
        cmd += ["--opponent-list", opp, "--opponent-update", "40"]

    print("\n" + "=" * 70)
    print("MATRIX90:", name, "mode=", mode, "ghost=", ghost_mix, "ent=", ent)
    print("=" * 70, flush=True)
    subprocess.run(cmd, cwd=REPO, check=True)


def main():
    if not os.path.isfile(BASE):
        print("Нет базового чекпоинта:", BASE)
        return 1
    try:
        for cfg in CONFIGS:
            run_one(*cfg)
    except KeyboardInterrupt:
        print("\nОстановлено пользователем. Последний чекпоинт сохранён.")
        return 130
    print("\nВсе 10 конфигов завершены.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
