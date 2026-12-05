@echo off
title DDNet 65k vs 8M/90k/98k + ghost
chcp 65001 >nul
mode con cols=120 lines=40 >nul
cd /d "%~dp0"

set "CKPT_DIR=%~dp0models\2026-12-05_65k_3models_ghost"
set "BASE=%~dp0models\stage1_65500.pt"
set "OPP=D:\MovedFromC\scratch\ddnet_old_models_2026-11-04\checkpoints\ppo_sumo_night_8450k.pt;D:\MovedFromC\scratch\ddnet\models\stage1_89000.pt;D:\MovedFromC\scratch\ddnet\models\2026-12-04_21-10_stage1\ppo_sumo.pt"
set "PYTHONIOENCODING=utf-8"

echo.
echo === 65k: 8M / 90k / 98k + тень каждую 4-ю итерацию ===
echo Старт: %date% %time%
"C:\Users\Артем\AppData\Local\Python\pythoncore-3.14-64\python.exe" "%~dp0ai_sumo\train.py" --map block --workers 12 --minutes 0 --shaping 1 --frameskip 2 --max-ticks 500 --seed 1 --opponent fixed --opponent-list "%OPP%" --opponent-update 40 --ghost-every 4 --ghost-file "%~dp0ai_sumo\ghost.pt" --update-threads 4 --epochs 2 --lr 0.00005 --ent-coef 0.003 --stop-key 0 --save-every 500 --parallel-opp 0 --inf-threads 1 --total-steps 25600000 --resume "%BASE%" --checkpoint-dir "%CKPT_DIR%" --log-dir "%~dp0ai_sumo\logs_65k_3models" --rewards-file "%~dp0ai_rewards.txt" --export 0

echo.
echo Прогон завершён: %date% %time%
pause
