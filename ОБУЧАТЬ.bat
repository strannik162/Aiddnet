@echo off
chcp 65001 >nul
mode con cols=120 lines=35 >nul
"C:\Users\Артем\AppData\Local\Python\pythoncore-3.14-64\python.exe" "%~dp0ai_sumo\console_font.py" >nul 2>&1
setlocal EnableDelayedExpansion
cd /d "%~dp0build-release"

tasklist /FI "IMAGENAME eq DDNet-Trainer.exe" 2>nul | find /I "DDNet-Trainer.exe" >nul
if not errorlevel 1 (
  echo [i] Обучение уже идёт - второй раз запускать не надо.
  timeout /t 4 >nul
  exit /b 0
)

set "MODELS=%~dp0models"
set "COUNT=0"
echo.
echo === Выбери модель для продолжения ===
echo   (папки названы датой и временем окончания обучения)
echo   1. Новая модель с нуля
for /f "delims=" %%D in ('dir /b /ad /o-n "%MODELS%" 2^>nul') do (
  set /a COUNT+=1
  set /a N=COUNT+1
  set "MODEL!N!=%%D"
  echo   !N!. %%D
)
if %COUNT%==0 echo   (моделей пока нет)
echo.
if not "%~1"=="" (
  set "CHOICE=%~1"
) else (
  set /p "CHOICE=Номер: "
)

if "%CHOICE%"=="1" goto newmodel
set "SEL=!MODEL%CHOICE%!"
if not defined SEL (
  echo Нет такого номера.
  pause
  exit /b 1
)
set "CKPT_DIR=%MODELS%\!SEL!"
set "RESUME_ARG=--resume auto"
echo Выбрана модель: !SEL!
goto run

:newmodel
for /f "delims=" %%T in ('powershell -NoProfile -Command "Get-Date -Format yyyy-MM-dd_HH-mm"') do set "NEWNAME=%%T"
set "CKPT_DIR=%MODELS%\!NEWNAME!"
mkdir "!CKPT_DIR!" 2>nul
set "RESUME_ARG=--fresh"
echo Новая модель: !NEWNAME!
goto run

:run
if not exist "!CKPT_DIR!" mkdir "!CKPT_DIR!"
echo.
echo Чекпоинт: !CKPT_DIR!\ppo_sumo.pt
echo.
set PYTHONIOENCODING=utf-8
"C:\Users\Артем\AppData\Local\Python\pythoncore-3.14-64\python.exe" "%~dp0ai_sumo\train.py" --map block --workers 10 --minutes 0 --shaping 1 --frameskip 2 --max-ticks 500 --seed 1 --opponent frozen --opponent-update 20 --league-size 4 --update-threads 4 --epochs 2 --checkpoint-dir "!CKPT_DIR!" --log-dir "%~dp0ai_sumo\logs" --rewards-file "%~dp0ai_rewards.txt" %RESUME_ARG%
echo.
echo Обучение остановлено. Чекпоинт сохранён.
pause
