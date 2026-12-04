#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Готовит эталон для проверки C++-ядра PPO: веса, входы и градиенты из torch.

Пишет два файла:
  graddata.bin — веса, входные данные и dOut (по ним C++ считает свои градиенты)
  gradref.bin  — те же тензоры, но градиенты, посчитанные PyTorch

Формат (little-endian): последовательность блоков [int32 count][float32 ...],
порядок фиксирован и совпадает с ppo_gradcheck.cpp.

Запуск: py -3.14 make_gradcheck.py
"""

import os
import struct
import sys

import numpy as np
import torch

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

from train import SumoPolicyMem, GRID_CELLS  # noqa: E402

GRID_INPUTS = 96
NUM_SCALARS = 8
HIDDEN = 8
HEAD_SIZES = [3, 2, 2, 2, 8, 2]
LONG_DECAY = 0.995


def main():
    torch.manual_seed(4242)
    model = SumoPolicyMem(NUM_SCALARS, HEAD_SIZES, hidden=HIDDEN, grid_cells=24,
                          long_decay=LONG_DECAY)
    # Гарантируем, что grid_inputs совпадает с ожидаемым
    grid_inputs = model.fc_grid[0].weight.shape[1]
    if grid_inputs != GRID_INPUTS:
        print("grid_inputs=%d, ожидал %d" % (grid_inputs, GRID_INPUTS))
        return 1

    grid = torch.rand(GRID_INPUTS)
    scal = torch.rand(NUM_SCALARS)
    h_short = torch.rand(HIDDEN)
    h_long = torch.rand(HIDDEN)
    d_out = torch.rand(sum(HEAD_SIZES) + 1)

    logits, value, _h = model.forward_mem(scal.unsqueeze(0), grid.unsqueeze(0),
                                          h_short.unsqueeze(0), h_long.unsqueeze(0))
    out = torch.cat(list(logits) + [value.unsqueeze(1)], dim=1).squeeze(0)
    loss = (out * d_out).sum()
    model.zero_grad(set_to_none=True)
    loss.backward()

    # Порядок блоков должен совпадать с ppo_gradcheck.cpp
    weights = [
        ("fc_grid.w", model.fc_grid[0].weight),
        ("fc_grid.b", model.fc_grid[0].bias),
        ("fc_scal.w", model.fc_scalars[0].weight),
        ("fc_scal.b", model.fc_scalars[0].bias),
        ("trunk.w", model.trunk[0].weight),
        ("trunk.b", model.trunk[0].bias),
        ("gru.wih", model.gru.weight_ih),
        ("gru.whh", model.gru.weight_hh),
        ("gru.bih", model.gru.bias_ih),
        ("gru.bhh", model.gru.bias_hh),
        ("value.w", model.value.weight),
        ("value.b", model.value.bias),
    ]
    for i, head in enumerate(model.heads):
        weights.append(("head%d.w" % i, head.weight))
        weights.append(("head%d.b" % i, head.bias))

    def write_blocks(path, tensors):
        with open(path, "wb") as f:
            for t in tensors:
                arr = t.detach().cpu().numpy().astype("<f4").reshape(-1)
                f.write(struct.pack("<i", arr.size))
                f.write(arr.tobytes())

    data_path = os.path.join(HERE, "graddata.bin")
    ref_path = os.path.join(HERE, "gradref.bin")


    with open(data_path, "wb") as f:
        def blk(arr):
            arr = np.asarray(arr, dtype="<f4").reshape(-1)
            f.write(struct.pack("<i", arr.size))
            f.write(arr.tobytes())

        blk([GRID_INPUTS, NUM_SCALARS, HIDDEN, len(HEAD_SIZES)])
        blk(HEAD_SIZES)
        blk([LONG_DECAY])
        blk(grid.numpy())
        blk(scal.numpy())
        blk(h_short.numpy())
        blk(h_long.numpy())
        blk(d_out.numpy())
        for _, w in weights:
            blk(w.detach().numpy())

    with open(ref_path, "wb") as f:
        def blk2(arr):
            arr = np.asarray(arr, dtype="<f4").reshape(-1)
            f.write(struct.pack("<i", arr.size))
            f.write(arr.tobytes())

        for _, w in weights:
            blk2(w.grad.numpy())

    print("готово: %s, %s" % (os.path.basename(data_path), os.path.basename(ref_path)))
    print("сеть: grid=%d, scalars=%d, hidden=%d, heads=%s" % (GRID_INPUTS, NUM_SCALARS, HIDDEN, HEAD_SIZES))
    return 0


if __name__ == "__main__":
    sys.exit(main())
