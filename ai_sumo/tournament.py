#!/usr/bin/env python3
"""Круговой турнир чекпоинтов DDNet AI Sumo + Elo-рейтинг."""
import argparse
import os
import sys
import time
from types import SimpleNamespace

import numpy as np
import torch

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)
sys.path.insert(0, HERE)
import train as T  # noqa: E402

MODELS = [
    ("8.45M_night", r"D:\MovedFromC\scratch\ddnet_old_models_2026-11-04\checkpoints\ppo_sumo_night_8450k.pt"),
    ("8.94M_17-36", r"D:\MovedFromC\scratch\ddnet\models\2026-11-04_17-36\ppo_sumo.pt"),
    ("11.03M_10-31", r"D:\MovedFromC\scratch\ddnet\models\2026-10-31_10-17\ppo_sumo.pt"),
    ("8.75M_13-36", r"D:\MovedFromC\scratch\ddnet\models\2026-11-04_13-36\ppo_sumo.pt"),
    ("8.50M_13-10", r"D:\MovedFromC\scratch\ddnet\models\2026-11-04_13-10\ppo_sumo.pt"),
    ("8.46M_12-46", r"D:\MovedFromC\scratch\ddnet\models\2026-11-04_12-46\ppo_sumo.pt"),
    ("15.36M_60k", r"D:\MovedFromC\scratch\ddnet\models\2026-12-01_18-10\ppo_sumo.pt"),
    ("13.98M_control", r"D:\MovedFromC\scratch\ddnet\models\2026-12-03_23-11_controlled\ppo_sumo.pt"),
    ("9.99M_mem", r"D:\MovedFromC\scratch\ddnet\models\2026-12-02_20-10\ppo_sumo.pt"),
    ("8.93M_mem", r"D:\MovedFromC\scratch\ddnet_old_models_2026-11-04\checkpoints\ppo_sumo_mem_34k.pt"),
    ("5.12M_23-05", r"D:\MovedFromC\scratch\ddnet\models\2026-11-04_23-05\ppo_sumo.pt"),
]


