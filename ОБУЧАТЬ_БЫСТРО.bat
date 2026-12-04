@echo off
chcp 65001 >nul
cd /d "%~dp0build-release"

tasklist /FI "IMAGENAME eq DDNet-Trainer.exe" 2>nul | find /I "DDNet-Trainer.exe" >nul
if not errorlevel 1 (
  echo [i] Обучение уже идёт - второй раз запускать не надо.
  timeout /t 4 >nul
  exit /b 0
)

rem Быстрое дообучение: старт с 8.45M, только исходы + маленький штраф за время.
rem Отдельная папка, чтобы не затронуть ppo_sumo.pt (11M) и ai_policy.bin.
set "CKPT_DIR=%~dp0ai_sumo\checkpoints_fast"
if not exist "%CKPT_DIR%" mkdir "%CKPT_DIR%"
set "RESET="
if not exist "%CKPT_DIR%\ppo_sumo.pt" (
  copy /Y "%~dp0ai_sumo\checkpoints\ppo_sumo_night_8450k.pt" "%CKPT_DIR%\ppo_sumo.pt" >nul
  set "RESET=--reset-value"
  echo Старт с 8.45M: %CKPT_DIR%\ppo_sumo.pt
) else (
  echo Продолжаю с %CKPT_DIR%\ppo_sumo.pt
)

echo Дообучение: только исходы, штраф за время 0.001/тик, lr 1e-4...
set PYTHONIOENCODING=utf-8
"C:\Users\Артем\AppData\Local\Python\pythoncore-3.14-64\python.exe" "%~dp0ai_sumo\train.py" --map block --workers 12 --minutes 0 --outcome-only --time-penalty 0.001 --draw-penalty 1.0 %RESET% --lr 0.0001 --frameskip 2 --max-ticks 500 --seed 1 --opponent frozen --opponent-update 40 --league-size 3 --update-threads 4 --epochs 4 --resume auto --checkpoint-dir "%CKPT_DIR%" --log-dir "%~dp0ai_sumo\logs_fast" --export 0 --total-steps 8748000
echo.
echo Обучение остановлено. Чекпоинт: %CKPT_DIR%\ppo_sumo.pt
pause
