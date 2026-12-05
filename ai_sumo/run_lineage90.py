#!/usr/bin/env python3
"""Линейка моделей от 90k: каждые 3-я модель обучается с человеческой тенью.

Модели идут цепочкой: каждая следующая стартует с чекпоинта предыдущей.
Награды и Stage1-рецепт одинаковые, меняется только наличие ghost каждые 3 модели.
"""
import os
import subprocess
import sys

import torch

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TRAIN = os.path.join(REPO, "ai_sumo", "train.py")
REWARDS = os.path.join(REPO, "ai_rewards.txt")
GHOST = os.path.join(REPO, "ai_sumo", "ghost.pt")
BASE = os.path.join(REPO, "models", "2026-12-04_21-10_stage1", "ppo_sumo.pt")

TOP10 = ";".join([
    os.path.join(REPO, "..", "ddnet_old_models_2026-11-04", "checkpoints", "ppo_sumo_night_8450k.pt"),
    os.path.join(REPO, "models", "2026-11-04_13-36", "ppo_sumo.pt"),
    os.path.join(REPO, "..", "ddnet_old_models_2026-11-04", "checkpoints", "ppo_sumo_night_8450k.pt"),
    os.path.join(REPO, "models", "2026-12-02_20-10", "ppo_sumo.pt"),
    os.path.join(REPO, "models", "2026-11-04_13-10", "ppo_sumo.pt"),
    os.path.join(REPO, "models", "2026-11-04_17-36", "ppo_sumo.pt"),
    os.path.join(REPO, "models", "2026-11-04_12-46", "ppo_sumo.pt"),
    os.path.join(REPO, "models", "2026-12-01_18-10", "ppo_sumo.pt"),
    os.path.join(REPO, "models", "2026-12-03_23-11_controlled", "ppo_sumo.pt"),
    os.path.join(REPO, "models", "2026-10-31_10-17", "ppo_sumo.pt"),
])

COUNT = 9
STEP = 1_000_000


def read_decisions(path):
    d = torch.load(path, map_location="cpu", weights_only=False)
    return int(d.get("decisions", 0) or 0)


def main():
    prev = BASE
    print("LINEAGE 90k: 9 моделей, каждая 3-я — с тенью", flush=True)
    for i in range(1, COUNT + 1):
        name = "lineage90_%02d" % i
        ckpt_dir = os.path.join(REPO, "models", name)
        log_dir = os.path.join(REPO, "ai_sumo", "logs_" + name)
        target = read_decisions(prev) + STEP
        with_ghost = (i % 3 == 0)

        cmd = [
            sys.executable, TRAIN,
            "--map", "block", "--workers", "12", "--minutes", "0",
            "--shaping", "1", "--frameskip", "2", "--max-ticks", "500",
            "--seed", str(200 + i),
            "--update-threads", "4", "--epochs", "2", "--lr", "0.00005",
            "--ent-coef", "0.003", "--stop-key", "0",
            "--save-every", "100", "--parallel-opp", "0", "--inf-threads", "1",
            "--total-steps", str(target),
            "--resume", prev,
            "--checkpoint-dir", ckpt_dir,
            "--log-dir", log_dir,
            "--rewards-file", REWARDS,
            "--export", "0",
        ]
        if with_ghost:
            cmd += ["--opponent", "ghost", "--ghost-file", GHOST,
                    "--ghost-mix", "0.25", "--league-size", "9",
                    "--opponent-update", "20"]
        else:
            cmd += ["--opponent", "fixed", "--opponent-list", TOP10,
                    "--opponent-update", "40"]

        print("\n" + "=" * 70, flush=True)
        print("LINEAGE %d/9 %s mode=%s target=%d" %
              (i, name, "GHOST 25%" if with_ghost else "fixed", target), flush=True)
        print("=" * 70, flush=True)
        subprocess.run(cmd, cwd=REPO, check=True)
        prev = os.path.join(ckpt_dir, "ppo_sumo.pt")
        if not os.path.isfile(prev):
            print("Нет чекпоинта после прогона:", prev)
            return 1
    print("\nЛинейка завершена: 9 моделей.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
