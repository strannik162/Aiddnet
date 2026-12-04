#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
Экспорт обученной политики PPO в бинарный файл для C++ (ai_policy.bin).

Формат (little-endian):
  "DAIP"
  int32 version = 3
  int32 num_scalars
  int32 hidden
  int32 num_heads
  int32 frameskip
  int32 head_sizes[num_heads]
  float32 long_decay          (только v3: скорость забывания долгой памяти)
  float32 fc_grid.weight      [hidden][grid_inputs]
  float32 fc_grid.bias        [hidden]
  float32 fc_scalars.weight   [64][num_scalars]
  float32 fc_scalars.bias     [64]
  float32 trunk.weight        [hidden][hidden + 64 (+ hidden, если есть память)]
  float32 trunk.bias          [hidden]
  float32 gru.weight_ih       [3*hidden][hidden]   (только v3; порядок гейтов r,z,n)
  float32 gru.weight_hh       [3*hidden][hidden]
  float32 gru.bias_ih         [3*hidden]
  float32 gru.bias_hh         [3*hidden]
  далее для каждой головы: weight [n][hidden], bias [n]

Использование:
  py -3.14 export_policy.py checkpoints/ppo_sumo.pt
  py -3.14 export_policy.py checkpoints/ppo_sumo.pt --out ai_policy.bin
"""

import argparse
import os
import struct

import torch


def main():
    parser = argparse.ArgumentParser(description="Экспорт PPO-политики в ai_policy.bin")
    parser.add_argument("checkpoint", nargs="?",
                        default=os.path.join(os.path.dirname(os.path.abspath(__file__)), "checkpoints", "ppo_sumo.pt"))
    parser.add_argument("--out", default=None, help="куда записать (по умолчанию рядом с чекпоинтом)")
    args = parser.parse_args()

    payload = torch.load(args.checkpoint, map_location="cpu", weights_only=False)
    state = payload["model"]
    head_sizes = list(payload.get("head_sizes", [3, 2, 2, 2, 8, 6]))
    num_scalars = int(payload.get("num_scalars", 36))

    grid_w = state["fc_grid.0.weight"]
    hidden = grid_w.shape[0]
    grid_inputs = grid_w.shape[1]

    use_memory = "gru.weight_ih" in state
    use_long = bool(payload.get("use_long", True))
    long_decay = float(payload.get("long_decay", 0.995))
    frameskip = int(payload.get("frameskip") or 2)
    if frameskip < 1 or frameskip > 8:
        frameskip = 2

    if use_memory:
        version = 3 if use_long else 4
    else:
        version = 2

    out_path = args.out or os.path.join(os.path.dirname(os.path.abspath(args.checkpoint)), "..", "ai_policy.bin")
    out_path = os.path.abspath(out_path)

    chunks = [b"DAIP", struct.pack("<6i", version, num_scalars, hidden, len(head_sizes), frameskip, 0)[:24]]
    # пересобираем аккуратно: version, num_scalars, hidden, num_heads, frameskip
    chunks = [b"DAIP", struct.pack("<5i", version, num_scalars, hidden, len(head_sizes), frameskip),
              struct.pack("<%di" % len(head_sizes), *head_sizes)]
    if use_memory:
        chunks.append(struct.pack("<f", long_decay))

    def add(name):
        tensor = state[name].detach().cpu().numpy().astype("<f4")
        chunks.append(tensor.tobytes())

    add("fc_grid.0.weight")
    add("fc_grid.0.bias")
    add("fc_scalars.0.weight")
    add("fc_scalars.0.bias")
    add("trunk.0.weight")
    add("trunk.0.bias")
    if use_memory:
        add("gru.weight_ih")
        add("gru.weight_hh")
        add("gru.bias_ih")
        add("gru.bias_hh")
    for i in range(len(head_sizes)):
        add("heads.%d.weight" % i)
        add("heads.%d.bias" % i)

    data = b"".join(chunks)
    with open(out_path, "wb") as f:
        f.write(data)

    print("политика экспортирована: %s" % out_path)

    import shutil
    repo = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    for sub in ("build", "build-release", ""):
        target_dir = os.path.join(repo, sub) if sub else repo
        if os.path.isdir(target_dir):
            try:
                shutil.copyfile(out_path, os.path.join(target_dir, "ai_policy.bin"))
                print("  -> %s" % os.path.join(target_dir, "ai_policy.bin"))
            except OSError as exc:
                print("  [!] не удалось скопировать в %s: %s" % (target_dir, exc))

    print("  версия %d | hidden=%d, скаляров=%d, голов=%s, вход сетки=%d, frameskip=%d%s" %
          (version, hidden, num_scalars, head_sizes, grid_inputs, frameskip,
           (" | память: GRU, long_decay=%.4f" % long_decay) if use_memory else ""))
    print("  размер: %.1f КБ" % (len(data) / 1024.0))


if __name__ == "__main__":
    main()
