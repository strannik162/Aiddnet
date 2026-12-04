param(
    [int]$TrainPid,
    [string]$Repo = "D:\MovedFromC\scratch\ddnet"
)

$py = Join-Path $env:LOCALAPPDATA "Python\pythoncore-3.14-64\python.exe"
$ckpt = Join-Path $Repo "ai_sumo\checkpoints_fix\ppo_sumo.pt"
$out = Join-Path $Repo "ai_sumo\ai_policy_last.bin"
$log = Join-Path $Repo "ai_sumo\logs_fix\auto_export.log"

"waiting for training pid $TrainPid at $(Get-Date -Format s)" | Out-File -FilePath $log -Encoding utf8
Wait-Process -Id $TrainPid -Timeout 14400 -ErrorAction SilentlyContinue
Start-Sleep -Seconds 5
"training process ended, exporting $(Get-Date -Format s)" | Out-File -FilePath $log -Encoding utf8 -Append
& $py (Join-Path $Repo "ai_sumo\export_policy.py") $ckpt --out $out *>> $log
"export finished at $(Get-Date -Format s)" | Out-File -FilePath $log -Encoding utf8 -Append
