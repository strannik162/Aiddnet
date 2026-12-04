@echo off
chcp 65001 >nul
mode con cols=120 lines=35 >nul
cd /d "%~dp0"

set "CKPT_DIR=%~dp0models\2026-12-03_23-11_controlled"
set "CKPT_SRC=D:\MovedFromC\scratch\ddnet_old_models_2026-11-04\checkpoints\ppo_sumo_night_8450k.pt"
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
echo === Контрольный час: %date% %time% ===
echo Продолжаю старую 8M без памяти, ghost и новых наград.
"C:\Users\Артем\AppData\Local\Python\pythoncore-3.14-64\python.exe" "%~dp0ai_sumo\train.py" --map block --workers 16 --minutes 60 --shaping 1 --frameskip 2 --max-ticks 500 --seed 1 --opponent frozen --opponent-update 40 --league-size 3 --update-threads 4 --epochs 4 --lr 0.0002 --ent-coef 0.01 --stop-key 0 %MODE% --checkpoint-dir "%CKPT_DIR%" --log-dir "%~dp0ai_sumo\logs_control" --export 0
set "MODE=--resume auto"

echo.
echo Час закончен. Чекпоинт сохранён, перезапускаю через 10 секунд...
timeout /t 10 >nul
goto loop
