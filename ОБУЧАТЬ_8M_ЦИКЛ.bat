@echo off
chcp 65001 >nul
mode con cols=120 lines=35 >nul
cd /d "%~dp0"

set "CKPT_DIR=%~dp0models\2026-12-01_18-10"
if not exist "%CKPT_DIR%\ppo_sumo.pt" (
  echo [!] Нет чекпоинта: %CKPT_DIR%\ppo_sumo.pt
  pause
  exit /b 1
)
set "PYTHONIOENCODING=utf-8"

rem Один раз после смены наград сбрасываем value-голову, дальше не трогаем.
set "RESET_ARG="
if exist "%~dp0RESET_VALUE_ONCE.flag" (
  set "RESET_ARG=--reset-value"
  del "%~dp0RESET_VALUE_ONCE.flag" >nul 2>&1
)

:loop
if exist "%~dp0STOP_TRAINING.flag" (
  echo Найден STOP_TRAINING.flag — обучение остановлено.
  pause
  exit /b 0
)

echo.
echo === Час обучения: %date% %time% ===
"C:\Users\Артем\AppData\Local\Python\pythoncore-3.14-64\python.exe" "%~dp0ai_sumo\train.py" --map block --workers 16 --minutes 60 --shaping 1 --frameskip 2 --max-ticks 500 --seed 1 --opponent frozen --opponent-update 40 --league-size 3 --update-threads 4 --epochs 4 --lr 0.0002 --ghost-mix 0.5 --resume auto --checkpoint-dir "%CKPT_DIR%" --log-dir "%~dp0ai_sumo\logs_8m" --rewards-file "%~dp0ai_rewards.txt" %RESET_ARG% --export 0
set "RESET_ARG="

echo.
echo Час закончен. Чекпоинт сохранён явно, перезапускаю через 10 секунд...
timeout /t 10 >nul
goto loop
