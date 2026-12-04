# AI DDNet Sumo

Экспериментальный форк DDNet с обучением ИИ для сумо 1v1 и запуском политик на сервере.

## Что внутри

- `src/game/server/ai_player.cpp` — серверный ИИ, две политики, запись «тени».
- `src/game/training/` — C++ тренер/PPO-эксперименты.
- `ai_sumo/` — Python-обучение, экспорт политик, оценка и турниры.
- `models/` — часть чекпоинтов (оригинальная 8M и лучшие ветки).
- `policies/` — готовые `ai_policy*.bin` для сервера.
- `data/` — карта `block` и конфиги сервера.
- `ОБУЧАТЬ*.bat` — готовые сценарии обучения.

## Обучение

```cmd
py -3.14 ai_sumo\train.py --map block --workers 16 --opponent frozen --league-size 3 --opponent-update 40 --lr 0.0002 --ent-coef 0.01 --checkpoint-dir models\my_run
```

Или через `ОБУЧАТЬ.bat`.

## Оценка

```cmd
py -3.14 ai_sumo\eval_models.py --a models\orig8m\ppo_sumo.pt --b models\2026-11-04_17-36\ppo_sumo.pt --episodes 100 --workers 4
```

Турнир:

```cmd
py -3.14 ai_sumo\tournament.py --episodes 100 --workers 6
```

## Сервер

`build-release` в репозиторий не входит. Сборка:

```cmd
cmake -S . -B build-release -DCLIENT=ON -DSERVER=ON
cmake --build build-release --target game-server
```

Политику положить рядом с `DDNet-Server.exe` как `ai_policy.bin`, второй ИИ — `ai_policy_8m.bin` (опционально).

## Заметки

- Оригинальная 8M: `models/orig8m/ppo_sumo.pt`, 8 448 000 решений, v2 без памяти.
- Лучшие результаты турнира на 100 эпизодов/пара: 8M, 8.75M, 8.50M, 9.99M_mem.
- Обучение с изменением наград/памяти/ghost без контроля деградировало относительно 8M.
