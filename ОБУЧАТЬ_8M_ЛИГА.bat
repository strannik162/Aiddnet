@echo off
title DDNet 8M fixed league
chcp 65001 >nul
mode con cols=120 lines=35 >nul
cd /d "%~dp0"

set "CKPT_DIR=%~dp0models\2026-12-04_11-00_fixed_league"
set "CKPT_SRC=D:\MovedFromC\scratch\ddnet_old_models_2026-11-04\checkpoints\ppo_sumo_night_8450k.pt"
set "OPP=D:\MovedFromC\scratch\ddnet\models\2026-11-04_12-46\ppo_sumo.pt;D:\MovedFromC\scratch\ddnet\models\2026-11-04_13-10\ppo_sumo.pt;D:\MovedFromC\scratch\ddnet\models\2026-12-01_18-10\ppo_sumo.pt;D:\MovedFromC\scratch\ddnet\models\2026-11-04_13-36\ppo_sumo.pt;D:\MovedFromC\scratch\ddnet\models\2026-12-02_20-10\ppo_sumo.pt;D:\MovedFromC\scratch\ddnet\models\2026-11-04_17-36\ppo_sumo.pt;D:\MovedFromC\scratch\ddnet\models\2026-11-04_23-05\ppo_sumo.pt;D:\MovedFromC\scratch\ddnet_old_models_2026-11-04\checkpoints\ppo_sumo_night_8450k.pt;D:\MovedFromC\scratch\ddnet\models\2026-10-31_10-17\ppo_sumo.pt;D:\MovedFromC\scratch\ddnet\models\2026-12-03_23-11_controlled\ppo_sumo.pt"
if not exist "%CKPT_DIR%" mkdir "%CKPT_DIR%"
if not exist "%CKPT_SRC%" (
  echo [!] Нет исходного 8M-чекпоинта: %CKPT_SRC%
  pause
  exit /b 1
)
set "PYTHONIOENCODING=utf-8"
set MODE=--resume "%CKPT_SRC%"

:loop
if exist "%~dp0STOP_TRAINING.flag" (
  echo Найден STOP_TRAINING.flag — обучение остановлено.
  pause
  exit /b 0
)

echo.
echo === Час обучения: %date% %time% ===
echo Лига: 10 моделей, 11-я итерация — self.
"C:\Users\Артем\AppData\Local\Python\pythoncore-3.14-64\python.exe" "%~dp0ai_sumo\train.py" --map block --workers 16 --minutes 60 --shaping 1 --frameskip 2 --max-ticks 500 --seed 1 --opponent fixed --opponent-list "%OPP%" --update-threads 4 --epochs 4 --lr 0.0002 --ent-coef 0.01 --stop-key 0 %MODE% --checkpoint-dir "%CKPT_DIR%" --log-dir "%~dp0ai_sumo\logs_fixed" --export 0
set "MODE=--resume auto"

echo.
echo Час закончен. Чекпоинт сохранён, перезапускаю через 10 секунд...
timeout /t 10 >nul
goto loop
