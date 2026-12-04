@echo off
chcp 65001 >nul
cd /d "%~dp0build-release"

tasklist /FI "IMAGENAME eq DDNet-Trainer.exe" 2>nul | find /I "DDNet-Trainer.exe" >nul
if not errorlevel 1 (
  echo [i] Обучение уже идёт - второй раз запускать не надо.
  timeout /t 4 >nul
  exit /b 0
)

rem Отдельная папка чекпоинтов, чтобы не затереть ppo_sumo.pt (11 млн).
set "CKPT_DIR=%~dp0ai_sumo\checkpoints_draw"
if not exist "%CKPT_DIR%" mkdir "%CKPT_DIR%"
if not exist "%CKPT_DIR%\ppo_sumo.pt" (
  copy /Y "%~dp0ai_sumo\checkpoints\ppo_sumo_night_8450k.pt" "%CKPT_DIR%\ppo_sumo.pt" >nul
  echo Старт с 8.45 млн модели: %CKPT_DIR%\ppo_sumo.pt
)

echo Дообучение: штраф за ничью 1.0, lr 1e-4, ещё 500k решений...
set PYTHONIOENCODING=utf-8
"C:\Users\Артем\AppData\Local\Python\pythoncore-3.14-64\python.exe" "%~dp0ai_sumo\train.py" --map block --workers 16 --minutes 0 --shaping 1 --frameskip 2 --max-ticks 500 --seed 1 --opponent frozen --opponent-update 40 --league-size 3 --update-threads 4 --epochs 4 --lr 0.0001 --draw-penalty 1.0 --resume auto --checkpoint-dir "%CKPT_DIR%" --log-dir "%~dp0ai_sumo\logs_draw" --export 0 --total-steps 8948000
echo.
echo Обучение остановлено. Чекпоинт: %CKPT_DIR%\ppo_sumo.pt
pause
