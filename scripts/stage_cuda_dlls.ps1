# stage_cuda_dlls.ps1 — 分阶段拷贝 CUDA 12/13 与 cuDNN 9 运行库到输出目录
# 创建：2026-12-06
# 约束：cuDNN 9 是 CUDA 12 构建，两套运行库必须同时提供

<#
Stages the CUDA runtime DLLs required by the ONNX Runtime CUDA provider plugin.

ONNX Runtime 1.32's CUDA execution provider is a plugin DLL
(onnxruntime_providers_cuda.dll) built against CUDA 13, so the process needs
cudart64_13 / cublas64_13 / cublasLt64_13 / nvrtc / nvJitLink (and cuDNN 9)
resolvable at load time.

Two supported sources:

  1. A CUDA 13 toolkit / redistributable directory, for example
       -Source "C:\Program Files\NVIDIA GPU Computing Toolkit\CUDA\v13.3\bin"
  2. The CUDA 13 runtime bundled with Ollama (no toolkit install required):
       -Source "$env:LOCALAPPDATA\Programs\Ollama\lib\ollama\cuda_v13"

Usage:
    pwsh scripts/stage_cuda_dlls.ps1 -Dest build
    pwsh scripts/stage_cuda_dlls.ps1 -Source <cuda13_bin> -Dest build

cuDNN 9 DLLs are copied from the CUDA 12 toolkit if present; otherwise pass
-CudnnDir explicitly.
 * @param[in] Source CUDA 13 运行时目录（cudart/cublas/cublasLt/nvrtc/nvJitLink）
 * @param[in] CudnnDir cuDNN 9 目录
 * @param[in] Cuda12Dir CUDA 12 运行时目录（cuDNN 9 的 cu12 构建需要它）
 * @param[in] Dest 目标目录（exe 同级）
#>
param(
  [string]$Source = "$env:LOCALAPPDATA\Programs\Ollama\lib\ollama\cuda_v13",
  [string]$CudnnDir = "C:\Program Files\NVIDIA GPU Computing Toolkit\CUDA\v12.6\bin",
  [string]$Cuda12Dir = "C:\deps\cuda-libs\nvidia",
  [string]$Dest = "build"
)

$ErrorActionPreference = "Stop"

if (-not (Test-Path $Dest)) { throw "destination not found: $Dest" }
if (-not (Test-Path $Source)) { throw "CUDA 13 source not found: $Source" }

$patterns = @(
  "cudart64_13.dll", "cublas64_13.dll", "cublasLt64_13.dll",
  "nvrtc64_130_0.dll", "nvrtc-builtins64_130.dll", "nvJitLink_130_0.dll"
)

$copied = @()
foreach ($name in $patterns) {
  $path = Join-Path $Source $name
  if (Test-Path $path) {
    Copy-Item $path $Dest -Force
    $copied += $name
  } else {
    Write-Warning "missing $name in $Source"
  }
}

if (Test-Path $CudnnDir) {
  Get-ChildItem $CudnnDir -Filter "cudnn*64_9.dll" | ForEach-Object {
    Copy-Item $_.FullName $Dest -Force
    $copied += $_.Name
  }
} else {
  Write-Warning "cuDNN directory not found: $CudnnDir (CUDA provider may fail to load)"
}

# cuDNN 9 shipped with the CUDA 12 toolkit is a CUDA 12 build: it needs the
# CUDA 12 cublas/cudart DLLs in addition to the CUDA 13 runtime used by the
# ONNX Runtime provider. Without them the provider crashes inside warmup.
$runtime12 = @("cublas64_12.dll", "cublasLt64_12.dll", "cudart64_12.dll")
foreach ($name in $runtime12) {
  $hit = Get-ChildItem $Cuda12Dir -Recurse -Filter $name -File -ErrorAction SilentlyContinue | Select-Object -First 1
  if ($null -ne $hit) {
    Copy-Item $hit.FullName $Dest -Force
    $copied += $name
  } else {
    Write-Warning "missing $name under $Cuda12Dir (cuDNN 9 will not load)"
  }
}

Write-Host ("staged {0} DLL(s) into {1}:" -f $copied.Count, $Dest)
$copied | ForEach-Object { Write-Host "  $_" }
