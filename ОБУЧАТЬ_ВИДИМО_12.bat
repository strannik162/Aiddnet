@echo off
title DDNet Stage1 12w VISIBLE
chcp 65001 >nul
mode con cols=120 lines=40 >nul
cd /d "%~dp0"

set "CKPT_DIR=%~dp0models\2026-12-04_21-10_stage1"
set "OPP=D:\MovedFromC\scratch\ddnet_old_models_2026-11-04\checkpoints\ppo_sumo_night_8450k.pt;D:\MovedFromC\scratch\ddnet_old_models_2026-11-04\checkpoints\ppo_sumo_night_8450k.pt;D:\MovedFromC\scratch\ddnet_old_models_2026-11-04\checkpoints\ppo_sumo_night_8450k.pt;D:\MovedFromC\scratch\ddnet\models\2026-11-04_13-36\ppo_sumo.pt;D:\MovedFromC\scratch\ddnet\models\2026-11-04_13-10\ppo_sumo.pt;D:\MovedFromC\scratch\ddnet\models\2026-11-04_17-36\ppo_sumo.pt;D:\MovedFromC\scratch\ddnet\models\2026-11-04_12-46\ppo_sumo.pt;D:\MovedFromC\scratch\ddnet\models\2026-12-02_20-10\ppo_sumo.pt;D:\MovedFromC\scratch\ddnet\models\2026-11-04_23-05\ppo_sumo.pt;D:\MovedFromC\scratch\ddnet\models\2026-12-01_18-10\ppo_sumo.pt"
set "PYTHONIOENCODING=utf-8"

echo.
echo === Stage1: 12 воркеров, parallel-opp 0, inf-threads 1 ===
echo Старт: %date% %time%
"C:\Users\Артем\AppData\Local\Python\pythoncore-3.14-64\python.exe" "%~dp0ai_sumo\train.py" --map block --workers 12 --minutes 440 --shaping 1 --frameskip 2 --max-ticks 500 --seed 1 --opponent fixed --opponent-list "%OPP%" --opponent-update 40 --league-size 3 --update-threads 4 --epochs 2 --lr 0.00005 --ent-coef 0.003 --stop-key 0 --save-every 500 --parallel-opp 0 --inf-threads 1 --resume auto --checkpoint-dir "%CKPT_DIR%" --log-dir "%~dp0ai_sumo\logs_stage1_visible12" --rewards-file "%~dp0ai_rewards.txt" --export 0

echo.
echo Прогон завершён: %date% %time%
pause
