# build.ps1 — 一键编译的 PowerShell 版本：定位 vcvars、配置、构建、拷贝 CUDA 运行库并跑 ctest
# 创建：2026-12-06
# 约束：需要 CMake + Ninja 在 PATH 上

<#
One-click build wrapper for PowerShell users.

    pwsh scripts/build.ps1                          # Debug + tests + CUDA DLLs
    pwsh scripts/build.ps1 -Release                 # Release
    pwsh scripts/build.ps1 -Clean                   # wipe build dir first
    pwsh scripts/build.ps1 -NoTest -NoCuda          # build only

The real work happens in scripts/build.cmd, which keeps the MSVC environment
(vcvars64) and the build commands inside a single cmd.exe process.
#>
[CmdletBinding()]
param(
  [switch]$Release,
  [switch]$Clean,
  [switch]$NoTest,
  [switch]$NoCuda
)

$ErrorActionPreference = "Stop"

$scriptCmd = Join-Path $PSScriptRoot "build.cmd"
if (-not (Test-Path $scriptCmd)) { throw "build.cmd not found next to this script" }

$cliArgs = @()
if ($Release) { $cliArgs += "release" } else { $cliArgs += "debug" }
if ($Clean) { $cliArgs += "--clean" }
if ($NoTest) { $cliArgs += "--no-test" }
if ($NoCuda) { $cliArgs += "--no-cuda" }

$quoted = ($cliArgs | ForEach-Object { '"' + $_ + '"' }) -join " "
& $env:ComSpec /c "`"$scriptCmd`" $quoted"
exit $LASTEXITCODE
