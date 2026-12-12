# =============================================================================
# @file  fetch_models.ps1
# @brief 下载 nawa 所需的全部本地模型（幂等，已存在则跳过）
# @date  2026-12-13
# @usage .\scripts\fetch_models.ps1                 # 自动探测系统代理
#        .\scripts\fetch_models.ps1 -Proxy ""       # 强制直连
#        .\scripts\fetch_models.ps1 -Force          # 重新下载
# @note  模型一律不入库（AGPL/体积考虑）；本脚本是唯一的模型来源
# =============================================================================

param(
    [string]$Proxy = "auto",
    [switch]$Force,
    [switch]$SkipAsr
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
$models = Join-Path $root "models"
$deps = "C:\deps"
$sherpaDir = Join-Path $deps "sherpa-onnx"

# --- 代理探测：优先命令行，其次 IE 设置 ---
if ($Proxy -eq "auto") {
    $ie = Get-ItemProperty 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Internet Settings' -ErrorAction SilentlyContinue
    if ($null -ne $ie -and $ie.ProxyEnable -eq 1 -and $ie.ProxyServer) {
        $Proxy = "http://" + $ie.ProxyServer
    } else {
        $Proxy = ""
    }
}
if ($Proxy -ne "") {
    Write-Host "[proxy] $Proxy"
}

if (-not (Test-Path $models)) { New-Item -ItemType Directory -Path $models | Out-Null }
if (-not (Test-Path $deps)) { New-Item -ItemType Directory -Path $deps | Out-Null }

function Invoke-Download {
    param([string]$Url, [string]$OutFile, [int64]$MinBytes)

    $name = Split-Path -Leaf $OutFile
    if ((-not $Force) -and (Test-Path $OutFile)) {
        $len = (Get-Item $OutFile).Length
        if ($len -ge $MinBytes) {
            Write-Host ("[skip ] {0} ({1:N0} bytes)" -f $name, $len)
            return
        }
        Remove-Item $OutFile -Force
    }
    $part = $OutFile + ".part"
    if (Test-Path $part) { Remove-Item $part -Force }

    $args = @("-s", "-S", "-L", "--fail", "--retry", "3", "--retry-delay", "2", "-o", $part, $Url)
    if ($Proxy -ne "") { $args = @("-x", $Proxy) + $args }
    Write-Host ("[fetch] {0}" -f $name)
    & curl.exe @args
    if ($LASTEXITCODE -ne 0) {
        if (Test-Path $part) { Remove-Item $part -Force }
        throw ("download failed: " + $Url)
    }
    $len = (Get-Item $part).Length
    if ($len -lt $MinBytes) {
        Remove-Item $part -Force
        throw ("file too small (" + $len + " < " + $MinBytes + "): " + $Url)
    }
    Move-Item -Force $part $OutFile
    Write-Host ("[ ok  ] {0} ({1:N0} bytes)" -f $name, (Get-Item $OutFile).Length)
}

function Invoke-GitHubAsset {
    param([string]$Repo, [string]$Pattern)

    $req = "https://api.github.com/repos/$Repo/releases?per_page=20"
    $list = $null
    if ($Proxy -ne "") {
        $list = Invoke-RestMethod -Uri $req -Proxy $Proxy -Headers @{ "User-Agent" = "nawa-fetch" }
    } else {
        $list = Invoke-RestMethod -Uri $req -Headers @{ "User-Agent" = "nawa-fetch" }
    }
    foreach ($rel in $list) {
        $asset = $rel.assets | Where-Object { $_.name -like $Pattern } | Select-Object -First 1
        if ($null -ne $asset) {
            Write-Host ("[info ] release {0} -> {1}" -f $rel.tag_name, $asset.name)
            return $asset
        }
    }
    throw ("asset not found: " + $Pattern + " in " + $Repo)
}

# --- 0. YOLO 演示模型：拉官方 .pt 并导出 end2end ONNX（AGPL-3.0，仅演示用途） ---
#   导出需要 ultralytics + onnx；没有现成环境时只下载 .pt 并提示导出命令
$yoloOnnx = Join-Path $models "yolo26n.onnx"
if ((Test-Path $yoloOnnx) -and (-not $Force)) {
    Write-Host ("[skip ] yolo26n.onnx ({0:N0} bytes)" -f (Get-Item $yoloOnnx).Length)
} else {
    $ptPath = Join-Path $models "yolo26n.pt"
    Invoke-Download `
        -Url "https://huggingface.co/Ultralytics/YOLO26/resolve/main/yolo26n.pt" `
        -OutFile $ptPath -MinBytes 1000000
    $hasUltra = $false
    & python -c "import ultralytics, onnx" 2>$null
    $hasUltra = ($LASTEXITCODE -eq 0)
    if ($hasUltra) {
        Write-Host "[export] yolo26n.pt -> yolo26n.onnx"
        & python (Join-Path $root "scripts/export_onnx.py") --model $ptPath --imgsz 640 --opset 18 --end2end --out $yoloOnnx
        if ($LASTEXITCODE -ne 0) { throw "export_onnx.py failed" }
    } else {
        Write-Host "[warn ] 未检测到 ultralytics/onnx，已跳过导出。手动执行："
        Write-Host "        python -m pip install ultralytics onnx"
        Write-Host ("        python scripts/export_onnx.py --model " + $ptPath + " --imgsz 640 --opset 18 --end2end --out " + $yoloOnnx)
    }
}

# --- 1. 人脸检测：YuNet（Apache-2.0，约 0.23MB） ---
Invoke-Download `
    -Url "https://media.githubusercontent.com/media/opencv/opencv_zoo/main/models/face_detection_yunet/face_detection_yunet_2023mar.onnx" `
    -OutFile (Join-Path $models "face_detection_yunet_2023mar.onnx") `
    -MinBytes 150000

# --- 2. 表情识别：emotion-ferplus-8（约 35MB） ---
Invoke-Download `
    -Url "https://media.githubusercontent.com/media/onnx/models/main/validated/vision/body_analysis/emotion_ferplus/model/emotion-ferplus-8.onnx" `
    -OutFile (Join-Path $models "emotion-ferplus-8.onnx") `
    -MinBytes 1000000

# --- 3. 语音端点检测：Silero VAD（MIT，约 2MB） ---
Invoke-Download `
    -Url "https://raw.githubusercontent.com/snakers4/silero-vad/master/src/silero_vad/data/silero_vad.onnx" `
    -OutFile (Join-Path $models "silero_vad.onnx") `
    -MinBytes 500000

if (-not $SkipAsr) {
    # --- 4. sherpa-onnx Windows 预编译静态库（C:\deps\sherpa-onnx，不入库） ---
    # 选 static-MD-Release：静态链入 onnxruntime，避免与本工程 onnxruntime.dll 重名冲突
    $asset = Invoke-GitHubAsset -Repo "k2-fsa/sherpa-onnx" -Pattern "*win-x64-static-MD-Release-lib.tar.bz2"
    $pkg = Join-Path $deps $asset.name
    Invoke-Download -Url $asset.browser_download_url -OutFile $pkg -MinBytes 1000000
    if (Test-Path (Join-Path $sherpaDir "include")) {
        Write-Host ("[skip ] sherpa-onnx already extracted at " + $sherpaDir)
    } else {
        Write-Host ("[unzip] " + $asset.name)
        if (-not (Test-Path $sherpaDir)) { New-Item -ItemType Directory -Path $sherpaDir | Out-Null }
        & tar.exe -xjf $pkg -C $sherpaDir
        if ($LASTEXITCODE -ne 0) { throw "tar extract failed: $pkg" }
        $inner = Get-ChildItem $sherpaDir -Directory | Select-Object -First 1
        if ($null -ne $inner) {
            Get-ChildItem $inner.FullName -Force | Move-Item -Destination $sherpaDir -Force
            Remove-Item $inner.FullName -Recurse -Force
        }
    }

    # --- 4b. 头文件：静态库包里只有 lib，c-api.h 从对应 tag 的源码仓库取 ---
    $ver = ($asset.name -replace '^sherpa-onnx-v', '') -replace '-win-.*$', ''
    $hdrPath = Join-Path $sherpaDir "include\sherpa-onnx\c-api\c-api.h"
    if (-not (Test-Path $hdrPath)) {
        New-Item -ItemType Directory -Path (Split-Path $hdrPath) -Force | Out-Null
        Invoke-Download `
            -Url ("https://raw.githubusercontent.com/k2-fsa/sherpa-onnx/v" + $ver + "/sherpa-onnx/c-api/c-api.h") `
            -OutFile $hdrPath -MinBytes 50000
    } else {
        Write-Host ("[skip ] c-api.h already present (" + $ver + ")")
    }

    # --- 4c. 同时取 Debug 版静态库：MSVC Debug 构建必须用同 CRT 变体 ---
    $assetDbg = Invoke-GitHubAsset -Repo "k2-fsa/sherpa-onnx" -Pattern "*win-x64-static-MD-Debug-lib.tar.bz2"
    $pkgDbg = Join-Path $deps $assetDbg.name
    Invoke-Download -Url $assetDbg.browser_download_url -OutFile $pkgDbg -MinBytes 1000000
    $sherpaDbgDir = Join-Path $deps "sherpa-onnx-debug"
    if (Test-Path (Join-Path $sherpaDbgDir "lib")) {
        Write-Host ("[skip ] sherpa-onnx debug libs already extracted at " + $sherpaDbgDir)
    } else {
        Write-Host ("[unzip] " + $assetDbg.name)
        if (-not (Test-Path $sherpaDbgDir)) { New-Item -ItemType Directory -Path $sherpaDbgDir | Out-Null }
        & tar.exe -xjf $pkgDbg -C $sherpaDbgDir
        if ($LASTEXITCODE -ne 0) { throw "tar extract failed: $pkgDbg" }
        $innerDbg = Get-ChildItem $sherpaDbgDir -Directory | Select-Object -First 1
        if ($null -ne $innerDbg) {
            Get-ChildItem $innerDbg.FullName -Force | Move-Item -Destination $sherpaDbgDir -Force
            Remove-Item $innerDbg.FullName -Recurse -Force
        }
    }
    # 头文件在源码仓库里，Debug 目录也放一份，便于 CMake 统一处理
    $hdrDir = Join-Path $sherpaDbgDir "include\sherpa-onnx\c-api"
    if (-not (Test-Path $hdrDir)) { New-Item -ItemType Directory -Path $hdrDir -Force | Out-Null }
    Copy-Item (Join-Path $sherpaDir "include\sherpa-onnx\c-api\c-api.h") $hdrDir -Force

    # --- 5. SenseVoice-Small 中英日韩粤（自带情绪与音频事件） ---
    #   只保留实际使用的 int8 权重与词表，fp32 版（约 894MB）解压后立即丢弃
    $asrName = "sherpa-onnx-sense-voice-zh-en-ja-ko-yue-2024-07-17"
    $asrPkg = Join-Path $deps ($asrName + ".tar.bz2")
    $asrTmp = Join-Path $deps "sensevoice_tmp"
    $asrModel = Join-Path $models "sensevoice.int8.onnx"
    if ((Test-Path $asrModel) -and (-not $Force)) {
        Write-Host ("[skip ] sensevoice.int8.onnx ({0:N0} bytes)" -f (Get-Item $asrModel).Length)
    } else {
        Invoke-Download `
            -Url ("https://github.com/k2-fsa/sherpa-onnx/releases/download/asr-models/" + $asrName + ".tar.bz2") `
            -OutFile $asrPkg -MinBytes 10000000
        if (Test-Path $asrTmp) { Remove-Item $asrTmp -Recurse -Force }
        New-Item -ItemType Directory -Path $asrTmp | Out-Null
        Write-Host "[unzip] sensevoice (int8 only)"
        & tar.exe -xjf $asrPkg -C $asrTmp
        if ($LASTEXITCODE -ne 0) { throw "tar extract failed: $asrPkg" }
        $pkgDir = Join-Path $asrTmp $asrName
        Move-Item (Join-Path $pkgDir "model.int8.onnx") $asrModel -Force
        Move-Item (Join-Path $pkgDir "tokens.txt") (Join-Path $models "sensevoice.tokens.txt") -Force
        if (-not (Test-Path (Join-Path $models "test_wavs"))) {
            New-Item -ItemType Directory -Path (Join-Path $models "test_wavs") | Out-Null
        }
        if (Test-Path (Join-Path $pkgDir "test_wavs")) {
            Move-Item (Join-Path $pkgDir "test_wavs\*.wav") (Join-Path $models "test_wavs") -Force
        }
        Remove-Item $asrTmp -Recurse -Force
    }
}

Write-Host ""
Write-Host "=== models ==="
Get-ChildItem $models -File | ForEach-Object { "{0,-40} {1,12:N0}" -f $_.Name, $_.Length }
if (Test-Path (Join-Path $models "asr")) {
    Get-ChildItem (Join-Path $models "asr") -Recurse -File |
        Sort-Object Length -Descending | Select-Object -First 6 |
        ForEach-Object { "{0,-40} {1,12:N0}" -f $_.Name, $_.Length }
}
if (Test-Path $sherpaDir) {
    Write-Host "=== sherpa-onnx ==="
    Get-ChildItem $sherpaDir -Recurse -Include *.dll, *.lib | Select-Object -First 8 |
        ForEach-Object { "{0,-40} {1,12:N0}" -f $_.Name, $_.Length }
}
Write-Host "done."
