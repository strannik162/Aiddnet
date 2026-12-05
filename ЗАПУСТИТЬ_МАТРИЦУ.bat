@echo off
title DDNet Matrix 4 configs
chcp 65001 >nul
mode con cols=120 lines=40 >nul
cd /d "%~dp0"

set "BASE=D:\MovedFromC\scratch\ddnet_old_models_2026-11-04\checkpoints\ppo_sumo_night_8450k.pt"
set "GHOST=%~dp0ai_sumo\ghost.pt"
set "OPP6=D:\MovedFromC\scratch\ddnet_old_models_2026-11-04\checkpoints\ppo_sumo_night_8450k.pt;D:\MovedFromC\scratch\ddnet\models\2026-11-04_13-36\ppo_sumo.pt;D:\MovedFromC\scratch\ddnet_old_models_2026-11-04\checkpoints\ppo_sumo_night_8450k.pt;D:\MovedFromC\scratch\ddnet\models\2026-12-02_20-10\ppo_sumo.pt;D:\MovedFromC\scratch\ddnet\models\2026-11-04_13-10\ppo_sumo.pt;D:\MovedFromC\scratch\ddnet\models\2026-11-04_17-36\ppo_sumo.pt"
set "OPP10=D:\MovedFromC\scratch\ddnet_old_models_2026-11-04\checkpoints\ppo_sumo_night_8450k.pt;D:\MovedFromC\scratch\ddnet\models\2026-11-04_13-36\ppo_sumo.pt;D:\MovedFromC\scratch\ddnet_old_models_2026-11-04\checkpoints\ppo_sumo_night_8450k.pt;D:\MovedFromC\scratch\ddnet\models\2026-12-02_20-10\ppo_sumo.pt;D:\MovedFromC\scratch\ddnet\models\2026-11-04_13-10\ppo_sumo.pt;D:\MovedFromC\scratch\ddnet\models\2026-11-04_17-36\ppo_sumo.pt;D:\MovedFromC\scratch\ddnet\models\2026-11-04_12-46\ppo_sumo.pt;D:\MovedFromC\scratch\ddnet\models\2026-12-01_18-10\ppo_sumo.pt;D:\MovedFromC\scratch\ddnet\models\2026-12-03_23-11_controlled\ppo_sumo.pt;D:\MovedFromC\scratch\ddnet\models\2026-10-31_10-17\ppo_sumo.pt"
set "PYTHONIOENCODING=utf-8"

echo.
echo === Matrix A: aggressive + ghost 30%%, league 6 ===
"C:\Users\Артем\AppData\Local\Python\pythoncore-3.14-64\python.exe" "%~dp0ai_sumo\train.py" --map block --workers 12 --minutes 0 --shaping 1 --frameskip 2 --max-ticks 500 --seed 11 --opponent ghost --ghost-file "%GHOST%" --ghost-mix 0.30 --league-size 6 --opponent-update 20 --update-threads 4 --epochs 2 --lr 0.00005 --ent-coef 0.004 --stop-key 0 --save-every 100 --parallel-opp 0 --inf-threads 1 --total-steps 10448000 --reset-value --resume "%BASE%" --checkpoint-dir "%~dp0models\matrix_a" --log-dir "%~dp0ai_sumo\logs_matrix_a" --rewards-file "%~dp0ai_sumo\rewards_matrix_a.txt" --export 0
if errorlevel 1 goto fail

echo.
echo === Matrix B: defensive + ghost 15%%, league 9 ===
"C:\Users\Артем\AppData\Local\Python\pythoncore-3.14-64\python.exe" "%~dp0ai_sumo\train.py" --map block --workers 12 --minutes 0 --shaping 1 --frameskip 2 --max-ticks 500 --seed 22 --opponent ghost --ghost-file "%GHOST%" --ghost-mix 0.15 --league-size 9 --opponent-update 30 --update-threads 4 --epochs 2 --lr 0.00005 --ent-coef 0.003 --stop-key 0 --save-every 100 --parallel-opp 0 --inf-threads 1 --total-steps 10448000 --reset-value --resume "%BASE%" --checkpoint-dir "%~dp0models\matrix_b" --log-dir "%~dp0ai_sumo\logs_matrix_b" --rewards-file "%~dp0ai_sumo\rewards_matrix_b.txt" --export 0
if errorlevel 1 goto fail

echo.
echo === Matrix C: fixed top-6 ===
"C:\Users\Артем\AppData\Local\Python\pythoncore-3.14-64\python.exe" "%~dp0ai_sumo\train.py" --map block --workers 12 --minutes 0 --shaping 1 --frameskip 2 --max-ticks 500 --seed 33 --opponent fixed --opponent-list "%OPP6%" --update-threads 4 --epochs 2 --lr 0.00005 --ent-coef 0.003 --stop-key 0 --save-every 100 --parallel-opp 0 --inf-threads 1 --total-steps 10448000 --reset-value --resume "%BASE%" --checkpoint-dir "%~dp0models\matrix_c" --log-dir "%~dp0ai_sumo\logs_matrix_c" --rewards-file "%~dp0ai_sumo\rewards_matrix_c.txt" --export 0
if errorlevel 1 goto fail

echo.
echo === Matrix D: fixed top-10, low shaping ===
"C:\Users\Артем\AppData\Local\Python\pythoncore-3.14-64\python.exe" "%~dp0ai_sumo\train.py" --map block --workers 12 --minutes 0 --shaping 1 --frameskip 2 --max-ticks 500 --seed 44 --opponent fixed --opponent-list "%OPP10%" --update-threads 4 --epochs 2 --lr 0.00005 --ent-coef 0.005 --stop-key 0 --save-every 100 --parallel-opp 0 --inf-threads 1 --total-steps 10448000 --reset-value --resume "%BASE%" --checkpoint-dir "%~dp0models\matrix_d" --log-dir "%~dp0ai_sumo\logs_matrix_d" --rewards-file "%~dp0ai_sumo\rewards_matrix_d.txt" --export 0
if errorlevel 1 goto fail

echo.
echo Все 4 конфига завершены: %date% %time%
pause
exit /b 0

:fail
echo.
echo [!] Один из конфигов упал. Смотри лог.
pause
exit /b 1
