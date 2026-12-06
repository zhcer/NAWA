# fetch_deps.ps1 — 拉取运行依赖：ONNX Runtime 与 nlohmann/json 等
# 创建：2026-12-06

<#
Fetches the C++ dependencies that are not vendored in this repository.

  * ONNX Runtime GPU (C++), from NuGet: Microsoft.ML.OnnxRuntime.Gpu.Windows
  * nlohmann/json single header, from NuGet: nlohmann.json

Usage (PowerShell):
    pwsh scripts/fetch_deps.ps1 -OrtRoot C:\deps\onnxruntime -OrtVersion 1.32.0

Notes:
  * GitHub release downloads are intentionally avoided: they are rate limited on
    some networks, while NuGet is fast and stable.
  * OpenCV is NOT required. The image input layer uses Windows Media Foundation.
#>
param(
  [string]$OrtRoot = "C:\deps\onnxruntime",
  [string]$OrtVersion = "1.32.0",
  [string]$JsonVersion = "3.11.3",
  [string]$WorkDir = "C:\deps"
)

$ErrorActionPreference = "Stop"

function Fetch-Nupkg([string]$id, [string]$version, [string]$destZip) {
  $url = "https://api.nuget.org/v3-flatcontainer/$id/$version/$id.$version.nupkg"
  Write-Host "downloading $url"
  curl.exe -sL --fail --retry 3 -o $destZip $url
  if ($LASTEXITCODE -ne 0) { throw "download failed: $url" }
}

New-Item -ItemType Directory -Force -Path $WorkDir | Out-Null

# --- ONNX Runtime -----------------------------------------------------------
$ortZip = Join-Path $WorkDir "ort.nupkg"
Fetch-Nupkg "microsoft.ml.onnxruntime.gpu.windows" $OrtVersion $ortZip

$ortExtract = Join-Path $WorkDir "ort"
if (Test-Path $ortExtract) { Remove-Item $ortExtract -Recurse -Force }
Expand-Archive -Path $ortZip -DestinationPath $ortExtract -Force

foreach ($sub in "include", "lib", "bin") {
  New-Item -ItemType Directory -Force -Path (Join-Path $OrtRoot $sub) | Out-Null
}
Copy-Item (Join-Path $ortExtract "buildTransitive\native\include\*.h") (Join-Path $OrtRoot "include") -Force
Copy-Item (Join-Path $ortExtract "runtimes\win-x64\native\*.dll") (Join-Path $OrtRoot "bin") -Force
Copy-Item (Join-Path $ortExtract "runtimes\win-x64\native\*.lib") (Join-Path $OrtRoot "lib") -Force
Write-Host "ONNX Runtime staged at $OrtRoot"

# --- nlohmann/json ----------------------------------------------------------
$jsonZip = Join-Path $WorkDir "nlohmann.nupkg"
Fetch-Nupkg "nlohmann.json" $JsonVersion $jsonZip

$jsonExtract = Join-Path $WorkDir "nlohmann"
if (Test-Path $jsonExtract) { Remove-Item $jsonExtract -Recurse -Force }
Expand-Archive -Path $jsonZip -DestinationPath $jsonExtract -Force

$header = Get-ChildItem $jsonExtract -Recurse -Filter json.hpp | Select-Object -First 1
$jsonDest = Join-Path $PSScriptRoot "..\third_party\nlohmann"
New-Item -ItemType Directory -Force -Path $jsonDest | Out-Null
Copy-Item $header.FullName (Join-Path $jsonDest "json.hpp") -Force
Write-Host "nlohmann/json staged at $jsonDest"

Write-Host "done. configure with: cmake --preset default"
