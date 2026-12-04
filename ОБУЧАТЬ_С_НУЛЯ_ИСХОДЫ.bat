@echo off
chcp 65001 >nul
cd /d "%~dp0build-release"

tasklist /FI "IMAGENAME eq DDNet-Trainer.exe" 2>nul | find /I "DDNet-Trainer.exe" >nul
if not errorlevel 1 (
  echo [i] Обучение уже идёт - второй раз запускать не надо.
  timeout /t 4 >nul
  exit /b 0
)

set "CKPT_DIR=%~dp0ai_sumo\checkpoints_outcome"
if not exist "%CKPT_DIR%" mkdir "%CKPT_DIR%"

if exist "%CKPT_DIR%\ppo_sumo.pt" (
  echo Найден чекпоинт — продолжаю обучение.
) else (
  echo Чекпоинта нет — старт с полного нуля.
)
echo Режим: только исходы (победа/поражение/таймаут/ничья).
echo Плюс маленький штраф за тик 0.001, чтобы бот не пересиживал.
echo Чекпоинт: %CKPT_DIR%\ppo_sumo.pt
echo Чтобы начать именно с нуля заново — удалите папку ai_sumo\checkpoints_outcome.
set PYTHONIOENCODING=utf-8
"C:\Users\Артем\AppData\Local\Python\pythoncore-3.14-64\python.exe" "%~dp0ai_sumo\train.py" --map block --workers 12 --minutes 0 --outcome-only --time-penalty 0.001 --draw-penalty 1.0 --frameskip 2 --max-ticks 500 --seed 1 --opponent frozen --opponent-update 40 --league-size 3 --update-threads 4 --epochs 4 --lr 0.0002 --resume auto --checkpoint-dir "%CKPT_DIR%" --log-dir "%~dp0ai_sumo\logs_outcome" --export 0 --total-steps 8000000
echo.
echo Обучение остановлено. Чекпоинт: %CKPT_DIR%\ppo_sumo.pt
pause
