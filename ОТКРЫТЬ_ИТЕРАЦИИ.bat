@echo off
chcp 65001 >nul
cd /d "%~dp0"
set "PY=C:\Users\Артем\AppData\Local\Python\pythoncore-3.14-64\python.exe"
echo === Текущий чекпоинт: ai_sumo\checkpoints_fix\ppo_sumo.pt ===
if exist "%~dp0ai_sumo\checkpoints_fix\ppo_sumo.pt" (
  "%PY%" -c "import torch; d=torch.load(r'%~dp0ai_sumo\checkpoints_fix\ppo_sumo.pt',map_location='cpu',weights_only=False); print('iteration:', d.get('iteration'), ' decisions:', d.get('decisions'))"
) else (
  echo Чекпоинт не найден.
)
echo.
if exist "%~dp0ai_sumo\logs_fix\train_ui.out" (
  start "DDNet AI - итерации" powershell -NoExit -Command "Get-Content -Path '%~dp0ai_sumo\logs_fix\train_ui.out' -Wait -Tail 40"
) else (
  echo Лог не найден. Запустите ПРОДОЛЖИТЬ_ОБУЧЕНИЕ.bat - итерации будут в его окне.
)
pause
