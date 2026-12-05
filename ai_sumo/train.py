#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
DDNet AI Sumo — обучение PPO.

Один мозг (общая политика) управляет ДВУМЯ персонажами. Цель — скинуть
противника в фриз. Победитель получает +1, проигравший 0 (плюс опциональная
вспомогательная награда, см. --shaping).

Схема:
  Python (этот файл)  <--TCP-->  N процессов DDNet-Trainer.exe
  Каждый процесс — своя копия мира DDNet, крутится без сети и снапшотов,
  поэтому симуляция идёт в сотни раз быстрее реального времени.

Запуск:
  py -3.14 train.py --map block --workers 8 --total-steps 1000000
"""

import argparse
from concurrent.futures import ThreadPoolExecutor
import os
import signal
import socket
import struct
import subprocess
import sys
import time
from collections import deque

try:
    import msvcrt  # Windows: неблокирующая проверка нажатия клавиши
except ImportError:  # pragma: no cover
    msvcrt = None

import numpy as np

try:
    import torch
    import torch.nn as nn
    import torch.optim as optim
except ImportError:  # pragma: no cover
    print("Не найден PyTorch. Установите: py -3.14 -m pip install torch numpy")
    raise

# ---------------------------------------------------------------------------
# Протокол (должен совпадать с src/game/training/trainer_protocol.h)
# ---------------------------------------------------------------------------
MAGIC = 0x4E525454  # 'TTRN'
PROTOCOL_VERSION = 1

MSG_HELLO = 1
MSG_STEP = 2
MSG_ACTIONS = 3
MSG_RESET = 4
MSG_QUIT = 5

HEADER_FMT = "<iii"
HEADER_SIZE = struct.calcsize(HEADER_FMT)

GRID_SIZE = 15
GRID_CELLS = GRID_SIZE * GRID_SIZE

# Биты сетки (src/game/training/trainer_env.h)
BIT_SOLID = 1 << 0
BIT_NOHOOK = 1 << 1
BIT_FREEZE = 1 << 2
BIT_DEATH = 1 << 3
BIT_DEEP_FREEZE = 1 << 4
BIT_UNFREEZE = 1 << 5
BIT_OPPONENT = 1 << 6
BIT_LIVE_FREEZE = 1 << 7

# Маски для 4 плоскостей, которые видит сеть:
#   0 — твёрдое (solid|nohook), 1 — без крюка,
#   2 — опасность (freeze|death|deep|live), 3 — противник
MASK_SOLID = BIT_SOLID | BIT_NOHOOK
MASK_NOHOOK = BIT_NOHOOK
MASK_HAZARD = BIT_FREEZE | BIT_DEATH | BIT_DEEP_FREEZE | BIT_LIVE_FREEZE
MASK_OPPONENT = BIT_OPPONENT
NUM_PLANES = 4


def recv_exact(sock, size):
    buf = bytearray(size)
    recv_into_exact(sock, memoryview(buf))
    return bytes(buf)


def recv_into_exact(sock, view):
    size = len(view)
    got = 0
    while got < size:
        n = sock.recv_into(view[got:])
        if n == 0:
            raise ConnectionError("соединение закрыто")
        got += n


def send_msg(sock, msg_type, payload=b""):
    sock.sendall(struct.pack(HEADER_FMT, MAGIC, msg_type, len(payload)) + payload)


# ---------------------------------------------------------------------------
# Наблюдения -> вход сети
# ---------------------------------------------------------------------------
# Предвычисленная таблица 256×4 для мгновенного преобразования uint8-сетки в float32
_GRID_LUT = np.zeros((256, NUM_PLANES), dtype=np.float32)
for _v in range(256):
    _GRID_LUT[_v, 0] = 1.0 if (_v & MASK_SOLID) else 0.0
    _GRID_LUT[_v, 1] = 1.0 if (_v & MASK_NOHOOK) else 0.0
    _GRID_LUT[_v, 2] = 1.0 if (_v & MASK_HAZARD) else 0.0
    _GRID_LUT[_v, 3] = 1.0 if (_v & MASK_OPPONENT) else 0.0


def grids_to_bits(grids):
    """uint8 [N, C] -> float32 [N, C*4] (плоскости solid/nohook/hazard/opponent)."""
    grids = np.asarray(grids, dtype=np.uint8)
    return _GRID_LUT[grids].reshape(grids.shape[0], -1)


# ---------------------------------------------------------------------------
# Один процесс тренажёра
# ---------------------------------------------------------------------------
class TrainerProcess:
    def __init__(self, index, proc, conn, hello, log_path):
        self.index = index
        self.proc = proc
        self.conn = conn
        self.hello = hello
        self.log_path = log_path
        self.num_agents = hello["num_agents"]
        self.num_heads = hello["num_heads"]
        self.head_sizes = hello["head_sizes"]
        self.num_scalars = hello["num_scalars"]
        self.grid_cells = hello["grid_cells"]
        self.frame_skip = hello["frame_skip"]
        self.max_episode_ticks = hello["max_episode_ticks"]
        self.map_name = hello["map_name"]

        self.step_fmt = "<6i2f"
        self.step_head = struct.calcsize(self.step_fmt)
        self._hdr_buf = bytearray(HEADER_SIZE)
        self._hdr_view = memoryview(self._hdr_buf)
        self._step_size = self.step_head + self.num_agents * (self.num_scalars * 4 + self.grid_cells)
        self._payload_buf = bytearray(self._step_size)
        self._payload_view = memoryview(self._payload_buf)

    def send_actions(self, actions):
        payload = actions.astype("<i4", copy=False).tobytes()
        send_msg(self.conn, MSG_ACTIONS, payload)

    def recv_step_into(self, scalars_out, grids_out, rewards_out, dones_out):
        recv_into_exact(self.conn, self._hdr_view)
        magic, msg_type, size = struct.unpack_from(HEADER_FMT, self._hdr_buf, 0)
        if magic != MAGIC or msg_type != MSG_STEP:
            raise RuntimeError("неверный ответ тренера: magic=0x%08X type=%d" % (magic, msg_type))
        if size != len(self._payload_buf):
            self._payload_buf = bytearray(size)
            self._payload_view = memoryview(self._payload_buf)
        recv_into_exact(self.conn, self._payload_view)
        done, timeout, winner, ep_ticks, _ep_index, ticks, r0, r1 = struct.unpack_from(
            self.step_fmt, self._payload_buf, 0)

        off = self.step_head
        for a in range(self.num_agents):
            scalars_out[a] = np.frombuffer(self._payload_buf, dtype=np.float32, count=self.num_scalars, offset=off)
            off += self.num_scalars * 4
            grids_out[a] = np.frombuffer(self._payload_buf, dtype=np.uint8, count=self.grid_cells, offset=off)
            off += self.grid_cells

        rewards_out[0] = r0
        rewards_out[1] = r1
        d = bool(done)
        dones_out[0] = d
        dones_out[1] = d
        return d, bool(timeout), int(winner), int(ep_ticks), int(ticks)

    def send_quit(self):
        try:
            send_msg(self.conn, MSG_QUIT)
        except OSError:
            pass

    def close(self):
        try:
            self.conn.close()
        except OSError:
            pass
        if self.proc.poll() is None:
            self.proc.terminate()
            try:
                self.proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                self.proc.kill()

    def log_tail(self, lines=60):
        try:
            with open(self.log_path, "r", encoding="utf-8", errors="replace") as f:
                data = f.readlines()
            return "".join(data[-lines:])
        except OSError:
            return "(лог недоступен)"


def read_hello(conn):
    header = recv_exact(conn, HEADER_SIZE)
    magic, msg_type, size = struct.unpack(HEADER_FMT, header)
    if magic != MAGIC or msg_type != MSG_HELLO:
        raise RuntimeError("ожидался HELLO, получено magic=0x%08X type=%d" % (magic, msg_type))
    payload = recv_exact(conn, size)
    values = struct.unpack_from("<13i64s", payload, 0)
    version = values[0]
    if version != PROTOCOL_VERSION:
        raise RuntimeError("версия протокола не совпадает: %d != %d" % (version, PROTOCOL_VERSION))
    return {
        "version": version,
        "num_agents": values[1],
        "num_heads": values[2],
        "head_sizes": list(values[3:9]),
        "num_scalars": values[9],
        "grid_cells": values[10],
        "frame_skip": values[11],
        "max_episode_ticks": values[12],
        "map_name": values[13].split(b"\x00", 1)[0].decode("utf-8", "replace"),
    }


# ---------------------------------------------------------------------------
# Векторная среда из N процессов
# ---------------------------------------------------------------------------
class VectorEnv:
    def __init__(self, args):
        self.args = args
        self.workers = []
        self.num_agents = 2
        self.num_heads = 6
        self.head_sizes = None
        self.num_scalars = None
        self.grid_cells = None
        self.frame_skip = None
        self.total_ticks = 0
        self.decisions = 0
        self.episodes = 0
        self.episode_wins = [0, 0]
        self.episode_timeouts = 0
        self.episode_draws = 0
        self.recent_episodes = deque(maxlen=200)
        self.listener = None
        self.last_obs = None
        self._start()

    def _start(self):
        exe = self.args.exe
        if not os.path.isfile(exe):
            raise FileNotFoundError("не найден DDNet-Trainer.exe: %s" % exe)

        os.makedirs(self.args.log_dir, exist_ok=True)

        self.listener = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.listener.bind(("127.0.0.1", 0))
        self.listener.listen(max(8, self.args.workers))
        port = self.listener.getsockname()[1]
        print("TCP-порт тренера: %d" % port)

        procs = []
        for i in range(self.args.workers):
            netport = self.args.netport_base + i
            cmd = [
                exe,
                "--map", self.args.map,
                "--ipc", "127.0.0.1:%d" % port,
                "--netport", str(netport),
                "--frameskip", str(self.args.frameskip),
                "--max-ticks", str(self.args.max_ticks),
                "--shaping", str(self.args.shaping),
                "--seed", str(self.args.seed + i),
                "--random-spawn", "1" if self.args.random_spawn else "0",
            ]
            if self.args.outcome_only:
                cmd.append("--outcome-only")
            if self.args.time_penalty is not None:
                cmd += ["--time-penalty", str(self.args.time_penalty)]
            if self.args.hook_reward is not None:
                cmd += ["--hook-reward", str(self.args.hook_reward)]
            if self.args.timeout_penalty is not None:
                cmd += ["--timeout-penalty", str(self.args.timeout_penalty)]
            if self.args.rewards_file:
                cmd += ["--rewards-file", self.args.rewards_file]
            log_path = os.path.join(self.args.log_dir, "worker_%02d.log" % i)
            log_file = open(log_path, "w", encoding="utf-8", errors="replace")
            proc = subprocess.Popen(
                cmd,
                cwd=self.args.repo_dir,
                stdout=log_file,
                stderr=subprocess.STDOUT,
                creationflags=subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0,
            )
            procs.append((proc, log_path, log_file))

        self.listener.settimeout(60.0)
        for i, (proc, log_path, log_file) in enumerate(procs):
            try:
                conn, _addr = self.listener.accept()
            except socket.timeout:
                proc.kill()
                raise RuntimeError("тренер не подключился за 60 секунд (см. %s)" % log_path)
            conn.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
            hello = read_hello(conn)
            worker = TrainerProcess(i, proc, conn, hello, log_path)
            if self.head_sizes is None:
                self.head_sizes = hello["head_sizes"]
                self.num_heads = hello["num_heads"]
                self.num_agents = hello["num_agents"]
                self.num_scalars = hello["num_scalars"]
                self.grid_cells = hello["grid_cells"]
                self.frame_skip = hello["frame_skip"]
                print("карта '%s', агентов %d, голов %d, скаляров %d, сетка %d, frameskip %d" %
                      (hello["map_name"], self.num_agents, self.num_heads,
                       self.num_scalars, self.grid_cells, hello["frame_skip"]))
            self.workers.append(worker)
            print("воркер %d подключён (pid %d, netport %d)" % (i, proc.pid, self.args.netport_base + i))

        self.listener.close()
        self.listener = None

        w_count = len(self.workers)
        self._scalars = np.empty((w_count, self.num_agents, self.num_scalars), dtype=np.float32)
        self._grids = np.empty((w_count, self.num_agents, self.grid_cells), dtype=np.uint8)
        self._rewards = np.empty((w_count, self.num_agents), dtype=np.float32)
        self._dones = np.empty((w_count, self.num_agents), dtype=bool)

        # Первый шаг: получаем стартовые наблюдения (эпизоды уже сброшены в C++)
        zeros = np.zeros((w_count, self.num_agents, self.num_heads), dtype=np.int32)
        scalars, grids, _rewards, _dones = self._send_and_receive(zeros)
        self.last_obs = (scalars, grids)

    def _send_and_receive(self, actions):
        for w, a in zip(self.workers, actions):
            w.send_actions(a)

        scalars = self._scalars
        grids = self._grids
        rewards = self._rewards
        dones = self._dones

        for i, w in enumerate(self.workers):
            try:
                done, timeout, winner, ep_ticks, ticks = w.recv_step_into(
                    scalars[i], grids[i], rewards[i], dones[i])
            except (ConnectionError, RuntimeError) as e:
                tail = w.log_tail()
                raise RuntimeError("воркер %d упал: %s\n--- лог ---\n%s" % (i, e, tail))
            self.total_ticks += ticks
            self.decisions += 1
            if done:
                self.episodes += 1
                if timeout:
                    self.episode_timeouts += 1
                    self.recent_episodes.append(("timeout", ep_ticks))
                elif winner >= 0:
                    self.episode_wins[winner] += 1
                    self.recent_episodes.append(("win", ep_ticks))
                else:
                    self.episode_draws += 1
                    # Ничья (оба замерзли/умерли одновременно) не должна быть
                    # бесплатной: иначе бот может «обменяться» с противником,
                    # ничего не потеряв. Штраф симметричный, как у таймаута.
                    if self.args.draw_penalty > 0.0:
                        rewards[i] -= np.float32(self.args.draw_penalty)
                    self.recent_episodes.append(("draw", ep_ticks))
        return scalars, grids, rewards, dones

    def step(self, actions):
        """actions: np [W, 2, num_heads]. Возвращает obs, rewards [W,2], dones [W,2]."""
        scalars, grids, rewards, dones = self._send_and_receive(actions)
        self.last_obs = (scalars, grids)
        return self.last_obs, rewards, dones

    def stats(self):
        recent = list(self.recent_episodes)
        if not recent:
            return {"decisive_rate": 0.0, "avg_len": 0.0, "episodes": self.episodes,
                    "timeouts": self.episode_timeouts, "draws": self.episode_draws,
                    "wins": self.episode_wins}
        decisive = sum(1 for kind, _ in recent if kind == "win")
        avg_len = sum(length for _, length in recent) / len(recent)
        return {
            "decisive_rate": decisive / len(recent),
            "avg_len": avg_len,
            "episodes": self.episodes,
            "timeouts": self.episode_timeouts,
            "draws": self.episode_draws,
            "wins": self.episode_wins,
        }

    def close(self):
        for w in self.workers:
            w.send_quit()
        for w in self.workers:
            w.close()
        self.workers = []


def _sample_heads(out_np, head_slices, rng, temp=1.0):
    """Быстрое сэмплирование по головам без паддинга до maxw=36."""
    batch = out_np.shape[0]
    nheads = len(head_slices)
    actions = np.empty((batch, nheads), dtype=np.int32)
    logp = np.zeros(batch, dtype=np.float32)
    u_all = rng.random((batch, nheads), dtype=np.float32)
    rows = np.arange(batch)
    inv_t = np.float32(1.0 / temp) if temp != 1.0 else None
    for i, (a, b) in enumerate(head_slices):
        w = b - a
        if w == 2:
            diff = out_np[:, a] - out_np[:, a + 1]
            if inv_t is not None:
                diff = diff * inv_t
            diff = np.clip(diff, -30.0, 30.0)
            p1 = 1.0 / (1.0 + np.exp(diff))
            act = (u_all[:, i] < p1).astype(np.int32)
            picked = np.where(act == 1, p1, 1.0 - p1)
        else:
            lg = out_np[:, a:b]
            if inv_t is not None:
                lg = lg * inv_t
            lg = lg - lg.max(axis=1, keepdims=True)
            probs = np.exp(lg)
            probs /= probs.sum(axis=1, keepdims=True)
            act = np.minimum((np.cumsum(probs, axis=1) < u_all[:, i : i + 1]).sum(axis=1), w - 1).astype(np.int32)
            picked = probs[rows, act]
        actions[:, i] = act
        logp += np.log(picked + 1e-8)
    return actions, logp


# ---------------------------------------------------------------------------
# Модель: общая политика на двоих
# ---------------------------------------------------------------------------
class SumoPolicy(nn.Module):
    """Вход — 4 плоскости локальной сетки (900 чисел) + скаляры.

    Сетка центрирована на своём ти, поэтому плоский MLP по клеткам работает
    как свёртка с позиционно-зависимыми весами и в разы быстрее на CPU
    (инференс вызывается каждый шаг симуляции).
    """

    def __init__(self, num_scalars, head_sizes, hidden=128, grid_cells=GRID_CELLS):
        super().__init__()
        self.num_scalars = num_scalars
        self.head_sizes = list(head_sizes)
        grid_inputs = grid_cells * NUM_PLANES

        self.fc_grid = nn.Sequential(nn.Linear(grid_inputs, hidden), nn.ReLU())
        self.fc_scalars = nn.Sequential(nn.Linear(num_scalars, 64), nn.ReLU())
        self.trunk = nn.Sequential(nn.Linear(hidden + 64, hidden), nn.ReLU())
        self.heads = nn.ModuleList([nn.Linear(hidden, n) for n in self.head_sizes])
        self.value = nn.Linear(hidden, 1)
        self._fast = None
        self._head_slices = None

    def refresh_fast(self):
        """Склеивает все головы и value в один матмул без дорогого jit.trace."""
        with torch.no_grad():
            w_g = self.fc_grid[0].weight.detach().t().contiguous()
            b_g = self.fc_grid[0].bias.detach().contiguous()
            w_s = self.fc_scalars[0].weight.detach().t().contiguous()
            b_s = self.fc_scalars[0].bias.detach().contiguous()
            w_tr = self.trunk[0].weight.detach().t().contiguous()
            b_tr = self.trunk[0].bias.detach().contiguous()
            w_out = torch.cat([h.weight.detach() for h in self.heads] + [self.value.weight.detach()], dim=0).t().contiguous()
            b_out = torch.cat([h.bias.detach() for h in self.heads] + [self.value.bias.detach()], dim=0).contiguous()
            self._fast = (w_g, b_g, w_s, b_s, w_tr, b_tr, w_out, b_out)
            slices, start = [], 0
            for n in self.head_sizes:
                slices.append((start, start + n))
                start += n
            self._head_slices = slices

    def encode(self, scalars, grid_bits):
        return self.trunk(torch.cat([self.fc_grid(grid_bits), self.fc_scalars(scalars)], dim=1))

    def forward(self, scalars, grid_bits):
        h = self.encode(scalars, grid_bits)
        logits = [head(h) for head in self.heads]
        value = self.value(h).squeeze(-1)
        return logits, value

    @torch.no_grad()
    def act_numpy(self, scalars, grid_bits, rng, temp=1.0):
        """Быстрое сэмплирование: сеть на torch (4 addmm), выбор действий одной пачкой numpy."""
        if self._fast is not None:
            w_g, b_g, w_s, b_s, w_tr, b_tr, w_out, b_out = self._fast
            with torch.inference_mode():
                h = torch.relu(torch.addmm(b_g, grid_bits, w_g))
                s = torch.relu(torch.addmm(b_s, scalars, w_s))
                t = torch.relu(torch.addmm(b_tr, torch.cat((h, s), dim=1), w_tr))
                out_np = torch.addmm(b_out, t, w_out).numpy()
        else:
            logits, value = self.forward(scalars, grid_bits)
            out_np = torch.cat(list(logits) + [value.unsqueeze(1)], dim=1).cpu().numpy()
        batch = out_np.shape[0]

        if self._head_slices is None:
            slices, start = [], 0
            for n in self.head_sizes:
                slices.append((start, start + n))
                start += n
            self._head_slices = slices

        actions, logp = _sample_heads(out_np, self._head_slices, rng, temp=temp)
        value_np = out_np[:, -1].astype(np.float32)
        entropy = None
        return actions, logp, value_np, entropy

    def evaluate(self, scalars, grid_bits, actions):
        logits, value = self.forward(scalars, grid_bits)
        logps = []
        entropies = []
        for i, logit in enumerate(logits):
            dist = torch.distributions.Categorical(logits=logit)
            a = actions[:, i]
            logps.append(dist.log_prob(a))
            entropies.append(dist.entropy())
        logp = torch.stack(logps, dim=1).sum(dim=1)
        entropy = torch.stack(entropies, dim=1).sum(dim=1)
        return logp, value, entropy


# ---------------------------------------------------------------------------
# PPO
# ---------------------------------------------------------------------------
class SumoPolicyMem(SumoPolicy):
    """Политика с краткосрочной (GRU) и долгосрочной памятью.

    Краткосрочная — скрытое состояние GRU, сбрасывается на новом эпизоде:
    помнит последние ~1–3 секунды боя (разгон, замах, положение крюка).

    Долгосрочная — медленное EMA того же состояния, между эпизодами НЕ
    сбрасывается и подаётся на вход ствола: это накопленный «характер
    соперника» (насколько агрессивен, как часто цепляет, куда уходит).

    Градиент через состояние не идёт (состояние считается входом) — это
    усечённый BPTT на один шаг: дёшево и стабильно, но память всё равно
    реально используется политикой.
    """

    def __init__(self, num_scalars, head_sizes, hidden=128, grid_cells=GRID_CELLS, long_decay=0.995,
                 use_long=True):
        nn.Module.__init__(self)
        self.num_scalars = num_scalars
        self.head_sizes = list(head_sizes)
        self.hidden = hidden
        self.use_memory = True
        self.use_long = bool(use_long)
        self.long_decay = float(long_decay)
        grid_inputs = grid_cells * NUM_PLANES
        self.fc_grid = nn.Sequential(nn.Linear(grid_inputs, hidden), nn.ReLU())
        self.fc_scalars = nn.Sequential(nn.Linear(num_scalars, 64), nn.ReLU())
        self.trunk = nn.Sequential(nn.Linear(hidden + 64 + (hidden if self.use_long else 0), hidden), nn.ReLU())
        self.gru = nn.GRUCell(hidden, hidden)
        self.heads = nn.ModuleList([nn.Linear(hidden, n) for n in self.head_sizes])
        self.value = nn.Linear(hidden, 1)
        self._fast = None
        self._head_slices = None

    def refresh_fast(self):
        """Склеивает все головы и value в один матмул без дорогого jit.trace."""
        with torch.no_grad():
            w_g = self.fc_grid[0].weight.detach().t().contiguous()
            b_g = self.fc_grid[0].bias.detach().contiguous()
            w_s = self.fc_scalars[0].weight.detach().t().contiguous()
            b_s = self.fc_scalars[0].bias.detach().contiguous()
            w_tr = self.trunk[0].weight.detach().t().contiguous()
            b_tr = self.trunk[0].bias.detach().contiguous()
            w_out = torch.cat([h.weight.detach() for h in self.heads] + [self.value.weight.detach()], dim=0).t().contiguous()
            b_out = torch.cat([h.bias.detach() for h in self.heads] + [self.value.bias.detach()], dim=0).contiguous()
            self._fast_mem = (w_g, b_g, w_s, b_s, w_tr, b_tr, w_out, b_out)
            slices, start = [], 0
            for n in self.head_sizes:
                slices.append((start, start + n))
                start += n
            self._head_slices = slices

    def init_state(self, batch, device):
        z = torch.zeros(batch, self.hidden, device=device)
        return z, z.clone()

    def forward_mem(self, scalars, grid_bits, h_short, h_long):
        g = self.fc_grid(grid_bits)
        s = self.fc_scalars(scalars)
        if self.use_long:
            t = self.trunk(torch.cat([g, s, h_long], dim=1))
        else:
            t = self.trunk(torch.cat([g, s], dim=1))
        h = self.gru(t, h_short)
        # Остаточная связь: память добавляется поверх ствола. При нулевом
        # начальном GRU поведение идентично версии без памяти, а память
        # входит в игру постепенно.
        feat = t + h
        logits = [head(feat) for head in self.heads]
        value = self.value(feat).squeeze(-1)
        return logits, value, h

    def _sample(self, out_np, rng, temp=1.0):
        """Общее сэмплирование по матрице [batch, sum(heads)+1]."""
        if self._head_slices is None:
            slices, start = [], 0
            for n in self.head_sizes:
                slices.append((start, start + n))
                start += n
            self._head_slices = slices
        return _sample_heads(out_np, self._head_slices, rng, temp=temp)

    def act_mem(self, scalars_np, grid_np, h_short_np, h_long_np, rng, temp=1.0):
        s = torch.from_numpy(scalars_np)
        g = torch.from_numpy(grid_np)
        hs = torch.from_numpy(h_short_np)
        hl = torch.from_numpy(h_long_np)
        if getattr(self, "_fast_mem", None) is not None:
            w_g, b_g, w_s, b_s, w_tr, b_tr, w_out, b_out = self._fast_mem
            with torch.inference_mode():
                g_h = torch.relu(torch.addmm(b_g, g, w_g))
                s_h = torch.relu(torch.addmm(b_s, s, w_s))
                if self.use_long:
                    t = torch.relu(torch.addmm(b_tr, torch.cat((g_h, s_h, hl), dim=1), w_tr))
                else:
                    t = torch.relu(torch.addmm(b_tr, torch.cat((g_h, s_h), dim=1), w_tr))
                h_new = self.gru(t, hs)
                out_t = torch.addmm(b_out, t + h_new, w_out)
            out = out_t.numpy()
            h_new_np = h_new.numpy()
        else:
            with torch.no_grad():
                logits, value, h_new = self.forward_mem(s, g, hs, hl)
                out = torch.cat([lg for lg in logits] + [value.unsqueeze(1)], dim=1).numpy()
                h_new_np = h_new.numpy()
        hl_new = (self.long_decay * h_long_np + (1.0 - self.long_decay) * h_new_np).astype(np.float32)
        actions, logp = self._sample(out, rng, temp=temp)
        return actions, logp, out[:, -1].astype(np.float32), h_new_np, hl_new

    def evaluate_mem(self, scalars, grid_bits, actions, h_short, h_long):
        logits, value, _ = self.forward_mem(scalars, grid_bits, h_short, h_long)
        logps, entropies = [], []
        for i, logit in enumerate(logits):
            dist = torch.distributions.Categorical(logits=logit)
            logps.append(dist.log_prob(actions[:, i]))
            entropies.append(dist.entropy())
        logp = torch.stack(logps, dim=1).sum(dim=1)
        entropy = torch.stack(entropies, dim=1).sum(dim=1)
        return logp, value, entropy


# ---------------------------------------------------------------------------
# PPO
# ---------------------------------------------------------------------------
class PPO:
    def __init__(self, args, num_scalars, head_sizes, grid_cells, device):
        self.args = args
        self.num_scalars = num_scalars
        self.head_sizes = head_sizes
        self.device = device
        self.use_memory = bool(getattr(args, "memory", 0))
        self.use_long = int(getattr(args, "memory", 0)) == 1
        if self.use_memory:
            self.model = SumoPolicyMem(num_scalars, head_sizes, hidden=args.hidden,
                                       grid_cells=grid_cells,
                                       long_decay=getattr(args, "long_decay", 0.995),
                                       use_long=self.use_long).to(device)
        else:
            self.model = SumoPolicy(num_scalars, head_sizes, hidden=args.hidden, grid_cells=grid_cells).to(device)
        self.optimizer = optim.Adam(self.model.parameters(), lr=args.lr, eps=1e-5)

    def save(self, path, extra=None):
        payload = {
            "model": self.model.state_dict(),
            "optimizer": self.optimizer.state_dict(),
            "num_scalars": self.num_scalars,
            "head_sizes": self.head_sizes,
            "use_memory": self.use_memory,
            "use_long": bool(getattr(self, "use_long", True)),
            "long_decay": float(getattr(self.model, "long_decay", 0.995)),
            "args": vars(self.args),
        }
        if extra:
            payload.update(extra)
        os.makedirs(os.path.dirname(path) or ".", exist_ok=True)
        torch.save(payload, path)

    def load(self, path):
        payload = torch.load(path, map_location=self.device, weights_only=False)
        try:
            self.model.load_state_dict(payload["model"])
        except RuntimeError:
            if not self.use_memory:
                raise
            # Чекпоинт без памяти: переносим всё, что совпадает по форме,
            # а ствол дополняем нулями под новую (долгую) память.
            sd = payload["model"]
            new_sd = self.model.state_dict()
            for k, v in sd.items():
                if k == "trunk.0.weight":
                    n = min(v.shape[0], new_sd[k].shape[0])
                    m = min(v.shape[1], new_sd[k].shape[1])
                    new_sd[k][:n, :m] = v[:n, :m]
                elif k in new_sd and new_sd[k].shape == tuple(v.shape):
                    new_sd[k] = v
            self.model.load_state_dict(new_sd)
            # GRU инициализируем «почти прозрачным»: h_new ≈ tanh(trunk), то есть
            # политика стартует с прежнего поведения и память добавляет постепенно,
            # а не с нуля (иначе WR падает с 0.9 до 0.6 и половина боёв в таймаут).
            with torch.no_grad():
                H = self.model.hidden
                gru = self.model.gru
                gru.weight_ih.zero_()
                gru.weight_hh.zero_()
                gru.bias_ih.zero_()
                gru.bias_hh.zero_()
                # всё в нули: h_new = 0.5 * h_prev, то есть память стартует с нуля
            print("память включена: совместимые веса перенесены, GRU стартует прозрачным")
        if "optimizer" in payload:
            try:
                self.optimizer.load_state_dict(payload["optimizer"])
            except (ValueError, KeyError):
                print("оптимизатор не загружен (несовпадение параметров) — начинаем с нового")
        print("загружен чекпоинт: %s" % path)
        return payload

    def update(self, batch):
        args = self.args
        scalars_np = batch["scalars"]
        grids_np = batch["grids"]
        actions = batch["actions"]
        old_logp = batch["logp"]
        advantages = batch["advantages"]
        returns = batch["returns"]

        n = scalars_np.shape[0]
        totals = {"policy_loss": 0.0, "value_loss": 0.0, "entropy": 0.0, "kl": 0.0, "clipfrac": 0.0}
        updates = 0

        # Конвертируем весь батч один раз до цикла по эпохам (вместо 4× повторной
        # конвертации grids_to_bits и копирования на каждом минибатче).
        scalars_t = torch.from_numpy(np.ascontiguousarray(scalars_np)).to(self.device)
        grids_t = torch.from_numpy(grids_to_bits(grids_np)).to(self.device)
        actions_t = torch.from_numpy(actions.astype(np.int64, copy=False)).to(self.device)
        old_lp_t = torch.from_numpy(np.ascontiguousarray(old_logp)).to(self.device)
        adv_t = torch.from_numpy(np.ascontiguousarray(advantages)).to(self.device)
        ret_t = torch.from_numpy(np.ascontiguousarray(returns)).to(self.device)
        if self.use_memory:
            hs_t = torch.from_numpy(np.ascontiguousarray(batch["h_short"])).to(self.device)
            hl_t = torch.from_numpy(np.ascontiguousarray(batch["h_long"])).to(self.device)

        # На обновлении выгодно много потоков, на инференсе — один.
        torch.set_num_threads(args.update_threads)
        try:
            for _epoch in range(args.epochs):
                perm = torch.randperm(n, device=self.device)
                for start in range(0, n, args.minibatch):
                    mb = perm[start:start + args.minibatch]
                    if mb.numel() < 2:
                        continue
                    s = scalars_t[mb]
                    g = grids_t[mb]
                    a = actions_t[mb]
                    old_lp = old_lp_t[mb]
                    adv = adv_t[mb]
                    ret = ret_t[mb]

                    if self.use_memory:
                        logp, value, entropy = self.model.evaluate_mem(s, g, a, hs_t[mb], hl_t[mb])
                    else:
                        logp, value, entropy = self.model.evaluate(s, g, a)
                    ratio = torch.exp(logp - old_lp)
                    clipped = torch.clamp(ratio, 1.0 - args.clip, 1.0 + args.clip)
                    policy_loss = -torch.min(ratio * adv, clipped * adv).mean()
                    value_loss = 0.5 * (value - ret).pow(2).mean()
                    entropy_loss = -entropy.mean()
                    loss = policy_loss + args.vf_coef * value_loss + args.ent_coef * entropy_loss

                    self.optimizer.zero_grad(set_to_none=True)
                    loss.backward()
                    nn.utils.clip_grad_norm_(self.model.parameters(), args.max_grad_norm)
                    self.optimizer.step()

                    with torch.no_grad():
                        approx_kl = ((ratio - 1.0) - torch.log(ratio)).mean().item()
                        clipfrac = ((ratio - 1.0).abs() > args.clip).float().mean().item()
                    totals["policy_loss"] += policy_loss.item()
                    totals["value_loss"] += value_loss.item()
                    totals["entropy"] += entropy.mean().item()
                    totals["kl"] += approx_kl
                    totals["clipfrac"] += clipfrac
                    updates += 1
        finally:
            torch.set_num_threads(args.inf_threads)

        updates = max(updates, 1)
        return {k: v / updates for k, v in totals.items()}


# ---------------------------------------------------------------------------
# GAE
# ---------------------------------------------------------------------------
def compute_gae(rewards, dones, values, last_value, gamma, lam):
    """rewards/dones/values: [T, W, A]; last_value: [W, A]."""
    T, W, A = rewards.shape
    advantages = np.zeros_like(rewards, dtype=np.float32)
    last_gae = np.zeros((W, A), dtype=np.float32)
    for t in reversed(range(T)):
        next_value = last_value if t == T - 1 else values[t + 1]
        nonterminal = 1.0 - dones[t].astype(np.float32)
        delta = rewards[t] + gamma * next_value * nonterminal - values[t]
        last_gae = delta + gamma * lam * nonterminal * last_gae
        advantages[t] = last_gae
    returns = advantages + values
    return advantages, returns


# ---------------------------------------------------------------------------
# main
# ---------------------------------------------------------------------------
def parse_args():
    here = os.path.dirname(os.path.abspath(__file__))
    repo_dir = os.path.dirname(here)
    # Ищем собранный тренажёр: Windows (build-release/build) и Linux (build-linux).
    candidates = [
        os.path.join(repo_dir, "build-release", "DDNet-Trainer.exe"),
        os.path.join(repo_dir, "build-release", "DDNet-Trainer"),
        os.path.join(repo_dir, "build-linux", "DDNet-Trainer"),
        os.path.join(repo_dir, "build", "DDNet-Trainer.exe"),
        os.path.join(repo_dir, "build", "DDNet-Trainer"),
    ]
    default_exe = next((p for p in candidates if os.path.isfile(p)), candidates[0])

    p = argparse.ArgumentParser(description="PPO-обучение ИИ-сумо в DDNet (1 мозг, 2 ти)")
    p.add_argument("--map", default="block", help="имя карты (sv_map)")
    p.add_argument("--exe", default=default_exe, help="путь к DDNet-Trainer.exe")
    p.add_argument("--repo-dir", default=os.path.dirname(default_exe), help="рабочая папка для процессов")
    p.add_argument("--workers", type=int, default=min(12, max(1, (os.cpu_count() or 4) - 4)))
    p.add_argument("--netport-base", type=int, default=8400)
    p.add_argument("--frameskip", type=int, default=2)
    p.add_argument("--max-ticks", type=int, default=500)
    p.add_argument("--shaping", type=float, default=1.0)
    p.add_argument("--outcome-only", action="store_true",
                   help="только исходы: без наград за удары/хук/сближение и штрафов за время/нажатия")
    p.add_argument("--time-penalty", type=float, default=None,
                   help="штраф за тик; работает и с --outcome-only (по умолчанию 0.0005)")
    p.add_argument("--hook-reward", type=float, default=None,
                   help="награда за тик удержания противника крюком; работает и с --outcome-only")
    p.add_argument("--timeout-penalty", type=float, default=None,
                   help="штраф обоим за таймаут (по умолчанию 1.5)")
    p.add_argument("--rewards-file", default=None,
                   help="txt с наградами (ключ=значение), например ai_rewards.txt")
    p.add_argument("--reset-value", action="store_true",
                   help="сбросить value-голову при resume — нужно при смене шкалы награды")
    p.add_argument("--draw-penalty", type=float, default=0.0,
                   help="штраф обоим за ничью (одновременный фриз/смерть); 0 = выключено, рекомендую 1.0")
    p.add_argument("--opponent", choices=["frozen", "mirror", "random", "ghost", "fixed", "diverse"], default="frozen",
                   help="кем управляет второй ти: frozen, mirror, random, ghost, fixed или diverse (40%% история / 20%% топ / 20%% тень / 20%% self)")
    p.add_argument("--opponent-list", default="",
                   help="для --opponent fixed/diverse: пути к чекпоинтам через ';'")
    p.add_argument("--ghost-file", default=os.path.join(here, "ghost.pt"),
                   help="файл «тени» игрока для --opponent ghost/diverse")
    p.add_argument("--ghost-mix", type=float, default=0.5,
                   help="доля итераций против тени; остальные — против лиги снимков")
    p.add_argument("--opponent-update", type=int, default=40, help="как часто обновлять снимок противника (итераций)")
    p.add_argument("--league-size", type=int, default=3, help="сколько снимков держать в лиге противников")
    p.add_argument("--history-pool", type=int, default=60, help="для --opponent diverse: сколько исторических снимков хранить в пуле")
    p.add_argument("--opp-noise", type=float, default=0.0, help="вероятность случайного действия у соперника на шаге (напр. 0.07 = 7%%)")
    p.add_argument("--opp-temp-min", type=float, default=1.0, help="мин. температура сэмплирования соперника (напр. 0.85)")
    p.add_argument("--opp-temp-max", type=float, default=1.0, help="макс. температура сэмплирования соперника (напр. 1.35)")
    p.add_argument("--random-spawn", type=int, default=1)
    p.add_argument("--seed", type=int, default=1)

    p.add_argument("--total-steps", type=int, default=0, help="всего решений политики (0 = без ограничения)")
    p.add_argument("--minutes", type=float, default=0.0, help="остановиться через N минут (0 = без ограничения)")
    p.add_argument("--stop-key", type=int, default=1, help="останавливаться по нажатию любой клавиши (1/0)")
    p.add_argument("--export", type=int, default=1, help="авто-экспорт политики после обучения (1/0)")
    p.add_argument("--rollout", type=int, default=256, help="шагов на воркер за сбор")
    p.add_argument("--epochs", type=int, default=4)
    p.add_argument("--minibatch", type=int, default=1024)
    p.add_argument("--hidden", type=int, default=128)
    p.add_argument("--lr", type=float, default=2e-4)
    p.add_argument("--gamma", type=float, default=0.99)
    p.add_argument("--lam", type=float, default=0.95)
    p.add_argument("--clip", type=float, default=0.2)
    p.add_argument("--vf-coef", type=float, default=0.5)
    p.add_argument("--ent-coef", type=float, default=0.01)
    p.add_argument("--max-grad-norm", type=float, default=0.5)
    p.add_argument("--device", default="cpu")
    p.add_argument("--update-threads", type=int, default=4)
    p.add_argument("--inf-threads", type=int, default=1, help="число потоков torch (intra-op) на инференсе в роллауте")
    p.add_argument("--parallel-opp", type=int, default=0, help="1 = считать действия ученика и соперника параллельно в 2 потока")

    p.add_argument("--checkpoint-dir", default=os.path.join(here, "checkpoints"))
    p.add_argument("--log-dir", default=os.path.join(here, "logs"))
    p.add_argument("--save-every", type=int, default=10, help="сохранять чекпоинт каждые N итераций")
    p.add_argument("--resume", default="auto",
                   help="auto (по умолчанию) — продолжить с checkpoints/ppo_sumo.pt, если он есть; "
                        "none — начать с нуля; путь — продолжить с указанного файла")
    p.add_argument("--fresh", action="store_true", help="начать обучение с нуля, игнорируя чекпоинт")
    p.add_argument("--eval-only", action="store_true")
    p.add_argument("--print-every", type=int, default=1)
    p.add_argument("--memory", type=int, default=0, help="1 = память: GRU (краткая) + EMA-состояние (долгая, «характер соперника»)")
    p.add_argument("--long-decay", type=float, default=0.995, help="скорость забывания долгой памяти (ближе к 1 = дольше помнит)")
    p.add_argument("--refresh-fast-every", type=int, default=1, help="как часто пересобирать трассированный инференс (итераций)")
    return p.parse_args()


def apply_rewards_file(args):
    path = os.path.abspath(args.rewards_file) if args.rewards_file else None
    args.rewards_file = path
    if not path or not os.path.isfile(path):
        print("[!] файл наград не найден: %s" % path)
        return
    loaded = []
    with open(path, encoding="utf-8") as f:
        for line in f:
            line = line.strip()
            if not line or line.startswith("#") or line.startswith(";") or "=" not in line:
                continue
            key, value = line.split("=", 1)
            key = key.strip().lower()
            value = value.split("#", 1)[0].split(";", 1)[0].strip()
            if not key or not value:
                continue
            if key in ("draw_penalty", "ent_coef"):
                setattr(args, key, float(value))
                loaded.append(key)
            else:
                loaded.append(key)
    print("награды загружены из %s: %s" % (path, ", ".join(loaded)))


def main():
    args = parse_args()
    try:
        from console_font import set_console_font
        set_console_font()
    except Exception:
        pass
    if args.rewards_file:
        apply_rewards_file(args)
    torch.manual_seed(args.seed)
    np.random.seed(args.seed)
    try:
        torch.set_num_threads(args.inf_threads)
        torch.set_num_interop_threads(1)
    except RuntimeError:
        pass
    device = torch.device(args.device)
    rng = np.random.default_rng(args.seed)
    rng_opp = np.random.default_rng(args.seed + 1000003)

    env = VectorEnv(args)
    try:
        ppo = PPO(args, env.num_scalars, env.head_sizes, env.grid_cells, device)
        ppo.model.refresh_fast()

        # ------- продолжение с чекпоинта -------
        # По умолчанию обучение никогда не начинается «с нуля» молча: если рядом
        # лежит чекпоинт, веса, оптимизатор, счётчики и лига противников
        # восстанавливаются, и итерации продолжаются с того же места.
        resume_path = None
        if args.fresh:
            args.resume = "none"
        if args.resume and args.resume != "none":
            if args.resume == "auto":
                candidate = os.path.join(args.checkpoint_dir, "ppo_sumo.pt")
                if os.path.isfile(candidate):
                    resume_path = candidate
            else:
                resume_path = args.resume
                if not os.path.isfile(resume_path):
                    print("[!] чекпоинт %s не найден — начну с нуля" % resume_path)
                    resume_path = None

        resume_league = None
        if resume_path:
            try:
                payload = ppo.load(resume_path)
                iteration = int(payload.get("iteration", 0) or 0)
                decisions_done = int(payload.get("decisions", 0) or 0)
                resume_league = payload.get("league")
                saved_map = payload.get("map")
                saved_frameskip = payload.get("frameskip")
                print("продолжаю обучение: итерация %d, решений %d%s" %
                      (iteration, decisions_done,
                       (" (карта %s)" % saved_map) if saved_map else ""))
                if saved_map and saved_map != args.map:
                    print("[!] чекпоинт с карты '%s', а обучение идёт на '%s' — политика частично переносится"
                          % (saved_map, args.map))
                if saved_frameskip and int(saved_frameskip) != args.frameskip:
                    print("[!] в чекпоинте frameskip=%s, а сейчас %d — смешивать шаги не рекомендуется"
                          % (saved_frameskip, args.frameskip))
            except Exception as exc:  # noqa: BLE001
                print("[!] не удалось продолжить с %s: %s" % (resume_path, exc))
                print("    начинаю обучение с нуля")
                resume_league = None
                decisions_done = 0
                iteration = 0

        # После загрузки чекпоинта трассированный инференс всё ещё держит
        # СТАРЫЕ веса выходного слоя (w_out/b_out — клоны, а не ссылки).
        # Без пересборки первый роллаут после resume идёт со случайными
        # действиями, а обновление получает огромный KL. Пересобираем всегда.
        if resume_path:
            ppo.model.refresh_fast()

        if not resume_path:
            decisions_done = 0
            iteration = 0
            print("новое обучение с нуля" + (" (--fresh)" if args.fresh else " (чекпоинта нет)"))

        # При смене шкалы награды (например, с плотной на --outcome-only)
        # старая value-голова предсказывает совсем другие возвраты. Если её не
        # сбросить, первые advantage получаются сильно отрицательными и PPO
        # может развалить хорошую политику. Политику оставляем, value учим заново.
        if resume_path and args.reset_value:
            ppo.model.value.reset_parameters()
            ppo.optimizer = optim.Adam(ppo.model.parameters(), lr=args.lr, eps=1e-5)
            ppo.model.refresh_fast()
            print("value-голова сброшена под новую шкалу награды")

        start_time = time.time()
        last_log_time = start_time
        last_log_decisions = 0

        # Противник: лига снимков (стабильное обучение), текущая политика
        # (симметричный self-play), «тень» игрока или случайные действия.
        opponents = []
        history_pool = []
        ghost_model = None
        if args.opponent in ("frozen", "ghost"):
            import copy
            for _ in range(max(1, args.league_size)):
                opponents.append(copy.deepcopy(ppo.model).eval())
            if resume_league:
                restored = 0
                for idx in range(min(len(opponents), len(resume_league))):
                    try:
                        opponents[idx].load_state_dict(resume_league[idx])
                        opponents[idx].refresh_fast()
                        restored += 1
                    except Exception as exc:  # noqa: BLE001
                        print("[!] снимок лиги #%d не восстановлен: %s" % (idx, exc))
                if restored:
                    print("лига противников восстановлена: %d из %d снимков" % (restored, len(opponents)))
            print("противник: лига из %d снимков, обновление каждые %d итераций" %
                  (len(opponents), args.opponent_update))
            if args.opponent == "ghost":
                if os.path.isfile(args.ghost_file):
                    try:
                        payload = torch.load(args.ghost_file, map_location=device, weights_only=False)
                        ghost_model = SumoPolicy(int(payload.get("num_scalars", env.num_scalars)),
                                                 list(payload.get("head_sizes", env.head_sizes)),
                                                 hidden=int(payload.get("hidden", args.hidden)),
                                                 grid_cells=env.grid_cells).to(device).eval()
                        ghost_model.load_state_dict(payload["model"])
                        ghost_model.refresh_fast()
                        print("соперник: ТЕНЬ игрока (%s, %s примеров) — %.0f%% итераций против неё"
                              % (os.path.basename(args.ghost_file), payload.get("samples", "?"),
                                 100.0 * args.ghost_mix))
                    except Exception as exc:  # noqa: BLE001
                        print("[!] не загрузил тень (%s) — играю только против лиги" % exc)
                        ghost_model = None
                else:
                    print("[!] нет файла тени %s — играю только против лиги" % args.ghost_file)
        elif args.opponent == "fixed":
            paths = [p.strip() for p in args.opponent_list.split(";") if p.strip()]
            if not paths:
                print("[!] --opponent fixed без --opponent-list — включаю mirror")
                args.opponent = "mirror"
            else:
                for path in paths:
                    if not os.path.isfile(path):
                        print("[!] соперник не найден: %s" % path)
                        continue
                    try:
                        payload = torch.load(path, map_location=device, weights_only=False)
                        hidden = int(payload.get("hidden", args.hidden))
                        heads = list(payload.get("head_sizes", env.head_sizes))
                        nscal = int(payload.get("num_scalars", env.num_scalars))
                        if payload.get("use_memory", False):
                            om = SumoPolicyMem(nscal, heads, hidden=hidden, grid_cells=env.grid_cells,
                                               use_long=bool(payload.get("use_long", False))).to(device).eval()
                        else:
                            om = SumoPolicy(nscal, heads, hidden=hidden, grid_cells=env.grid_cells).to(device).eval()
                        om.load_state_dict(payload["model"])
                        om.refresh_fast()
                        om._ckpt_path = path
                        opponents.append(om)
                        print("фиксированный соперник: %s (%d решений)" %
                              (os.path.basename(os.path.dirname(path)), payload.get("decisions", 0)))
                    except Exception as exc:  # noqa: BLE001
                        print("[!] не загрузил соперника %s: %s" % (path, exc))
                print("противник: список из %d моделей + self каждую 11-ю итерацию" % len(opponents))
        elif args.opponent == "diverse":
            import copy
            # 1) Топ-модели из --opponent-list
            paths = [p.strip() for p in args.opponent_list.split(";") if p.strip()]
            for path in paths:
                if not os.path.isfile(path):
                    print("[!] топ-соперник не найден: %s" % path)
                    continue
                try:
                    payload = torch.load(path, map_location=device, weights_only=False)
                    hidden = int(payload.get("hidden", args.hidden))
                    heads = list(payload.get("head_sizes", env.head_sizes))
                    nscal = int(payload.get("num_scalars", env.num_scalars))
                    if payload.get("use_memory", False):
                        om = SumoPolicyMem(nscal, heads, hidden=hidden, grid_cells=env.grid_cells,
                                           use_long=bool(payload.get("use_long", False))).to(device).eval()
                    else:
                        om = SumoPolicy(nscal, heads, hidden=hidden, grid_cells=env.grid_cells).to(device).eval()
                    om.load_state_dict(payload["model"])
                    om.refresh_fast()
                    om._ckpt_path = path
                    opponents.append(om)
                    print("топ-соперник: %s (%d решений)" %
                          (os.path.basename(os.path.dirname(path)), payload.get("decisions", 0)))
                except Exception as exc:  # noqa: BLE001
                    print("[!] не загрузил топ-соперника %s: %s" % (path, exc))
            # 2) Исторический пул снимков (до --history-pool моделей)
            history_pool = [copy.deepcopy(ppo.model).eval()]
            history_pool[0].refresh_fast()
            if resume_league:
                for sd in resume_league[:max(1, args.history_pool)]:
                    try:
                        hm = copy.deepcopy(ppo.model).eval()
                        hm.load_state_dict(sd)
                        hm.refresh_fast()
                        history_pool.append(hm)
                    except Exception:
                        pass
            # 3) Тень игрока
            if args.ghost_file and os.path.isfile(args.ghost_file):
                try:
                    payload = torch.load(args.ghost_file, map_location=device, weights_only=False)
                    ghost_model = SumoPolicy(int(payload.get("num_scalars", env.num_scalars)),
                                             list(payload.get("head_sizes", env.head_sizes)),
                                             hidden=int(payload.get("hidden", args.hidden)),
                                             grid_cells=env.grid_cells).to(device).eval()
                    ghost_model.load_state_dict(payload["model"])
                    ghost_model.refresh_fast()
                    print("тень игрока загружена: %s (%s примеров)" %
                          (os.path.basename(args.ghost_file), payload.get("samples", "?")))
                except Exception as exc:  # noqa: BLE001
                    print("[!] не загрузил тень (%s)" % exc)
                    ghost_model = None
            print("противник: DIVERSE (40%% история [пул до %d], 20%% топ [%d], 20%% тень [%s], 20%% self | шум %.0f%%, темп %.2f..%.2f)" %
                  (args.history_pool, len(opponents), "да" if ghost_model else "нет",
                   100.0 * args.opp_noise, args.opp_temp_min, args.opp_temp_max))
        elif args.opponent == "random":
            print("противник: случайные действия")
        else:
            print("противник: текущая политика (симметричный self-play)")

        obs_scalars, obs_grids = env.last_obs
        num_workers = len(env.workers)
        head_sizes = env.head_sizes
        use_mem = bool(getattr(ppo, "use_memory", False))
        if use_mem:
            # Краткосрочная память (сбрасывается на новом эпизоде) и долгая
            # (живёт всё обучение — «характер соперника»).
            mem_hs = np.zeros((num_workers, ppo.model.hidden), dtype=np.float32)
            mem_hl = np.zeros((num_workers, ppo.model.hidden), dtype=np.float32)
        wins0_prev = env.episode_wins[0]
        episodes_prev = env.episodes

        deadline = time.time() + args.minutes * 60.0 if args.minutes > 0 else None
        if deadline is None and args.total_steps <= 0:
            print("обучение без ограничения времени: нажми любую клавишу (или Ctrl+C), чтобы остановить и сохранить")

        stop = {"flag": False}

        def _on_sigint(_signum, _frame):
            stop["flag"] = True

        try:
            signal.signal(signal.SIGINT, _on_sigint)
        except (ValueError, OSError):
            pass

        T = args.rollout
        W = num_workers
        buf_scalars = np.empty((T, W, env.num_scalars), dtype=np.float32)
        buf_grids = np.empty((T, W, env.grid_cells), dtype=np.uint8)
        buf_actions = np.empty((T, W, env.num_heads), dtype=np.int32)
        buf_logp = np.empty((T, W), dtype=np.float32)
        buf_values = np.empty((T, W), dtype=np.float32)
        buf_rewards = np.empty((T, W), dtype=np.float32)
        buf_dones = np.empty((T, W), dtype=bool)
        if use_mem:
            buf_hs = np.empty((T, W, ppo.model.hidden), dtype=np.float32)
            buf_hl = np.empty((T, W, ppo.model.hidden), dtype=np.float32)
        actions_env = np.empty((W, 2, env.num_heads), dtype=np.int32)

        opp_pool = ThreadPoolExecutor(max_workers=1) if args.parallel_opp else None

        def _compute_opp(s1_arr, g1_arr, opp_m, opp_temp=1.0):
            if args.opponent == "mirror":
                a1_out, _, _, _, _ = ppo.model.act_mem(
                    s1_arr, grids_to_bits(g1_arr), mem_hs, mem_hl, rng_opp, temp=opp_temp)
            elif args.opponent in ("frozen", "ghost", "fixed", "diverse") and opp_m is not None:
                if getattr(opp_m, "use_memory", False):
                    z1 = np.zeros((W, opp_m.hidden), dtype=np.float32)
                    a1_out, _, _, _, _ = opp_m.act_mem(
                        s1_arr, grids_to_bits(g1_arr), z1, z1, rng_opp, temp=opp_temp)
                else:
                    a1_out, _, _, _ = opp_m.act_numpy(
                        torch.from_numpy(s1_arr), torch.from_numpy(grids_to_bits(g1_arr)), rng_opp, temp=opp_temp)
            else:
                a1_out = np.stack([rng_opp.integers(0, n, size=W) for n in head_sizes], axis=1).astype(np.int32)
                return a1_out
            if args.opp_noise > 0.0:
                mask = rng_opp.random(W) < args.opp_noise
                if mask.any():
                    k = int(mask.sum())
                    rand_a = np.stack([rng_opp.integers(0, n, size=k) for n in head_sizes], axis=1).astype(np.int32)
                    a1_out[mask] = rand_a
            return a1_out

        while not args.eval_only:
            if deadline is not None:
                if time.time() >= deadline:
                    break
            elif args.total_steps > 0 and decisions_done >= args.total_steps:
                break
            if stop["flag"]:
                print("\nостановка (Ctrl+C) — сохраняю чекпоинт...")
                break
            if args.stop_key and msvcrt is not None:
                try:
                    if msvcrt.kbhit():
                        msvcrt.getch()
                        print("\nостановка по клавише — сохраняю чекпоинт...")
                        break
                except OSError:
                    pass
            iteration += 1
            t_roll_start = time.perf_counter()

            # выбираем соперника на эту итерацию
            opp_temp = 1.0
            if args.opp_temp_max > args.opp_temp_min:
                opp_temp = float(rng.uniform(args.opp_temp_min, args.opp_temp_max))
            elif args.opp_temp_min != 1.0:
                opp_temp = float(args.opp_temp_min)

            if args.opponent == "diverse":
                r = float(rng.random())
                if r < 0.40 and history_pool:
                    opp_model = history_pool[int(rng.integers(len(history_pool)))]
                elif r < 0.60 and opponents:
                    opp_model = opponents[int(rng.integers(len(opponents)))]
                elif r < 0.80 and ghost_model is not None:
                    opp_model = ghost_model
                else:
                    opp_model = ppo.model
            elif args.opponent == "fixed" and opponents:
                slot = (iteration - 1) % (len(opponents) + 1)
                opp_model = opponents[slot] if slot < len(opponents) else ppo.model
                print("[соперник] итерация %d: %s" %
                      (iteration, os.path.basename(os.path.dirname(getattr(opp_model, "_ckpt_path", ""))) or
                       ("self" if opp_model is ppo.model else "?")))
            else:
                opp_model = opponents[int(rng.integers(len(opponents)))] if opponents else None
                # Смешиваем «тень» игрока с лигой: иначе бот заучит одного соперника.
                if ghost_model is not None and rng.random() < args.ghost_mix:
                    opp_model = ghost_model

            same_model = (
                (not use_mem)
                and args.opp_noise == 0.0
                and opp_temp == 1.0
                and (args.opponent == "mirror" or opp_model is ppo.model)
            )
            inf_sec = 0.0
            env_sec = 0.0

            for _t in range(T):
                t0 = time.perf_counter()
                # Агент 0 — ученик, агент 1 — противник.
                # Сначала сохраняем текущие наблюдения агента 0 в буфер роллаута
                # (env.step перезапишет obs_scalars/obs_grids на месте).
                buf_scalars[_t] = obs_scalars[:, 0, :]
                buf_grids[_t] = obs_grids[:, 0, :]

                if same_model:
                    # Один общий прогон нейросети на батче 2*W вместо двух мелких.
                    s_both = obs_scalars.reshape(W * 2, env.num_scalars)
                    g_both = obs_grids.reshape(W * 2, env.grid_cells)
                    a_both, lp_both, v_both, _ent = ppo.model.act_numpy(
                        torch.from_numpy(s_both), torch.from_numpy(grids_to_bits(g_both)), rng)
                    a0 = a_both[0::2]
                    a1 = a_both[1::2]
                    lp0 = lp_both[0::2]
                    v0 = v_both[0::2]
                else:
                    s0 = buf_scalars[_t]
                    g0 = buf_grids[_t]
                    s1 = np.ascontiguousarray(obs_scalars[:, 1, :])
                    g1 = obs_grids[:, 1, :]

                    fut_a1 = opp_pool.submit(_compute_opp, s1, g1, opp_model, opp_temp) if opp_pool is not None else None

                    if use_mem:
                        buf_hs[_t] = mem_hs
                        buf_hl[_t] = mem_hl
                        a0, lp0, v0, hs_new, hl_new = ppo.model.act_mem(
                            s0, grids_to_bits(g0), mem_hs, mem_hl, rng)
                    else:
                        a0, lp0, v0, _ent = ppo.model.act_numpy(
                            torch.from_numpy(s0), torch.from_numpy(grids_to_bits(g0)), rng)

                    if fut_a1 is not None:
                        a1 = fut_a1.result()
                    else:
                        a1 = _compute_opp(s1, g1, opp_model, opp_temp)

                actions_env[:, 0, :] = a0
                actions_env[:, 1, :] = a1
                t1 = time.perf_counter()
                inf_sec += t1 - t0
                (obs_scalars, obs_grids), rewards, dones = env.step(actions_env)
                env_sec += time.perf_counter() - t1

                if use_mem:
                    mem_hs = hs_new
                    mem_hl = hl_new
                    # эпизод кончился — краткосрочную память обнуляем,
                    # долгая («характер соперника») остаётся
                    done0 = dones[:, 0]
                    if done0.any():
                        mem_hs[done0] = 0.0

                buf_actions[_t] = a0
                buf_logp[_t] = lp0
                buf_values[_t] = v0
                buf_rewards[_t] = rewards[:, 0]
                buf_dones[_t] = dones[:, 0]

                decisions_done += 1

            # значения для бутстрапа: только агент 0 (ученик)
            s_last = np.ascontiguousarray(obs_scalars[:, 0, :])
            g_last = obs_grids[:, 0, :]
            if use_mem:
                with torch.no_grad():
                    _lg, last_value, _h = ppo.model.forward_mem(
                        torch.from_numpy(s_last),
                        torch.from_numpy(grids_to_bits(g_last)),
                        torch.from_numpy(mem_hs),
                        torch.from_numpy(mem_hl))
            else:
                with torch.no_grad():
                    _logits, last_value = ppo.model(
                        torch.from_numpy(s_last),
                        torch.from_numpy(grids_to_bits(g_last)))
            last_value = last_value.cpu().numpy().astype(np.float32)

            rewards_3d = buf_rewards.reshape(T, W, 1)
            dones_3d = buf_dones.reshape(T, W, 1)
            values_3d = buf_values.reshape(T, W, 1)
            advantages, returns = compute_gae(rewards_3d, dones_3d, values_3d, last_value.reshape(W, 1),
                                              args.gamma, args.lam)

            batch = {
                "scalars": buf_scalars.reshape(T * W, env.num_scalars),
                "grids": buf_grids.reshape(T * W, env.grid_cells),
                "actions": buf_actions.reshape(T * W, env.num_heads),
                "logp": buf_logp.reshape(-1),
                "values": values_3d.reshape(-1),
                "advantages": advantages.reshape(-1),
                "returns": returns.reshape(-1),
            }
            if use_mem:
                batch["h_short"] = buf_hs.reshape(T * W, ppo.model.hidden)
                batch["h_long"] = buf_hl.reshape(T * W, ppo.model.hidden)
            adv = batch["advantages"]
            batch["advantages"] = (adv - adv.mean()) / (adv.std() + 1e-8)

            t_upd_start = time.perf_counter()
            roll_sec = t_upd_start - t_roll_start
            metrics = ppo.update(batch)
            upd_sec = time.perf_counter() - t_upd_start
            # Веса изменились — обновляем склеенные матрицы инференса.
            if iteration % args.refresh_fast_every == 0:
                ppo.model.refresh_fast()

            # ------- лог -------
            now = time.time()
            stats = env.stats()
            episode_rewards = rewards_3d.sum(axis=0).mean()
            new_wins = env.episode_wins[0] - wins0_prev
            new_eps = env.episodes - episodes_prev
            wins0_prev = env.episode_wins[0]
            episodes_prev = env.episodes
            winrate = (new_wins / new_eps) if new_eps > 0 else 0.0
            if iteration % args.print_every == 0:
                elapsed = now - start_time
                window_decisions = decisions_done - last_log_decisions
                window_time = max(now - last_log_time, 1e-6)
                tick_rate = env.total_ticks / max(elapsed, 1e-6)
                print(
                    "итер %4d | решений %8d | %.0f реш/с | %.0f тик/с (%.0fx) | roll %.2fs (inf %.2f env %.2f) upd %.2fs | эпизодов %5d (таймаут %4d, ничьих %4d) | "
                    "WR %.2f | ср.длина %5.1f | R %.2f | pi %.4f | v %.4f | H %.3f | KL %.4f" %
                    (iteration, decisions_done, window_decisions / window_time, tick_rate, tick_rate / 50.0,
                     roll_sec, inf_sec, env_sec, upd_sec,
                     stats["episodes"], stats["timeouts"], stats["draws"], winrate, stats["avg_len"],
                     episode_rewards, metrics["policy_loss"], metrics["value_loss"],
                     metrics["entropy"], metrics["kl"])
                )
                sys.stdout.flush()
                last_log_time = now
                last_log_decisions = decisions_done

            if args.opponent == "diverse" and iteration % args.opponent_update == 0:
                import copy
                snap = copy.deepcopy(ppo.model).eval()
                snap.refresh_fast()
                if len(history_pool) < max(1, args.history_pool):
                    history_pool.append(snap)
                else:
                    # Случайно заменяем один из старых снимков, сохраняя разнообразие
                    history_pool[int(rng.integers(len(history_pool)))] = snap
                print("исторический пул обновлён: %d/%d снимков (итер %d)" %
                      (len(history_pool), args.history_pool, iteration))
            elif args.opponent != "fixed" and opponents and iteration % args.opponent_update == 0:
                slot = (iteration // max(1, args.opponent_update)) % len(opponents)
                opponents[slot].load_state_dict(ppo.model.state_dict())
                opponents[slot].refresh_fast()
                print("снимок противника #%d обновлён (итер %d)" % (slot, iteration))

            if iteration % args.save_every == 0:
                path = os.path.join(args.checkpoint_dir, "ppo_sumo.pt")
                ppo.save(path, extra={"iteration": iteration, "decisions": decisions_done,
                                      "map": args.map, "frameskip": args.frameskip,
                                      "league": [] if args.opponent == "fixed" else [opp.state_dict() for opp in opponents]})
                print("чекпоинт сохранён: %s" % path)

        path = os.path.join(args.checkpoint_dir, "ppo_sumo.pt")
        ppo.save(path, extra={"iteration": iteration, "decisions": decisions_done,
                              "map": args.map, "frameskip": args.frameskip,
                              "league": [] if args.opponent == "fixed" else [opp.state_dict() for opp in opponents]})
        print("готово. Чекпоинт: %s" % path)

        # Авто-экспорт, чтобы сервер сразу подхватил новую политику.
        if args.export:
            try:
                import subprocess as _sp
                script = os.path.join(os.path.dirname(os.path.abspath(__file__)), "export_policy.py")
                _sp.run([sys.executable, script, path], check=False)
            except Exception as exc:  # noqa: BLE001
                print("не удалось авто-экспортировать политику: %s" % exc)
        else:
            print("авто-экспорт отключён (--export 0)")
    finally:
        if "opp_pool" in locals() and opp_pool is not None:
            opp_pool.shutdown(wait=False)
        env.close()


if __name__ == "__main__":
    main()
