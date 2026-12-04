@echo off
chcp 65001 >nul
mode con cols=120 lines=35 >nul
cd /d "%~dp0"

set "CKPT_DIR=%~dp0models\2026-12-02_20-10"
if not exist "%CKPT_DIR%\ppo_sumo.pt" (
  echo [!] Нет чекпоинта: %CKPT_DIR%\ppo_sumo.pt
  pause
  exit /b 1
)
set "PYTHONIOENCODING=utf-8"

:loop
if exist "%~dp0STOP_TRAINING.flag" (
  echo Найден STOP_TRAINING.flag — обучение остановлено.
  pause
  exit /b 0
)

echo.
echo === Час обучения: %date% %time% ===
echo Модель: %CKPT_DIR%
"C:\Users\Артем\AppData\Local\Python\pythoncore-3.14-64\python.exe" "%~dp0ai_sumo\train.py" --map block --workers 16 --minutes 60 --shaping 1 --frameskip 2 --max-ticks 500 --seed 1 --opponent ghost --ghost-file "%~dp0ai_sumo\ghost.pt" --ghost-mix 0.25 --opponent-update 20 --league-size 8 --update-threads 4 --epochs 4 --lr 0.0002 --ent-coef 0.02 --memory 2 --resume auto --checkpoint-dir "%CKPT_DIR%" --log-dir "%~dp0ai_sumo\logs_mem" --rewards-file "%~dp0ai_rewards.txt" --export 0

echo.
echo Час закончен. Чекпоинт сохранён, перезапускаю через 10 секунд...
timeout /t 10 >nul
goto loop
