# =============================================================================
# @file  fetch_models.ps1
# @brief 一键还原 models\ 目录（幂等；文件名与仓库默认布局完全一致）
# @date  2026-12-13
# @usage .\scripts\fetch_models.ps1                  # 自动探测系统代理
#        .\scripts\fetch_models.ps1 -Proxy ""        # 强制直连
#        .\scripts\fetch_models.ps1 -Force           # 重新下载/导出
#        .\scripts\fetch_models.ps1 -Check           # 只检查，不下载
#        .\scripts\fetch_models.ps1 -SkipAsr -SkipYolo -SkipTts
# @note  小模型与切片随仓库提供（开箱即用），本脚本负责「拼装切片 + 补齐缺失的下载项」。
#        超 100MB 的权重按 80MB 切成 *.part1..N 入库，克隆后本地拼装并校验 SHA256（无需联网）。
#        目标布局：
#          models\coco80.names                      (随 git 提供，脚本不下载)
#          models\yolo26n.onnx                      (官方 .pt 导出)
#          models\face_detection_yunet_2023mar.onnx
#          models\emotion-ferplus-8.onnx
#          models\silero_vad.onnx
#          models\sensevoice.int8.onnx
#          models\sensevoice.tokens.txt
#          models\test_wavs\{zh,en,ja,ko,yue}.wav
#          models\tts\kokoro-int8-multi-lang-v1_1\      (TTS 主选，103 说话人)
#          models\tts\vits-piper-zh_CN-xiao_ya-medium-int8\  (TTS 最轻)
#          models\tts\sherpa-onnx-zipvoice-distill-int8-zh-en-emilia\  (音色克隆)
# =============================================================================

