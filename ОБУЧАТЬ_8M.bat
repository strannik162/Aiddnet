@echo off
chcp 65001 >nul
mode con cols=120 lines=35 >nul
cd /d "%~dp0"

set "CKPT=%~dp0models\2026-12-01_18-10\ppo_sumo.pt"
if not exist "%CKPT%" (
  echo [!] Не найден чекпоинт: %CKPT%
  pause
  exit /b 1
)

echo Продолжаю обучение последней 8M-модели (8.7M решений)...
set PYTHONIOENCODING=utf-8
"C:\Users\Артем\AppData\Local\Python\pythoncore-3.14-64\python.exe" "%~dp0ai_sumo\train.py" --map block --workers 16 --minutes 0 --shaping 1 --frameskip 2 --max-ticks 500 --seed 1 --opponent frozen --opponent-update 40 --league-size 3 --update-threads 4 --epochs 4 --lr 0.0002 --ghost-mix 0.5 --resume "%CKPT%" --checkpoint-dir "%~dp0models\2026-12-01_18-10" --log-dir "%~dp0ai_sumo\logs_8m" --export 0
echo.
echo Обучение остановлено. Чекпоинт сохранён.
pause
