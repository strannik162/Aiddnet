#!/usr/bin/env bash
# Установка и обучение ИИ-сумо на Google Colab (Linux).
# Запуск в ячейке:  !bash setup_and_train.sh
# Параметры:        MINUTES=240 WORKERS=2 bash setup_and_train.sh
set -e

MINUTES=${MINUTES:-120}
WORKERS=${WORKERS:-2}
MAP=${MAP:-block}
FRAMESKIP=${FRAMESKIP:-4}
SHAPING=${SHAPING:-1}

echo "=== 1/4 зависимости ==="
apt-get -qq update
apt-get -qq install -y cmake ninja-build g++ pkg-config \
    libcurl4-openssl-dev libsqlite3-dev zlib1g-dev unzip >/dev/null

python3 -m pip install -q torch numpy

echo "=== 2/4 Rust (нужен для сборки движка) ==="
if ! command -v cargo >/dev/null 2>&1; then
    curl --proto '=https' --tlsv1.2 -sSf https://sh.rustup.rs | sh -s -- -y >/dev/null
fi
source "$HOME/.cargo/env"

echo "=== 3/4 распаковка и сборка ==="
if [ -f ddnet_ai_bundle.zip ] && [ ! -d ddnet ]; then
    unzip -q ddnet_ai_bundle.zip -d ddnet
fi
cd ddnet

cmake -S . -B build-linux -G Ninja \
    -DCMAKE_BUILD_TYPE=Release \
    -DCLIENT=OFF -DTOOLS=OFF -DSERVER=ON \
    -DDOWNLOAD_GTEST=OFF -DANTIBOT=OFF \
    -DPREFER_BUNDLED_LIBS=OFF > build.log 2>&1 || { tail -40 build.log; exit 1; }

cmake --build build-linux --target game-server-trainer -j "$(nproc)" >> build.log 2>&1 || { tail -40 build.log; exit 1; }

mkdir -p build-linux/data/maps
cp -f data/maps/*.map build-linux/data/maps/ 2>/dev/null || true
if [ -f build-linux/data/autoexec_server.cfg ]; then
    :
fi

echo "=== 4/4 обучение (${MINUTES} мин, ${WORKERS} воркеров, карта ${MAP}) ==="
python3 ai_sumo/train.py \
    --exe build-linux/DDNet-Trainer \
    --repo-dir build-linux \
    --map "$MAP" \
    --workers "$WORKERS" \
    --frameskip "$FRAMESKIP" \
    --shaping "$SHAPING" \
    --minutes "$MINUTES" \
    --checkpoint-dir ai_sumo/checkpoints \
    --log-dir ai_sumo/logs

echo "=== готово ==="
ls -lh ai_sumo/checkpoints/ 2>/dev/null || true
python3 ai_sumo/export_policy.py ai_sumo/checkpoints/ppo_sumo.pt
echo "Скачайте ai_policy.bin и положите его рядом с DDNet-Server.exe"
