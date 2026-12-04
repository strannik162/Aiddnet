#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
Обучение «тени» игрока (behavior cloning).

Читает записи сервера (ai_ghost.bin, формат GDAT v1), которые содержат пары
(наблюдение -> действие игрока), и учит такую же сеть, как у бота, предсказывать
действия человека по наблюдению.

Использование:
  py -3.14 train_ghost.py                       # обучить по build-release/ai_ghost.bin
  py -3.14 train_ghost.py --stats               # только показать, сколько данных
  py -3.14 train_ghost.py --files a.bin b.bin --epochs 12
"""

import argparse
import glob
import os
import struct
import sys

import numpy as np
import torch
import torch.nn as nn

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

from train import SumoPolicy, GRID_CELLS  # noqa: E402

MAGIC = b"GDAT"


def read_files(paths):
    """Читает записи GDAT: один заголовок на файл, затем records по rec_bytes."""
    scalars, grids, actions = [], [], []
    for path in paths:
        with open(path, "rb") as f:
            head = f.read(24)
            if len(head) < 24:
                print("[!] %s: пустой файл" % path)
                continue
            magic, version, rec_bytes, n_scal, n_grid_bits, n_act = struct.unpack("<4s5i", head)
            if magic != MAGIC or version != 1 or rec_bytes <= 0:
                print("[!] %s: заголовок не GDAT v1 — пропускаю" % path)
                continue
            grid_bytes = (n_grid_bits + 7) // 8
            while True:
                body = f.read(rec_bytes)
                if len(body) < rec_bytes:
                    break
                scal = np.frombuffer(body[: n_scal * 4], dtype="<f4").astype(np.float32)
                bits = np.frombuffer(body[n_scal * 4 : n_scal * 4 + grid_bytes], dtype=np.uint8)
                act = np.frombuffer(body[n_scal * 4 + grid_bytes : n_scal * 4 + grid_bytes + n_act],
                                    dtype=np.int8).astype(np.int64)
                scalars.append(scal.copy())
                grids.append(np.unpackbits(bits, bitorder="little")[:n_grid_bits])
                actions.append(act)
    if not scalars:
        return None, None, None
    return (np.stack(scalars).astype(np.float32),
            np.stack(grids).astype(np.float32),
            np.stack(actions).astype(np.int64))


def main():
    p = argparse.ArgumentParser(description="Обучение «тени» игрока по записям сервера")
    p.add_argument("--files", nargs="*", default=None)
    p.add_argument("--in-dir", default=os.path.join(HERE, "..", "build-release"))
    p.add_argument("--out", default=os.path.join(HERE, "checkpoints", "ghost.pt"))
    p.add_argument("--hidden", type=int, default=128)
    p.add_argument("--epochs", type=int, default=15)
    p.add_argument("--batch", type=int, default=512)
    p.add_argument("--lr", type=float, default=1e-3)
    p.add_argument("--val", type=float, default=0.1)
    p.add_argument("--stats", action="store_true", help="только показать объём данных")
    args = p.parse_args()

    files = args.files
    if not files:
        files = sorted(glob.glob(os.path.join(args.in_dir, "ai_ghost*.bin")))
    if not files:
        print("[!] не нашёл записей. Включи на сервере sv_ai_record 1 и поиграй.")
        return 1

    print("файлы: %s" % ", ".join(os.path.basename(f) for f in files))
    scal, grid, act = read_files(files)
    if scal is None:
        print("[!] записи пустые")
        return 1

    n = scal.shape[0]
    print("примеров: %d" % n)
    for i, name in enumerate(("move", "jump", "hook", "fire", "aim", "weapon")):
        vals, counts = np.unique(act[:, i], return_counts=True)
        top = ", ".join("%d:%d%%" % (v, round(100.0 * c / n)) for v, c in zip(vals, counts))
        print("  %-6s %s" % (name, top))

    if args.stats:
        minutes = n / 25.0 / 60.0
        print("это примерно %.1f мин игры (25 решений/с)" % minutes)
        return 0

    if n < 2000:
        print("[!] мало данных: %d примеров. Поиграй ещё (нужно хотя бы пару минут)." % n)

    head_sizes = [3, 2, 2, 2, 36, 2]
    grid_cells = grid.shape[1] // 4
    model = SumoPolicy(scal.shape[1], head_sizes, hidden=args.hidden, grid_cells=grid_cells)
    opt = torch.optim.Adam(model.parameters(), lr=args.lr)

    xs = torch.from_numpy(scal)
    gs = torch.from_numpy(grid)
    ys = torch.from_numpy(act)

    idx = torch.randperm(n)
    n_val = max(1, int(n * args.val))
    val_idx, tr_idx = idx[:n_val], idx[n_val:]

    def evaluate(batch_idx):
        model.eval()
        with torch.no_grad():
            logits, _ = model(xs[batch_idx], gs[batch_idx])
            accs = []
            for h, lg in enumerate(logits):
                pred = lg.argmax(dim=1)
                accs.append((pred == ys[batch_idx][:, h]).float().mean().item())
        model.train()
        return accs

    lossf = nn.CrossEntropyLoss()
    best = -1.0
    for epoch in range(1, args.epochs + 1):
        perm = torch.randperm(len(tr_idx))
        total, count = 0.0, 0
        for start in range(0, len(perm), args.batch):
            sel = tr_idx[perm[start : start + args.batch]]
            logits, _ = model(xs[sel], gs[sel])
            loss = sum(lossf(lg, ys[sel][:, h]) for h, lg in enumerate(logits)) / len(logits)
            opt.zero_grad(set_to_none=True)
            loss.backward()
            opt.step()
            total += loss.item() * len(sel)
            count += len(sel)
        accs = evaluate(val_idx)
        score = sum(accs) / len(accs)
        print("эпоха %2d | loss %.4f | точность: move %.2f jump %.2f hook %.2f fire %.2f aim %.2f weapon %.2f | средняя %.3f"
              % (epoch, total / max(count, 1), *accs, score))
        if score > best:
            best = score
            os.makedirs(os.path.dirname(args.out), exist_ok=True)
            torch.save({"model": model.state_dict(), "num_scalars": int(scal.shape[1]),
                        "head_sizes": head_sizes, "hidden": args.hidden,
                        "grid_cells": int(grid_cells), "samples": int(n),
                        "frameskip": 2}, args.out)

    print("готово. Лучшая тень: %s (средняя точность %.3f)" % (args.out, best))
    print("подключить: train.py --opponent ghost --ghost-file %s" % args.out)
    return 0


if __name__ == "__main__":
    sys.exit(main())

