# Обучение на Google Colab

Важно понимать: **обучение упирается в CPU, не в GPU.** Симуляция DDNet и PPO-сеть
маленькие, видеокарта не используется. Поэтому:

- твой ПК (16 ядер) → ~260× реального времени;
- Colab бесплатный (2 vCPU) → примерно в 4–8 раз медленнее ПК;
- Colab Pro (8 vCPU) → примерно как твой ПК.

Смысл Colab — не скорость, а «пусть учится, пока компьютер выключен».

---

## Шаг 1. Собрать архив на ПК

```
py -3.14 ai_sumo\colab\make_bundle.py
```

Появится файл:

```
ai_sumo\colab\ddnet_ai_bundle.zip
```

Внутри: исходники DDNet (без .git и сборок), карты, `train.py`, чекпоинт (если есть).

## Шаг 2. Загрузить в Colab

1. Открой https://colab.research.google.com → New notebook.
2. Слева значок папки → **Upload** → загрузи `ddnet_ai_bundle.zip` в `/content`.
3. В ячейке выполни:

```bash
!mkdir -p ddnet && unzip -q ddnet_ai_bundle.zip -d ddnet && cd ddnet && MINUTES=240 WORKERS=2 bash setup_and_train.sh
```

Скрипт сам поставит cmake/ninja/rust, соберёт `DDNet-Trainer` и запустит обучение.
Первая сборка — 10–20 минут, дальше только обучение.

Параметры задаются переменными перед `bash`:

| Переменная | По умолчанию | Смысл |
|---|---|---|
| `MINUTES` | 120 | сколько минут учить |
| `WORKERS` | 2 | процессов-симуляций (на free Colab 2) |
| `MAP` | block | карта |
| `FRAMESKIP` | 4 | тиков на решение |
| `SHAPING` | 1 | вспомогательная награда |

## Шаг 3. Забрать результат

В конце скрипт печатает путь и делает экспорт. В панели файлов слева:
`ddnet/ai_sumo/ai_policy.bin` → правой кнопкой **Download**.

Положи этот файл рядом с `DDNet-Server.exe` (в `build` и/или `build-release`) —
и ИИ на сервере будет играть уже новой политикой.

## Продолжить обучение (важно)

Обычный запуск начинает с нуля. Чтобы продолжить с чекпоинта, запусти вручную:

```bash
!cd ddnet && python3 ai_sumo/train.py \
    --exe build-linux/DDNet-Trainer --repo-dir build-linux \
    --map block --workers 2 --minutes 240 \
    --resume ai_sumo/checkpoints/ppo_sumo.pt
```

Скачай `ai_sumo/checkpoints/ppo_sumo.pt` перед закрытием сессии и загружай обратно
в следующей — иначе прогресс потеряется (Colab удаляет диск после отключения).

## Если сборка упала

Скрипт печатает последние 40 строк `build.log`. Частые причины:

- нет `libcurl4-openssl-dev` / `libsqlite3-dev` → повтори установку apt;
- Rust не встал → `source $HOME/.cargo/env` и повтори;
- кончилось место → Runtime → Disconnect and delete runtime.

## Ограничения

- Карта `block` входит в архив; другую карту положи в `data/maps` **до** упаковки архива.
- На free Colab сессия живёт ~12 часов и обрывается при простое — используй
  `MINUTES` поменьше (например, 240) и сохраняй чекпоинт.
- GPU-режим ничего не ускорит, можно оставить CPU.
