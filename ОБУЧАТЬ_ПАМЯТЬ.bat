@echo off
chcp 65001 >nul
cd /d "%~dp0build-release"

tasklist /FI "IMAGENAME eq DDNet-Trainer.exe" 2>nul | find /I "DDNet-Trainer.exe" >nul
if not errorlevel 1 (
  echo [i] Обучение уже идёт - второй раз запускать не надо.
  timeout /t 4 >nul
  exit /b 0
)

echo Продолжаю обучение: память только краткая (512 Б), 75%% свои версии / 25%% тень...
set PYTHONIOENCODING=utf-8
"C:\Users\Артем\AppData\Local\Python\pythoncore-3.14-64\python.exe" "%~dp0ai_sumo\train.py" --map block --workers 16 --minutes 0 --shaping 1 --frameskip 2 --max-ticks 500 --seed 1 --memory 2 --opponent ghost --ghost-mix 0.25 --opponent-update 20 --league-size 4 --update-threads 8 --epochs 3
echo.
echo Обучение остановлено. Чекпоинт сохранён.
pause
