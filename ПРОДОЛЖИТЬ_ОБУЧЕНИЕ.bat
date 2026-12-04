@echo off
chcp 65001 >nul
cd /d "%~dp0build-release"
tasklist /FI "IMAGENAME eq DDNet-Trainer.exe" 2>nul | find /I "DDNet-Trainer.exe" >nul
if not errorlevel 1 (
  echo [i] Обучение уже идёт.
  timeout /t 4 >nul
  exit /b 0
)
set "CKPT_DIR=%~dp0ai_sumo\checkpoints_fix"
if not exist "%CKPT_DIR%\ppo_sumo.pt" (
  echo [!] Нет чекпоинта: %CKPT_DIR%\ppo_sumo.pt
  pause
  exit /b 1
)
set PYTHONIOENCODING=utf-8
"C:\Users\Артем\AppData\Local\Python\pythoncore-3.14-64\python.exe" "%~dp0ai_sumo\train.py" --map block --workers 12 --minutes 0 --outcome-only --time-penalty 0.001 --hook-reward 0.0015 --draw-penalty 1.0 --ent-coef 0.02 --lr 0.0001 --frameskip 2 --max-ticks 500 --seed 1 --opponent frozen --opponent-update 40 --league-size 3 --update-threads 4 --epochs 4 --resume auto --checkpoint-dir "%CKPT_DIR%" --log-dir "%~dp0ai_sumo\logs_fix" --export 0 --total-steps 0
pause
