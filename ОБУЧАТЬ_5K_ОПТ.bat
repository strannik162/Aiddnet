@echo off
title DDNet 5k optimized training
chcp 65001 >nul
mode con cols=120 lines=35 >nul
cd /d "%~dp0"

set "CKPT_DIR=%~dp0models\2026-12-04_21-10_5k_opt"
set "CKPT_SRC=D:\MovedFromC\scratch\ddnet_old_models_2026-11-04\checkpoints\ppo_sumo_night_8450k.pt"
if not exist "%CKPT_DIR%" mkdir "%CKPT_DIR%"
if not exist "%CKPT_SRC%" (
  echo [!] Нет исходного 8M-чекпоинта: %CKPT_SRC%
  pause
  exit /b 1
)
set "PYTHONIOENCODING=utf-8"

echo.
echo === 5k итераций с оптимизированным train.py ===
echo Старт: %date% %time%
"C:\Users\Артем\AppData\Local\Python\pythoncore-3.14-64\python.exe" "%~dp0ai_sumo\train.py" --map block --workers 16 --minutes 0 --shaping 1 --frameskip 2 --max-ticks 500 --seed 1 --opponent frozen --opponent-update 40 --league-size 3 --update-threads 4 --epochs 2 --lr 0.00005 --ent-coef 0.01 --stop-key 0 --total-steps 9728000 --save-every 500 --resume "%CKPT_SRC%" --checkpoint-dir "%CKPT_DIR%" --log-dir "%~dp0ai_sumo\logs_5k" --export 0

echo.
echo Прогон завершён: %date% %time%
echo Чекпоинт: %CKPT_DIR%\ppo_sumo.pt
pause
