@echo off
title DDNet Stage1 overnight
chcp 65001 >nul
mode con cols=120 lines=35 >nul
cd /d "%~dp0"

set "CKPT_DIR=%~dp0models\2026-12-04_21-10_stage1"
if not exist "%CKPT_DIR%\ppo_sumo.pt" (
  echo [!] Нет чекпоинта: %CKPT_DIR%\ppo_sumo.pt
  pause
  exit /b 1
)
set "OPP=D:\MovedFromC\scratch\ddnet_old_models_2026-11-04\checkpoints\ppo_sumo_night_8450k.pt;D:\MovedFromC\scratch\ddnet_old_models_2026-11-04\checkpoints\ppo_sumo_night_8450k.pt;D:\MovedFromC\scratch\ddnet_old_models_2026-11-04\checkpoints\ppo_sumo_night_8450k.pt;D:\MovedFromC\scratch\ddnet\models\2026-11-04_13-36\ppo_sumo.pt;D:\MovedFromC\scratch\ddnet\models\2026-11-04_13-10\ppo_sumo.pt;D:\MovedFromC\scratch\ddnet\models\2026-11-04_17-36\ppo_sumo.pt;D:\MovedFromC\scratch\ddnet\models\2026-11-04_12-46\ppo_sumo.pt;D:\MovedFromC\scratch\ddnet\models\2026-12-02_20-10\ppo_sumo.pt;D:\MovedFromC\scratch\ddnet\models\2026-11-04_23-05\ppo_sumo.pt;D:\MovedFromC\scratch\ddnet\models\2026-12-01_18-10\ppo_sumo.pt"
set "PYTHONIOENCODING=utf-8"

echo.
echo === Ночное продолжение Stage1 до ~06:30 ===
echo Старт: %date% %time%
"C:\Users\Артем\AppData\Local\Python\pythoncore-3.14-64\python.exe" "%~dp0ai_sumo\train.py" --map block --workers 12 --minutes 510 --shaping 1 --frameskip 2 --max-ticks 500 --seed 1 --opponent fixed --opponent-list "%OPP%" --opponent-update 40 --league-size 3 --update-threads 4 --epochs 2 --lr 0.00005 --ent-coef 0.003 --stop-key 0 --save-every 500 --resume auto --checkpoint-dir "%CKPT_DIR%" --log-dir "%~dp0ai_sumo\logs_stage1_night" --rewards-file "%~dp0ai_rewards.txt" --export 0

echo.
echo Ночной прогон завершён: %date% %time%
echo Чекпоинт: %CKPT_DIR%\ppo_sumo.pt
pause