param(
    [string]$Proxy = "auto",
    [switch]$Force,
    [switch]$SkipAsr,
    [switch]$SkipSherpa,
    [switch]$SkipYolo,
    [switch]$SkipTts,
    [switch]$Check,
    [switch]$KeepParts,
    [string]$ModelsDir = ""
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
$deps = "C:\deps"
if ([string]::IsNullOrEmpty($ModelsDir)) {
    $models = Join-Path $root "models"
} else {
    $models = $ModelsDir
}
$sherpaDir = Join-Path $deps "sherpa-onnx"
$exportVenv = Join-Path $deps "nawa-export-venv"

# SenseVoice int8 权重的原始大小与摘要（切片拼装后必须完全一致）
$SenseVoiceSize = 239233841
$SenseVoiceSha256 = "C71F0CE00BEC95B07744E116345E33D8CBBE08CEF896382CF907BF4B51A2CD51"

# 切片入库的 TTS 权重：克隆后本地拼装（无需联网），拼完删除切片（-KeepParts 可保留）
# 单文件超 Gitee 100MB 上限的两个 onnx 才需要切片，其余直接入库
$TtsSlices = @(
    @{ Target = "tts\kokoro-int8-multi-lang-v1_1\model.int8.onnx";
       Parts = @("tts\kokoro-int8-multi-lang-v1_1\model.int8.onnx.part1",
                 "tts\kokoro-int8-multi-lang-v1_1\model.int8.onnx.part2");
       Size = 114203914;
       Sha256 = "05D793700B0B507F760C183C0E39BDD6A97B43D32FDC7BF7B54A5179F1B11222" },
    @{ Target = "tts\sherpa-onnx-zipvoice-distill-int8-zh-en-emilia\decoder.int8.onnx";
       Parts = @("tts\sherpa-onnx-zipvoice-distill-int8-zh-en-emilia\decoder.int8.onnx.part1",
                 "tts\sherpa-onnx-zipvoice-distill-int8-zh-en-emilia\decoder.int8.onnx.part2");
       Size = 124657100;
       Sha256 = "3CC2E08A96610D7EA1B227398E97CDBBE0414499741D3AEC0B8113DB2A2AB251" }
)

# 首片路径 -> 目标名（-Check 用它判断「切片在本地」）
$SliceFirstPart = @{}
$SlicePartsOf = @{}
$SlicePartsOf["sensevoice.int8.onnx"] = @("sensevoice.int8.onnx.part1",
        "sensevoice.int8.onnx.part2", "sensevoice.int8.onnx.part3")
$SliceFirstPart["sensevoice.int8.onnx"] = "sensevoice.int8.onnx.part1"
foreach ($slice in $TtsSlices) {
    $SlicePartsOf[$slice.Target] = $slice.Parts
    $SliceFirstPart[$slice.Target] = $slice.Parts[0]
}

# 还原目标清单：文件名必须与之一致
$expectFiles = @(
    "coco80.names",
    "yolo26n.onnx",
    "face_detection_yunet_2023mar.onnx",
    "emotion-ferplus-8.onnx",
    "silero_vad.onnx",
    "sensevoice.int8.onnx",
    "sensevoice.tokens.txt",
    "test_wavs\zh.wav",
    "test_wavs\en.wav",
    "test_wavs\ja.wav",
    "test_wavs\ko.wav",
    "test_wavs\yue.wav",
    "tts\kokoro-int8-multi-lang-v1_1\model.int8.onnx",
    "tts\kokoro-int8-multi-lang-v1_1\voices.bin",
    "tts\vits-piper-zh_CN-xiao_ya-medium-int8\zh_CN-xiao_ya-medium.onnx",
    "tts\sherpa-onnx-zipvoice-distill-int8-zh-en-emilia\decoder.int8.onnx",
    "tts\sherpa-onnx-zipvoice-distill-int8-zh-en-emilia\vocos_24khz.onnx"
)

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
Write-Host "[models] $models"

# --- 自检模式：只报告缺什么，不下载 ---
if ($Check) {
    $missing = 0
    Write-Host ""
    Write-Host "=== restore check ==="
    foreach ($name in $expectFiles) {
        $path = Join-Path $models $name
        if (Test-Path $path) {
            "{0,-38} OK      {1,12:N0} bytes" -f $name, (Get-Item $path).Length | Write-Host
        } elseif ($SliceFirstPart.ContainsKey($name) -and
                  (Test-Path (Join-Path $models $SliceFirstPart[$name]))) {
            "{0,-38} MISSING (切片在本地，去掉 -Check 会自动拼装)" -f $name | Write-Host
            $missing += 1
        } else {
            "{0,-38} MISSING" -f $name | Write-Host
            $missing += 1
        }
    }
    if ($missing -eq 0) {
        Write-Host "全部就绪。"
        exit 0
    }
    Write-Host ("缺少 " + $missing + " 个文件，去掉 -Check 再跑一次即可还原。")
    exit 1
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

# 切片拼装：拼完校验大小与 SHA256，校验通过才删除切片（-KeepParts 可保留）
function Join-Slices {
    param([string]$Target, [string[]]$Parts, [int64]$Size, [string]$Sha256, [string]$Label)

    $outStream = [System.IO.File]::Create($Target)
    try {
        foreach ($part in $Parts) {
            $inStream = [System.IO.File]::OpenRead($part)
            try { $inStream.CopyTo($outStream) } finally { $inStream.Dispose() }
            Write-Host ("[join ]   + " + (Split-Path -Leaf $part))
        }
    } finally {
        $outStream.Dispose()
    }
    $len = (Get-Item $Target).Length
    $hash = (Get-FileHash $Target -Algorithm SHA256).Hash
    if ($len -ne $Size -or $hash -ne $Sha256) {
        Remove-Item $Target -Force
        throw ("slice assembly failed: " + $Label + " size=" + $len + " sha256=" + $hash)
    }
    Write-Host ("[ok  ] {0} ({1:N0} bytes, sha256 校验通过)" -f $Label, $len)

    if (-not $KeepParts) {
        foreach ($part in $Parts) { Remove-Item $part -Force }
        Write-Host ("[clean] 已删除切片（-KeepParts 可保留）：" + (Split-Path -Leaf $Label))
        $relParts = @()
        foreach ($part in $Parts) {
            $relParts += ("models/" + ($part.Replace($models + "\", "").Replace("\", "/")))
        }
        if ($models -eq (Join-Path $root "models")) {
            Set-SkipWorktree -RelPaths $relParts
        }
    }
}

# 给刚删除的切片打 skip-worktree，让 git status 保持干净；未入库的切片跳过（不会报错中断）
function Set-SkipWorktree {
    param([string[]]$RelPaths)

    $prev = $ErrorActionPreference
    $ErrorActionPreference = "Continue"
    & git -C $root update-index --skip-worktree @RelPaths 2>$null | Out-Null
    $ok = ($LASTEXITCODE -eq 0)
    $ErrorActionPreference = $prev
    if ($ok) {
        Write-Host "[clean] 已对切片设置 skip-worktree，git status 不会显示删除"
        Write-Host ("[clean] 需要恢复切片：git update-index --no-skip-worktree " + ($RelPaths -join " ") + " ; git checkout -- models/")
    } else {
        Write-Host "[clean] 切片尚未入库，跳过 skip-worktree"
    }
}

function Invoke-GitHubAsset {
    param([string]$Repo, [string]$Pattern)

    $req = "https://api.github.com/repos/$Repo/releases?per_page=20"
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

# 导出 ONNX 需要 ultralytics + onnx；没有就建一个仓库外的独立 venv（不污染仓库）
function Get-ExportPython {
    param([string]$VenvDir)

    $py = Join-Path $VenvDir "Scripts\python.exe"
    if (Test-Path $py) {
        return $py
    }
    Write-Host ("[venv ] create " + $VenvDir)
    & python -m venv $VenvDir
    if ($LASTEXITCODE -ne 0) { throw "venv create failed" }

    $proxyArgs = @()
    if ($Proxy -ne "") { $proxyArgs = @("--proxy", $Proxy) }
    & $py -m pip install --quiet --upgrade pip @proxyArgs
    Write-Host "[pip  ] install ultralytics onnx (first run ~2-3GB)"
    & $py -m pip install --quiet ultralytics onnx @proxyArgs
    if ($LASTEXITCODE -ne 0) { throw "pip install ultralytics/onnx failed" }
    return $py
}

# --- 0. YOLO 演示模型：官方 .pt -> end2end ONNX（AGPL-3.0，仅演示用途） ---
$yoloOnnx = Join-Path $models "yolo26n.onnx"
if ($SkipYolo) {
    Write-Host "[skip ] yolo26n.onnx (-SkipYolo)"
} elseif ((Test-Path $yoloOnnx) -and (-not $Force)) {
    Write-Host ("[skip ] yolo26n.onnx ({0:N0} bytes)" -f (Get-Item $yoloOnnx).Length)
} else {
    $ptPath = Join-Path $deps "yolo26n.pt"
    Invoke-Download `
        -Url "https://huggingface.co/Ultralytics/YOLO26/resolve/main/yolo26n.pt" `
        -OutFile $ptPath -MinBytes 1000000
    $py = Get-ExportPython -VenvDir $exportVenv
    Write-Host "[export] yolo26n.pt -> yolo26n.onnx"
    & $py (Join-Path $root "scripts/export_onnx.py") --model $ptPath --imgsz 640 --opset 18 --end2end --out $yoloOnnx
    if ($LASTEXITCODE -ne 0) { throw "export_onnx.py failed" }
    if (-not (Test-Path $yoloOnnx)) { throw ("export did not produce " + $yoloOnnx) }
}

# --- 1. 人脸检测：YuNet（Apache-2.0，约 0.23MB） ---
Invoke-Download `
    -Url "https://media.githubusercontent.com/media/opencv/opencv_zoo/main/models/face_detection_yunet/face_detection_yunet_2023mar.onnx" `
    -OutFile (Join-Path $models "face_detection_yunet_2023mar.onnx") `
    -MinBytes 150000

# --- 2. 表情识别：emotion-ferplus-8（约 34MB） ---
Invoke-Download `
    -Url "https://media.githubusercontent.com/media/onnx/models/main/validated/vision/body_analysis/emotion_ferplus/model/emotion-ferplus-8.onnx" `
    -OutFile (Join-Path $models "emotion-ferplus-8.onnx") `
    -MinBytes 1000000

# --- 3. 语音端点检测：Silero VAD（MIT，约 2MB） ---
Invoke-Download `
    -Url "https://raw.githubusercontent.com/snakers4/silero-vad/master/src/silero_vad/data/silero_vad.onnx" `
    -OutFile (Join-Path $models "silero_vad.onnx") `
    -MinBytes 500000

# --- 4. sherpa-onnx 静态库（放 C:\deps，不入库；Debug/Release 两套 CRT） ---
# 本地已装好就不用联网：Release + Debug 两套库与头文件都在才跳过（-Force 强制重下）
$sherpaReady = (Test-Path (Join-Path $sherpaDir "include\sherpa-onnx\c-api\c-api.h")) -and
               (Test-Path (Join-Path $sherpaDir "lib\sherpa-onnx-c-api.lib")) -and
               (Test-Path (Join-Path $deps "sherpa-onnx-debug\lib\sherpa-onnx-c-api.lib"))
if ($SkipSherpa -or $SkipAsr) {
    Write-Host "[skip ] sherpa-onnx (-SkipSherpa/-SkipAsr)"
} elseif ($sherpaReady -and (-not $Force)) {
    Write-Host ("[skip ] sherpa-onnx (+debug) already installed at " + $sherpaDir)
} else {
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

    # 4b. 头文件：静态库包里没有，从对应 tag 源码取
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

    # 4c. Debug 版静态库（MSVC Debug 必须用同 CRT 变体）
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
    $hdrDbgDir = Join-Path $sherpaDbgDir "include\sherpa-onnx\c-api"
    if (-not (Test-Path $hdrDbgDir)) { New-Item -ItemType Directory -Path $hdrDbgDir -Force | Out-Null }
    Copy-Item (Join-Path $sherpaDir "include\sherpa-onnx\c-api\c-api.h") $hdrDbgDir -Force
}

# --- 5. SenseVoice-Small：优先用仓库内的切片本地拼装，缺失时才联网下载 ---
#   228MB 超过 Gitee 单文件上限，仓库里存的是 sensevoice.int8.onnx.part1..3
$asrModel = Join-Path $models "sensevoice.int8.onnx"
$asrParts = @()
foreach ($idx in 1..3) {
    $cand = Join-Path $models ("sensevoice.int8.onnx.part" + $idx)
    if (Test-Path $cand) { $asrParts += $cand }
}
if ($SkipAsr) {
    Write-Host "[skip ] sensevoice (-SkipAsr)"
} elseif ((Test-Path $asrModel) -and (-not $Force)) {
    Write-Host ("[skip ] sensevoice.int8.onnx ({0:N0} bytes)" -f (Get-Item $asrModel).Length)
} elseif ($asrParts.Count -eq 3) {
    # 本地拼装：克隆后无需联网即可得到完整权重
    Write-Host "[join ] sensevoice.int8.onnx <- part1..3"
    $outStream = [System.IO.File]::Create($asrModel)
    try {
        foreach ($part in $asrParts) {
            $inStream = [System.IO.File]::OpenRead($part)
            try { $inStream.CopyTo($outStream) } finally { $inStream.Dispose() }
            Write-Host ("[join ]   + " + (Split-Path -Leaf $part))
        }
    } finally {
        $outStream.Dispose()
    }
    $hash = (Get-FileHash $asrModel -Algorithm SHA256).Hash
    $len = (Get-Item $asrModel).Length
    if ($len -ne $SenseVoiceSize -or $hash -ne $SenseVoiceSha256) {
        Remove-Item $asrModel -Force
        throw ("sensevoice assembly failed: size=" + $len + " sha256=" + $hash)
    }
    Write-Host ("[ok  ] sensevoice.int8.onnx ({0:N0} bytes, sha256 校验通过)" -f $len)

    # 拼装成功即删除切片，避免 228MB 重复占用（-KeepParts 可保留）
    if (-not $KeepParts) {
        $relParts = @()
        foreach ($part in $asrParts) {
            Remove-Item $part -Force
            $relParts += ("models/" + (Split-Path -Leaf $part))
        }
        Write-Host "[clean] 已删除切片 part1..3（-KeepParts 可保留）"
        # 切片是入库文件，删除后让 git status 保持干净；恢复方法写进提示
        if ($models -eq (Join-Path $root "models")) {
            Set-SkipWorktree -RelPaths $relParts
        }
    }
} else {
    $asrName = "sherpa-onnx-sense-voice-zh-en-ja-ko-yue-2024-07-17"
    $asrPkg = Join-Path $deps ($asrName + ".tar.bz2")
    $asrTmp = Join-Path $deps "sensevoice_tmp"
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

# --- 4. TTS 模型：kokoro（默认音色）/ piper（最轻）/ zipvoice（音色克隆） ---
# 小文件（kekoro 的 voices.bin / lexicon、zipvoice 的 encoder / vocos、piper 整个目录）随仓库提供，
# 超 100MB 的 model.int8.onnx 与 decoder.int8.onnx 按 80MB 切成 *.part1..2 入库，这里本地拼装
$ttsRoot = Join-Path $models "tts"
if ($SkipTts) {
    Write-Host "[skip ] tts models (-SkipTts)"
} else {
    if (-not (Test-Path $ttsRoot)) { New-Item -ItemType Directory -Path $ttsRoot | Out-Null }

    # 4a. 切片拼装（仓库自带切片，无需联网）
    foreach ($slice in $TtsSlices) {
        $target = Join-Path $models $slice.Target
        if ((Test-Path $target) -and (-not $Force)) {
            Write-Host ("[skip ] " + $slice.Target + " (已拼装)")
            continue
        }
        $parts = @()
        $missingParts = @()
        foreach ($p in $slice.Parts) {
            $full = Join-Path $models $p
            $parts += $full
            if (-not (Test-Path $full)) { $missingParts += $p }
        }
        if ($missingParts.Count -gt 0) {
            Write-Host ("[warn ] 缺切片，跳过拼装: " + ($missingParts -join ", "))
            continue
        }
        Write-Host ("[join ] " + $slice.Target)
        Join-Slices -Target $target -Parts $parts -Size $slice.Size -Sha256 $slice.Sha256 `
            -Label $slice.Target
    }

    # 4b. 缺主文件才联网下载（切片齐了就不用下，实现「克隆即可跑」）
    $ttsPkgs = @(
        @{ Name = "kokoro-int8-multi-lang-v1_1"; Key = "model.int8.onnx";
           File = "kokoro-int8-multi-lang-v1_1.tar.bz2"; Min = 100000000 },
        @{ Name = "vits-piper-zh_CN-xiao_ya-medium-int8"; Key = "zh_CN-xiao_ya-medium.onnx";
           File = "vits-piper-zh_CN-xiao_ya-medium-int8.tar.bz2"; Min = 10000000 },
        @{ Name = "sherpa-onnx-zipvoice-distill-int8-zh-en-emilia"; Key = "decoder.int8.onnx";
           File = "sherpa-onnx-zipvoice-distill-int8-zh-en-emilia.tar.bz2"; Min = 100000000 }
    )
    foreach ($pkg in $ttsPkgs) {
        $dir = Join-Path $ttsRoot $pkg.Name
        if ((Test-Path (Join-Path $dir $pkg.Key)) -and (-not $Force)) {
            Write-Host ("[skip ] tts\" + $pkg.Name)
            continue
        }
        $bz2 = Join-Path $deps $pkg.File
        Invoke-Download `
            -Url ("https://github.com/k2-fsa/sherpa-onnx/releases/download/tts-models/" + $pkg.File) `
            -OutFile $bz2 -MinBytes $pkg.Min
        & tar.exe -xjf $bz2 -C $ttsRoot
        if ($LASTEXITCODE -ne 0) { throw ("tar extract failed: " + $bz2) }
        Write-Host ("[ok  ] tts\" + $pkg.Name)
    }
    # zipvoice 只给 encoder/decoder，声码器要单独取
    $vocos = Join-Path $ttsRoot "sherpa-onnx-zipvoice-distill-int8-zh-en-emilia\vocos_24khz.onnx"
    if ((-not (Test-Path $vocos)) -or $Force) {
        Invoke-Download `
            -Url "https://github.com/k2-fsa/sherpa-onnx/releases/download/vocoder-models/vocos_24khz.onnx" `
            -OutFile $vocos -MinBytes 50000000
    }
}

# --- 汇总与最终校验 ---
Write-Host ""
Write-Host "=== models ==="
Get-ChildItem $models -Recurse -File | ForEach-Object {
    $rel = $_.FullName.Replace($models + "\", "")
    "{0,-38} {1,12:N0}" -f $rel, $_.Length | Write-Host
}

$missingFinal = 0
foreach ($name in $expectFiles) {
    if (-not (Test-Path (Join-Path $models $name))) {
        Write-Host ("[warn ] missing: " + $name)
        $missingFinal += 1
    }
}
if ($missingFinal -eq 0) {
    Write-Host "done. models 目录已与默认布局一致。"
} else {
    Write-Host ("done with " + $missingFinal + " missing item(s).")
}
