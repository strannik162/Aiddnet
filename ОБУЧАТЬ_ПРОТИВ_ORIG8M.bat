@echo off
title DDNet AI Sumo — Дообучение против orig8m
chcp 65001 >nul
mode con cols=120 lines=35 >nul
cd /d "%~dp0"

set "CKPT_DIR=%~dp0models\finetune_vs_orig8m"
set "ORIG8M=%~dp0models\orig8m\ppo_sumo.pt"
if not exist "%ORIG8M%" (
  echo [!] Не найден чекпоинт orig8m: %ORIG8M%
  pause
  exit /b 1
)
if not exist "%CKPT_DIR%" mkdir "%CKPT_DIR%"

rem Список соперников: orig8m повторяется 3 раза, чтобы ~50%% итераций шли прямо против неё,
rem плюс другие модели из репозитория + self на последнем слоте цикла.
set "OPP=%ORIG8M%;%ORIG8M%;%ORIG8M%;%~dp0models\2026-12-03_23-11_controlled\ppo_sumo.pt;%~dp0models\2026-12-02_20-10\ppo_sumo.pt;%~dp0models\2026-12-01_18-10\ppo_sumo.pt"

set "PYTHONIOENCODING=utf-8"

if exist "%CKPT_DIR%\ppo_sumo.pt" (
  echo Продолжаю дообучение из %CKPT_DIR%\ppo_sumo.pt
  set "RESUME_ARGS=--resume auto"
) else (
  echo Старт с orig8m ^(сброс value-головы под новые награды^)...
  set "RESUME_ARGS=--resume ""%ORIG8M%"" --reset-value"
)

:loop
if exist "%~dp0STOP_TRAINING.flag" (
  echo Найден STOP_TRAINING.flag — обучение остановлено.
  pause
  exit /b 0
)

echo.
echo === Час дообучения против orig8m: %date% %time% ===
"C:\Users\Артем\AppData\Local\Python\pythoncore-3.14-64\python.exe" "%~dp0ai_sumo\train.py" ^
  --map block ^
  --workers 12 ^
  --update-threads 8 ^
  --epochs 2 ^
  --minibatch 2048 ^
  --minutes 60 ^
  --frameskip 2 ^
  --max-ticks 500 ^
  --seed 1 ^
  --opponent diverse ^
  --opponent-list "%OPP%" ^
  --ghost-file "%~dp0ai_sumo\ghost.pt" ^
  --history-pool 60 ^
  --opponent-update 40 ^
  --opp-noise 0.07 ^
  --opp-temp-min 0.85 ^
  --opp-temp-max 1.35 ^
  --lr 0.00003 ^
  --ent-coef 0.004 ^
  --rewards-file "%~dp0ai_rewards.txt" ^
  --stop-key 0 ^
  --export 0 ^
  --checkpoint-dir "%CKPT_DIR%" ^
  --log-dir "%~dp0ai_sumo\logs_vs_orig8m" ^
  %RESUME_ARGS%

set "RESUME_ARGS=--resume auto"
echo.
echo Час закончен. Чекпоинт сохранён, перезапускаю через 10 секунд...
timeout /t 10 >nul
goto loop