def load_policy(path, grid_cells):
    p = torch.load(path, map_location="cpu", weights_only=False)
    hidden = int(p.get("hidden", 128))
    heads = list(p.get("head_sizes", [3, 2, 2, 2, 36, 2]))
    nscal = int(p.get("num_scalars", 36))
    mem = bool(p.get("use_memory", False))
    longmem = bool(p.get("use_long", False))
    if mem:
        m = T.SumoPolicyMem(nscal, heads, hidden=hidden, grid_cells=grid_cells, use_long=longmem).eval()
    else:
        m = T.SumoPolicy(nscal, heads, hidden=hidden, grid_cells=grid_cells).eval()
    m.load_state_dict(p["model"])
    m.refresh_fast()
    return m, mem, hidden


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--episodes", type=int, default=8, help="эпизодов на пару (половина в каждую посадку)")
    ap.add_argument("--workers", type=int, default=4)
    ap.add_argument("--netport-base", type=int, default=27300)
    ap.add_argument("--max-seconds", type=float, default=1800)
    ap.add_argument("--final", action="store_true", help="только финальная группа сильнейших")
    args_cli = ap.parse_args()
    if args_cli.final:
        keep = {"8.46M_12-46", "8.50M_13-10", "8.75M_13-36", "8.94M_17-36"}
        MODELS[:] = [m for m in MODELS if m[0] in keep]

    args = SimpleNamespace(
        exe=os.path.join(REPO, "build-release", "DDNet-Trainer.exe"),
        repo_dir=REPO, map="block", workers=args_cli.workers, netport_base=args_cli.netport_base,
        frameskip=2, max_ticks=500, shaping=1.0, seed=1, random_spawn=1,
        outcome_only=False, time_penalty=None, hook_reward=None, timeout_penalty=None,
        rewards_file=None, draw_penalty=0.0, log_dir=os.path.join(HERE, "logs_tournament"),
    )
    os.makedirs(args.log_dir, exist_ok=True)
    torch.set_num_threads(1)
    try:
        torch.set_num_interop_threads(1)
    except RuntimeError:
        pass
    rng = np.random.default_rng(123)
    env = T.VectorEnv(args)
    loaded = []
    for name, path in MODELS:
        if not os.path.isfile(path):
            print("SKIP missing", name)
            continue
        try:
            pol, mem, hidden = load_policy(path, env.grid_cells)
            loaded.append({"name": name, "path": path, "pol": pol, "mem": mem, "hidden": hidden})
            print("loaded", name)
        except Exception as exc:
            print("SKIP fail", name, exc)
    if len(loaded) < 2:
        print("мало моделей")
        env.close()
        return

    def play(p0, p1, n_eps):
        mem0 = p0["mem"]
        mem1 = p1["mem"]
        h0 = np.zeros((args.workers, p0["hidden"]), dtype=np.float32)
        l0 = np.zeros_like(h0)
        h1 = np.zeros((args.workers, p1["hidden"]), dtype=np.float32)
        l1 = np.zeros_like(h1)
        start_eps = env.episodes
        start_w0 = env.episode_wins[0]
        start_w1 = env.episode_wins[1]
        start_to = env.episode_timeouts
        start_dr = env.episode_draws
        while env.episodes - start_eps < n_eps:
            scalars, grids = env.last_obs
            actions = np.zeros((args.workers, 2, 6), dtype=np.int32)
            for w in range(args.workers):
                s = scalars[w:w + 1, 0, :]
                g = T.grids_to_bits(grids[w:w + 1, 0, :])
                if mem0:
                    a, _lp, _v, h0[w:w + 1], l0[w:w + 1] = p0["pol"].act_mem(s, g, h0[w:w + 1], l0[w:w + 1], rng)
                else:
                    a, _lp, _v, _e = p0["pol"].act_numpy(torch.from_numpy(s), torch.from_numpy(g), rng)
                actions[w, 0] = a[0]
                s = scalars[w:w + 1, 1, :]
                g = T.grids_to_bits(grids[w:w + 1, 1, :])
                if mem1:
                    a, _lp, _v, h1[w:w + 1], l1[w:w + 1] = p1["pol"].act_mem(s, g, h1[w:w + 1], l1[w:w + 1], rng)
                else:
                    a, _lp, _v, _e = p1["pol"].act_numpy(torch.from_numpy(s), torch.from_numpy(g), rng)
                actions[w, 1] = a[0]
            _obs, _rew, dones = env.step(actions)
            for w in range(args.workers):
                if dones[w, 0]:
                    h0[w] = 0
                    l0[w] = 0
                if dones[w, 1]:
                    h1[w] = 0
                    l1[w] = 0
        return (env.episode_wins[0] - start_w0, env.episode_wins[1] - start_w1,
                env.episode_timeouts - start_to, env.episode_draws - start_dr)

    elo = {m["name"]: 1500.0 for m in loaded}
    start_time = time.time()
    for i in range(len(loaded)):
        for j in range(i + 1, len(loaded)):
            if time.time() - start_time > args_cli.max_seconds:
                print("time limit, stopping tournament")
                break
            a = loaded[i]
            b = loaded[j]
            n = max(2, args_cli.episodes)
            n1 = n // 2
            n2 = n - n1
            w0a, w1a, toa, dra = play(a, b, n1)  # A seat 0
            w0b, w1b, tob, drb = play(b, a, n2)  # A seat 1
            winsA = w0a + w1b
            winsB = w1a + w0b
            draws = dra + drb
            total = max(1, n1 + n2)
            scoreA = (winsA + 0.5 * draws) / total
            scoreB = 1.0 - scoreA
            ea = 1.0 / (1.0 + 10.0 ** ((elo[b["name"]] - elo[a["name"]]) / 400.0))
            elo[a["name"]] += 24.0 * (scoreA - ea)
            elo[b["name"]] += 24.0 * (scoreB - (1.0 - ea))
            print("%-16s vs %-16s  %d:%d d=%d  EloA %.0f EloB %.0f" %
                  (a["name"], b["name"], winsA, winsB, draws, elo[a["name"]], elo[b["name"]]))
    env.close()
    print("\n=== РЕЙТИНГ ===")
    for rank, (name, score) in enumerate(sorted(elo.items(), key=lambda kv: kv[1], reverse=True), 1):
        print("%2d. %-16s %.0f" % (rank, name, score))


if __name__ == "__main__":
    main()
