param([switch]$Speaker, [string]$Proxy = "")
$ErrorActionPreference = "Stop"
$root = Split-Path $PSScriptRoot -Parent
$models = Join-Path $root "models"
$target = Join-Path $models "kws"
$archive = Join-Path $root "build/kws.tar.bz2"
New-Item -ItemType Directory -Force -Path $target, (Split-Path $archive -Parent) | Out-Null
function Get-NawaVerifiedModel([string]$Uri, [string]$Destination, [string]$Sha) {
    if ((Test-Path -LiteralPath $Destination) -and (Get-FileHash -LiteralPath $Destination).Hash -eq $Sha) { return }
    $options = @("--fail","--location","--retry","2","--output","$Destination.part")
    if ($Proxy) { $options += @("--proxy",$Proxy) }
    curl.exe @options $Uri
    if ($LASTEXITCODE -ne 0 -or (Get-FileHash -LiteralPath "$Destination.part").Hash -ne $Sha) {
        throw "Download or SHA256 verification failed for $Uri"
    }
    Move-Item -LiteralPath "$Destination.part" -Destination $Destination -Force
}
$source = "https://github.com/k2-fsa/sherpa-onnx/releases/download"
Get-NawaVerifiedModel "$source/kws-models/sherpa-onnx-kws-zipformer-wenetspeech-3.3M-2024-01-01-mobile.tar.bz2" $archive "B812A043AEF628A6915F89CB9A94E55F8E87E89FF904B516F822D7E0A3E6DE2B"
tar.exe -xf $archive -C $target --strip-components 1
if ($LASTEXITCODE -ne 0) { throw "KWS model extraction failed" }
if ($Speaker) {
    Get-NawaVerifiedModel "$source/speaker-recongition-models/wespeaker_zh_cnceleb_resnet34_LM.onnx" (Join-Path $models "speaker.onnx") "AD912392602573E08DC7A9F53DA5B64588413AC135D62490B86EAD7EB6E28381"
}
