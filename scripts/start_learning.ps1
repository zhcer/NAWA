# 本地自主学习 PowerShell 7 启动入口（仅用户主动开启学习时运行）。
[CmdletBinding()]
param(
    [string]$Python = "$env:LOCALAPPDATA\NAWA\dev-agent\wake-env\Scripts\python.exe",
    [string]$NawaExe = "$env:LOCALAPPDATA\NAWA\build\nawa.exe",
    [string]$Config,
    [ValidateRange(0, 2147483647)][int]$Seconds = 0
)
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$repoRoot = [IO.Path]::GetFullPath((Split-Path -Parent $PSScriptRoot))
$learningRoot = [IO.Path]::GetFullPath((Join-Path $repoRoot 'data/learning'))
$modelsRoot = [IO.Path]::GetFullPath((Join-Path $repoRoot 'models/kws/wakenet'))
Write-Host "[start_learning] 本地保存提示：本次自主学习数据仅保存在本地目录：$learningRoot"

function Resolve-Executable([string]$PathOrName, [string]$Label) {
    if ([string]::IsNullOrWhiteSpace($PathOrName)) { throw "未提供 $Label 路径。" }
    if (Test-Path -LiteralPath $PathOrName -PathType Leaf) { return [IO.Path]::GetFullPath($PathOrName) }
    $command = Get-Command -Name $PathOrName -CommandType Application -ErrorAction SilentlyContinue |
        Select-Object -First 1
    if ($null -ne $command) { return $command.Source }
    throw "找不到 ${Label}：$PathOrName"
}

$python = Resolve-Executable $Python 'Python 可执行文件'
$nawaExe = Resolve-Executable $NawaExe 'NAWA 可执行文件'
$oldRoot = [Environment]::GetEnvironmentVariable('NAWA_LEARNING_ROOT', 'Process')
$worker = $null
$nawa = $null
$exitCode = 0

Push-Location -LiteralPath $repoRoot
try {
    $env:NAWA_LEARNING_ROOT = $learningRoot
    $workerArgs = 'scripts/learning.py --root "{0}" --models "{1}" watch' -f $learningRoot, $modelsRoot
    $worker = Start-Process -FilePath $python -ArgumentList $workerArgs `
        -WorkingDirectory $repoRoot -WindowStyle Hidden -PassThru
    Start-Sleep -Milliseconds 300
    if ($worker.HasExited) {
        throw "学习 worker 启动后已退出（退出码: $($worker.ExitCode)），取消启动 NAWA。"
    }

    $nawaParams = @{ FilePath = $nawaExe; WorkingDirectory = $repoRoot; PassThru = $true }
    if (-not [string]::IsNullOrWhiteSpace($Config)) {
        $nawaParams.ArgumentList = "--config `"$Config`""
    }
    $nawa = Start-Process @nawaParams

    if ($Seconds -gt 0) {
        $timeoutMs = [int][Math]::Min([int64]$Seconds * 1000, [int]::MaxValue)
        if ($nawa.WaitForExit($timeoutMs)) { $exitCode = $nawa.ExitCode }
        else { $nawa.Kill($true); $nawa.WaitForExit() }
    }
    else {
        $nawa.WaitForExit()
        $exitCode = $nawa.ExitCode
    }
}
finally {
    foreach ($process in @($nawa, $worker)) {
        if ($null -ne $process -and -not $process.HasExited) {
            $process.Kill($true)
            $process.WaitForExit()
        }
    }
    [Environment]::SetEnvironmentVariable('NAWA_LEARNING_ROOT', $oldRoot, 'Process')
    Pop-Location
}
exit $exitCode
