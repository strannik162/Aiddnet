param(
    [string]$Repo = "D:\MovedFromC\scratch\ddnet",
    [int]$Workers = 12,
    [long]$TotalSteps = 9048032
)

$ErrorActionPreference = "Stop"
Add-Type -AssemblyName System.Windows.Forms
Add-Type -AssemblyName System.Drawing

$script:Repo = $Repo
$python = "C:\Users\Артем\AppData\Local\Python\pythoncore-3.14-64\python.exe"
$trainPy = Join-Path $Repo "ai_sumo\train.py"
$script:ckptDir = Join-Path $Repo "ai_sumo\checkpoints_fix"
$logDir = Join-Path $Repo "ai_sumo\logs_fix"
$script:outLog = Join-Path $logDir "train_ui.out"
$errLog = Join-Path $logDir "train_ui.err"
$seedCkpt = Join-Path $Repo "ai_sumo\checkpoints_fast\ppo_sumo.pt"
New-Item -ItemType Directory -Force -Path $script:ckptDir, $logDir | Out-Null

if (-not (Test-Path (Join-Path $script:ckptDir "ppo_sumo.pt"))) {
    Copy-Item $seedCkpt (Join-Path $script:ckptDir "ppo_sumo.pt") -Force
}

if (Get-Process DDNet-Trainer -ErrorAction SilentlyContinue) {
    [System.Windows.Forms.MessageBox]::Show("Обучение уже идёт. Второй раз запускать не надо.", "DDNet AI") | Out-Null
    exit 0
}

$argString = @(
    '"' + $trainPy + '"',
    '--map block',
    '--workers ' + $Workers,
    '--minutes 0',
    '--outcome-only',
    '--time-penalty 0.001',
    '--hook-reward 0.0015',
    '--draw-penalty 1.0',
    '--ent-coef 0.02',
    '--lr 0.0001',
    '--frameskip 2',
    '--max-ticks 500',
    '--seed 1',
    '--opponent frozen',
    '--opponent-update 40',
    '--league-size 3',
    '--update-threads 4',
    '--epochs 4',
    '--resume auto',
    '--checkpoint-dir "' + $script:ckptDir + '"',
    '--log-dir "' + $logDir + '"',
    '--export 0',
    '--total-steps ' + $TotalSteps
) -join ' '

$env:PYTHONIOENCODING = "utf-8"
$script:proc = Start-Process -FilePath $python -ArgumentList $argString -WorkingDirectory $Repo `
    -RedirectStandardOutput $script:outLog -RedirectStandardError $errLog -PassThru -WindowStyle Hidden

$iconPath = Join-Path $Repo "build\DDNet.exe"
try { $icon = [System.Drawing.Icon]::ExtractAssociatedIcon($iconPath) } catch { $icon = [System.Drawing.SystemIcons]::Application }

$form = New-Object System.Windows.Forms.Form
$form.ShowInTaskbar = $false
$form.WindowState = "Minimized"
$form.Visible = $false
$form.Text = "DDNet AI"

$script:ni = New-Object System.Windows.Forms.NotifyIcon
$script:ni.Icon = $icon
$script:ni.Text = "DDNet AI: запуск..."
$script:ni.Visible = $true

$script:menu = New-Object System.Windows.Forms.ContextMenuStrip

$miStatus = New-Object System.Windows.Forms.ToolStripMenuItem("Статус")
$miStatus.Add_Click({
    $line = Get-Content $script:outLog -Tail 1 -ErrorAction SilentlyContinue
    [System.Windows.Forms.MessageBox]::Show(($script:ni.Text + "`r`n`r`n" + $line), "DDNet AI") | Out-Null
})
[void]$script:menu.Items.Add($miStatus)

$miLog = New-Object System.Windows.Forms.ToolStripMenuItem("Открыть лог обучения")
$miLog.Add_Click({ Start-Process notepad.exe $script:outLog })
[void]$script:menu.Items.Add($miLog)

$miCkpt = New-Object System.Windows.Forms.ToolStripMenuItem("Открыть папку чекпоинтов")
$miCkpt.Add_Click({ Start-Process explorer.exe $script:ckptDir })
[void]$script:menu.Items.Add($miCkpt)

$miGame = New-Object System.Windows.Forms.ToolStripMenuItem("Показать DDNet")
$miGame.Add_Click({
    $p = Get-Process DDNet -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($p) {
        try { (New-Object -ComObject WScript.Shell).AppActivate($p.Id) } catch { }
    } else {
        Start-Process (Join-Path $script:Repo "build\DDNet.exe")
    }
})
[void]$script:menu.Items.Add($miGame)

[void]$script:menu.Items.Add((New-Object System.Windows.Forms.ToolStripSeparator))

$miStop = New-Object System.Windows.Forms.ToolStripMenuItem("Остановить обучение")
$miStop.Add_Click({
    if (-not $script:proc.HasExited) {
        & taskkill.exe /PID $script:proc.Id /T /F | Out-Null
    }
    $script:ni.Text = "DDNet AI: остановлено"
})
[void]$script:menu.Items.Add($miStop)

$miExit = New-Object System.Windows.Forms.ToolStripMenuItem("Выход (и стоп)")
$miExit.Add_Click({
    if ($script:timer) { $script:timer.Stop() }
    if (-not $script:proc.HasExited) { & taskkill.exe /PID $script:proc.Id /T /F | Out-Null }
    $script:ni.Visible = $false
    $script:ni.Dispose()
    $form.Close()
})
[void]$script:menu.Items.Add($miExit)

$script:ni.ContextMenuStrip = $script:menu
$script:ni.Add_DoubleClick({ Start-Process notepad.exe $script:outLog })

$script:timer = New-Object System.Windows.Forms.Timer
$script:timer.Interval = 2000
$script:timer.Add_Tick({
    if ($script:proc.HasExited) {
        $script:ni.Text = "DDNet AI: завершено"
        $script:timer.Stop()
        $script:ni.ShowBalloonTip(5000, "DDNet AI", "Обучение завершено или остановлено. Откройте лог.", [System.Windows.Forms.ToolTipIcon]::Info)
        return
    }
    $line = Get-Content $script:outLog -Tail 1 -ErrorAction SilentlyContinue
    if ($line -match 'итер\s+(\d+)\s+\|\s+решений\s+(\d+)') {
        $script:ni.Text = ("DDNet AI: итер {0}, решений {1}" -f $matches[1], $matches[2])
    } else {
        $script:ni.Text = "DDNet AI: обучение идёт"
    }
})
$script:timer.Start()

$script:ni.ShowBalloonTip(5000, "DDNet AI", "Обучение запущено. Иконка в трее (^). Двойной клик - лог.", [System.Windows.Forms.ToolTipIcon]::Info)

try {
    [System.Windows.Forms.Application]::Run($form)
} finally {
    if ($script:timer) { $script:timer.Stop() }
    $script:ni.Visible = $false
    $script:ni.Dispose()
}
