#!/usr/bin/env python3
"""Быстрый очный матч двух чекпоинтов в DDNet-Trainer.

Пример:
  py -3.14 ai_sumo/eval_models.py --a old.pt --b new.pt --episodes 40 --workers 2
"""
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


def load_policy(path, grid_cells, device):
    p = torch.load(path, map_location="cpu", weights_only=False)
    hidden = int(p.get("hidden", 128))
    heads = list(p.get("head_sizes", [3, 2, 2, 2, 36, 2]))
    nscal = int(p.get("num_scalars", 36))
    use_mem = bool(p.get("use_memory", False))
    use_long = bool(p.get("use_long", False))
    if use_mem:
        m = T.SumoPolicyMem(nscal, heads, hidden=hidden, grid_cells=grid_cells,
                            use_long=use_long).to(device).eval()
        m.load_state_dict(p["model"])
        m.refresh_fast()
        return m, True
    m = T.SumoPolicy(nscal, heads, hidden=hidden, grid_cells=grid_cells).to(device).eval()
    m.load_state_dict(p["model"])
    m.refresh_fast()
    return m, False


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--a", required=True, help="первый чекпоинт (агент 0)")
    ap.add_argument("--b", required=True, help="второй чекпоинт (агент 1)")
    ap.add_argument("--episodes", type=int, default=40)
    ap.add_argument("--workers", type=int, default=2)
    ap.add_argument("--map", default="block")
    ap.add_argument("--netport-base", type=int, default=27100)
    args_cli = ap.parse_args()
    print("[!] eval_models играет ОДНУ посадку: agent 0 имеет большой перевес. "
          "Для честного сравнения используйте tournament.py или запустите дважды с обратным --a/--b.")

    args = SimpleNamespace(
        exe=os.path.join(REPO, "build-release", "DDNet-Trainer.exe"),
        repo_dir=REPO,
        map=args_cli.map,
        workers=args_cli.workers,
        netport_base=args_cli.netport_base,
        frameskip=2,
        max_ticks=500,
        shaping=1.0,
        seed=1,
        random_spawn=1,
        outcome_only=False,
        time_penalty=None,
        hook_reward=None,
        timeout_penalty=None,
        rewards_file=None,
        draw_penalty=0.0,
        log_dir=os.path.join(HERE, "logs_eval"),
    )
    os.makedirs(args.log_dir, exist_ok=True)
    torch.set_num_threads(1)
    try:
        torch.set_num_interop_threads(1)
    except RuntimeError:
        pass
    device = torch.device("cpu")
    rng = np.random.default_rng(123)

    env = T.VectorEnv(args)
    try:
        A, a_mem = load_policy(args_cli.a, env.grid_cells, device)
        B, b_mem = load_policy(args_cli.b, env.grid_cells, device)
        H = getattr(A, "hidden", 128)
        hs_a = np.zeros((args.workers, H), dtype=np.float32)
        hl_a = np.zeros((args.workers, H), dtype=np.float32)
        hs_b = np.zeros((args.workers, H), dtype=np.float32)
        hl_b = np.zeros((args.workers, H), dtype=np.float32)

        start = time.time()
        while env.episodes < args_cli.episodes:
            scalars, grids = env.last_obs
            actions = np.zeros((args.workers, 2, 6), dtype=np.int32)
            for w in range(args.workers):
                s = scalars[w:w + 1, 0, :]
                g = T.grids_to_bits(grids[w:w + 1, 0, :])
                if a_mem:
                    a, _lp, _v, hs_a[w:w + 1], hl_a[w:w + 1] = A.act_mem(s, g, hs_a[w:w + 1], hl_a[w:w + 1], rng)
                else:
                    a, _lp, _v, _e = A.act_numpy(torch.from_numpy(s), torch.from_numpy(g), rng)
                actions[w, 0, :] = a[0]

                s = scalars[w:w + 1, 1, :]
                g = T.grids_to_bits(grids[w:w + 1, 1, :])
                if b_mem:
                    a, _lp, _v, hs_b[w:w + 1], hl_b[w:w + 1] = B.act_mem(s, g, hs_b[w:w + 1], hl_b[w:w + 1], rng)
                else:
                    a, _lp, _v, _e = B.act_numpy(torch.from_numpy(s), torch.from_numpy(g), rng)
                actions[w, 1, :] = a[0]

            _obs, _rew, dones = env.step(actions)
            if dones.any():
                for w in range(args.workers):
                    for agent in range(2):
                        if dones[w, agent]:
                            if agent == 0:
                                hs_a[w] = 0
                                hl_a[w] = 0
                            else:
                                hs_b[w] = 0
                                hl_b[w] = 0
            if time.time() - start > 600:
                break
    finally:
        env.close()

    eps = max(1, env.episodes)
    print("\n=== РЕЗУЛЬТАТ ===")
    print("A:", os.path.basename(os.path.dirname(args_cli.a)), "побед", env.episode_wins[0])
    print("B:", os.path.basename(os.path.dirname(args_cli.b)), "побед", env.episode_wins[1])
    print("эпизодов", env.episodes, "таймаутов", env.episode_timeouts, "ничьих", env.episode_draws)
    print("WR A %.1f%% | WR B %.1f%%" % (100.0 * env.episode_wins[0] / eps, 100.0 * env.episode_wins[1] / eps))


if __name__ == "__main__":
    main()
