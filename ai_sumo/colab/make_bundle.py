#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
Собирает архив с исходниками для обучения на Google Colab (Linux).

Запуск на Windows:
    py -3.14 ai_sumo\\colab\\make_bundle.py

Результат: ai_sumo/colab/ddnet_ai_bundle.zip
Его надо загрузить в Colab и распаковать.
"""

import os
import sys
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
AI_SUMO = os.path.dirname(HERE)
REPO = os.path.dirname(AI_SUMO)
OUT = os.path.join(HERE, "ddnet_ai_bundle.zip")

# Что кладём в архив (относительно корня репозитория).
INCLUDE_DIRS = ["src", "cmake"]
INCLUDE_FILES = ["CMakeLists.txt", "Cargo.toml", "Cargo.lock", "license.txt"]
# Карты: только те, что нужны для обучения (все .map из data/maps).
INCLUDE_MAPS = True
# Чекпоинт, чтобы можно было продолжить обучение с ПК.
INCLUDE_CHECKPOINT = True

EXCLUDE_PARTS = {".git", "build", "build-release", "build-vs", "yolo_ai", "ddnet-libs",
                 "__pycache__", "checkpoints", "logs"}


def collect():
    files = []
    for d in INCLUDE_DIRS:
        base = os.path.join(REPO, d)
        if not os.path.isdir(base):
            continue
        for root, dirs, names in os.walk(base):
            dirs[:] = [x for x in dirs if x not in EXCLUDE_PARTS]
            for name in names:
                path = os.path.join(root, name)
                rel = os.path.relpath(path, REPO)
                files.append((path, rel))

    for f in INCLUDE_FILES:
        path = os.path.join(REPO, f)
        if os.path.isfile(path):
            files.append((path, f))

    if INCLUDE_MAPS:
        maps_dir = os.path.join(REPO, "data", "maps")
        if os.path.isdir(maps_dir):
            for name in os.listdir(maps_dir):
                if name.endswith(".map"):
                    files.append((os.path.join(maps_dir, name), os.path.join("data", "maps", name)))
        # конфиг сервера (чтобы карта стартовала сразу)
        cfg = os.path.join(REPO, "data", "autoexec_server.cfg")
        if os.path.isfile(cfg):
            files.append((cfg, "data/autoexec_server.cfg"))

    # python-часть
    for name in ("train.py", "export_policy.py", "README.md"):
        path = os.path.join(AI_SUMO, name)
        if os.path.isfile(path):
            files.append((path, os.path.join("ai_sumo", name)))
    tools = os.path.join(AI_SUMO, "tools")
    if os.path.isdir(tools):
        for name in os.listdir(tools):
            files.append((os.path.join(tools, name), os.path.join("ai_sumo", "tools", name)))

    if INCLUDE_CHECKPOINT:
        ckpt = os.path.join(AI_SUMO, "checkpoints", "ppo_sumo.pt")
        if os.path.isfile(ckpt):
            files.append((ckpt, "ai_sumo/checkpoints/ppo_sumo.pt"))

    # скрипт установки
    setup = os.path.join(HERE, "setup_and_train.sh")
    if os.path.isfile(setup):
        files.append((setup, "setup_and_train.sh"))

    return files


def main():
    files = collect()
    total = sum(os.path.getsize(p) for p, _ in files)
    print("файлов: %d, размер исходников: %.1f МБ" % (len(files), total / 1024 / 1024))

    with zipfile.ZipFile(OUT, "w", zipfile.ZIP_DEFLATED, compresslevel=6) as z:
        for path, rel in files:
            z.write(path, rel)

    print("готово: %s (%.1f МБ)" % (OUT, os.path.getsize(OUT) / 1024 / 1024))
    return 0


if __name__ == "__main__":
    sys.exit(main())
