@echo off
chcp 65001 >nul
mode con cols=120 lines=35 >nul
cd /d "%~dp0"

rem Новая папка на каждый запуск "с нуля" — по текущей дате и времени.
for /f "delims=" %%T in ('powershell -NoProfile -Command "Get-Date -Format yyyy-MM-dd_HH-mm"') do set "STAMP=%%T"
set "CKPT_DIR=%~dp0models\%STAMP%"
if not exist "%CKPT_DIR%" mkdir "%CKPT_DIR%"
set "PYTHONIOENCODING=utf-8"
set "MODE=--fresh"

:loop
if exist "%~dp0STOP_TRAINING.flag" (
  echo Найден STOP_TRAINING.flag — обучение остановлено.
  pause
  exit /b 0
)

echo.
echo === Час обучения: %date% %time% ===
echo Модель: %CKPT_DIR%
"C:\Users\Артем\AppData\Local\Python\pythoncore-3.14-64\python.exe" "%~dp0ai_sumo\train.py" --map block --workers 16 --minutes 60 --shaping 1 --frameskip 2 --max-ticks 500 --seed 1 --opponent frozen --opponent-update 40 --league-size 3 --update-threads 4 --epochs 4 --lr 0.0002 --ghost-mix 0.5 %MODE% --checkpoint-dir "%CKPT_DIR%" --log-dir "%~dp0ai_sumo\logs_scratch" --rewards-file "%~dp0ai_rewards.txt" --export 0
set "MODE=--resume auto"

echo.
echo Час закончен. Чекпоинт сохранён, перезапускаю через 10 секунд...
timeout /t 10 >nul
goto loop
