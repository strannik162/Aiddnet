@echo off
chcp 65001 >nul
cd /d "%~dp0build-release"
if exist "%~dp0ai_sumo\ai_policy_last.bin" (
  copy /Y "%~dp0ai_sumo\ai_policy_last.bin" "ai_policy.bin" >nul
  echo Модель: последняя обученная ^(checkpoints_outcome^)
) else if exist "%~dp0ai_sumo\ai_policy_fast.bin" (
  copy /Y "%~dp0ai_sumo\ai_policy_fast.bin" "ai_policy.bin" >nul
  echo Модель: fast fine-tune ^(8.45M + outcome-only, 8.75M решений^)
) else if exist "%~dp0ai_sumo\ai_policy_8m.bin" (
  copy /Y "%~dp0ai_sumo\ai_policy_8m.bin" "ai_policy.bin" >nul
  echo Модель: 8.45 млн решений ^(ppo_sumo_night_8450k.pt^)
) else (
  echo [!] ai_policy_last.bin / ai_policy_fast.bin / ai_policy_8m.bin не найдены - используется текущий ai_policy.bin
)
echo Запуск сервера с ИИ (запись боёв включена)...
DDNet-Server.exe
pause
