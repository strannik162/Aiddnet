@echo off
chcp 65001 >nul
:: DDNet YOLO AI Overlay
setlocal

set PYTHON=C:\Users\Артем\AppData\Local\Python\bin\python.exe
set SCRIPT=%~dp0ddnet_yolo_overlay.py

:: Проверка модели
set MODEL=%~dp0best.pt
if not exist "%MODEL%" set MODEL=%USERPROFILE%\OneDrive\Desktop\best.pt
if not exist "%MODEL%" set MODEL=%USERPROFILE%\Desktop\best.pt

if not exist "%MODEL%" (
    echo [ОШИБКА] Файл best.pt не найден!
    echo Помести best.pt на рабочий стол или в папку yolo_ai\
    pause
    exit /b 1
)

echo =======================================================
echo   DDNet YOLO AI Overlay (YOLO model: %MODEL%)
echo =======================================================
echo.
echo   [1] Режим 1: DETECT (зеленые квадраты над всеми tee)
echo   [2] Режим 2: AIMBOT (квадраты + автонаведение на ближайшего tee)
echo.
set /p CHOICE="Выберите режим (1 или 2, по умолчанию 1): "

if "%CHOICE%"=="2" (
    set MODE=aimbot
) else (
    set MODE=detect
)

echo.
echo [AI] Запуск в режиме: %MODE%
echo [AI] Горячие клавиши в игре:
echo      F1  - переключить DETECT / AIMBOT
echo      F2  - скрыть / показать оверлей
echo      ESC - закрыть AI
echo.

"%PYTHON%" "%SCRIPT%" --model "%MODEL%" --mode %MODE%

pause
