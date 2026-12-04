@echo off
chcp 65001 >nul
rem Сборка быстрой версии DDNet-Trainer.exe (Release).
rem Кириллица в пути ломает response-файлы MSVC, поэтому используем виртуальный диск X:.

set "REPO=%~dp0.."
for %%I in ("%REPO%") do set "REPO=%%~fI"

echo [1/3] Виртуальный диск X: -> %REPO%
subst X: >nul 2>&1
if errorlevel 1 (
    subst X: "%REPO%"
    if errorlevel 1 (
        echo [!] Не удалось создать X:. Возможно, буква занята.
        pause
        exit /b 1
    )
)

echo [2/3] Окружение Visual Studio...
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1
if errorlevel 1 (
    echo [!] Не найден vcvars64.bat. Поправьте путь в этом скрипте.
    pause
    exit /b 1
)

echo [3/3] Сборка DDNet-Trainer (Release)...
cd /d X:\
if not exist X:\build-release\CMakeCache.txt (
    cmake -S . -B build-release -G Ninja ^
        -DCMAKE_BUILD_TYPE=Release ^
        -DCLIENT=OFF -DTOOLS=OFF -DDOWNLOAD_GTEST=OFF -DANTIBOT=OFF
    if errorlevel 1 goto :fail
)
cmake --build build-release --target game-server-trainer
if errorlevel 1 goto :fail

if not exist X:\build-release\data\maps mkdir X:\build-release\data\maps
echo.
echo Готово: %REPO%\build-release\DDNet-Trainer.exe
pause
exit /b 0

:fail
echo.
echo [!] Сборка не удалась.
pause
exit /b 1
