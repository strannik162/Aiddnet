@echo off
chcp 65001 >nul
rem Запуск обучения ИИ-сумо (1 мозг на 2 ти).
rem Примеры:
rem   run_train.bat --map block --workers 8 --total-steps 1000000
rem   run_train.bat --map block --workers 4 --shaping 0

set "REPO=%~dp0.."
set "EXE=%REPO%\build-release\DDNet-Trainer.exe"

if not exist "%EXE%" (
    echo [!] Не найден %EXE%
    echo     Сначала соберите Release: ai_sumo\build_release.bat
    pause
    exit /b 1
)

set "PY=py -3.14"
%PY% -c "import torch, numpy" 2>nul
if errorlevel 1 (
    echo [!] Нет torch/numpy для Python 3.14. Установите:
    echo     py -3.14 -m pip install torch numpy
    pause
    exit /b 1
)

set PYTHONIOENCODING=utf-8
%PY% "%~dp0train.py" %*

echo.
echo Обучение завершено. Чекпоинт: %~dp0checkpoints\ppo_sumo.pt
pause
