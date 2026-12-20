[CmdletBinding()]
param(
  [Parameter(Mandatory)][ValidateSet('Start','Show','Run','Note','Close')][string]$Action,
  [string]$Id,
  [string]$Goal,
  [string]$Criteria,
  [string]$Next,
  [string]$Evidence,
  [string]$Workspace,
  [string]$Task,
  [switch]$Fresh,
  [switch]$AcceptHead
)
$ErrorActionPreference = 'Stop'
$repo = [IO.Path]::GetFullPath((Split-Path -Parent $PSScriptRoot)).TrimEnd([char[]]@('\','/'))
$tasksDir = Join-Path $repo '.nawa/tasks'
$hasEvidence = $PSBoundParameters.ContainsKey('Evidence')
$hasNext = $PSBoundParameters.ContainsKey('Next')

function Assert-Id([string]$Value) {
  if ([string]::IsNullOrWhiteSpace($Value) -or $Value -notmatch '^[A-Za-z0-9][A-Za-z0-9._-]{0,63}$') {
    throw 'Invalid or missing -Id: use a safe slug (letters, digits, . _ -).'
  }
}
function Get-Head {
  $out = & git -C $repo rev-parse HEAD 2>$null
  if ($LASTEXITCODE -ne 0) { throw 'Unable to read git HEAD.' }
  return ("$out").Trim()
}
function Get-GitStatusShort {
  $out = @(& git -C $repo status --short 2>$null)
  if ($LASTEXITCODE -ne 0) { throw 'Unable to read git status.' }
  return ($out -join [Environment]::NewLine)
}
function Read-Task([string]$TaskId) {
  $path = Join-Path $tasksDir "$TaskId.json"
  if (-not (Test-Path -LiteralPath $path)) { throw "Task '$TaskId' not found." }
  $rec = Get-Content -LiteralPath $path -Raw -Encoding utf8 | ConvertFrom-Json
  if ([string]$rec.id -cne $TaskId) {
    throw "Task file '$TaskId.json' has mismatched internal id '$($rec.id)'."
  }
  return $rec
}
function Save-Task($Rec) {
  New-Item -ItemType Directory -Force -Path $tasksDir | Out-Null
  $Rec.updatedUtc = [DateTime]::UtcNow.ToString('o')
  $json = $Rec | ConvertTo-Json -Depth 6
  $path = Join-Path $tasksDir "$($Rec.id).json"
  $tmp = Join-Path $tasksDir (".$($Rec.id)." + [guid]::NewGuid().ToString('N') + '.tmp')
  $bytes = [Text.UTF8Encoding]::new($false).GetBytes($json)
  $fs = [IO.File]::Open($tmp, [IO.FileMode]::CreateNew, [IO.FileAccess]::Write, [IO.FileShare]::None)
  try { $fs.Write($bytes, 0, $bytes.Length); $fs.Flush($true) } finally { $fs.Dispose() }
  [IO.File]::Move($tmp, $path, $true)
}
function Invoke-WithLock([string]$TaskId, [scriptblock]$Body) {
  New-Item -ItemType Directory -Force -Path $tasksDir | Out-Null
  $lockPath = Join-Path $tasksDir "$TaskId.lock"
  $stream = $null
  try {
    $deadline = [DateTime]::UtcNow.AddSeconds(10)
    while (-not $stream) {
      try {
        $stream = [IO.File]::Open($lockPath, [IO.FileMode]::OpenOrCreate, [IO.FileAccess]::ReadWrite, [IO.FileShare]::None)
      } catch [IO.IOException] {
        if ([DateTime]::UtcNow -ge $deadline) { throw "Timed out waiting for exclusive lock on task '$TaskId'." }
        Start-Sleep -Milliseconds 50
      }
    }
    & $Body
  } finally {
    if ($stream) { $stream.Dispose() }
    Remove-Item -LiteralPath $lockPath -Force -ErrorAction SilentlyContinue
  }
}
function Resolve-Workspace([string]$Path) {
  if ([string]::IsNullOrWhiteSpace($Path) -or -not [IO.Path]::IsPathRooted($Path)) {
    throw 'Workspace must be an absolute path outside the repository.'
  }
  $resolved = (Resolve-Path -LiteralPath $Path).Path
  if (-not (Get-Item -LiteralPath $resolved).PSIsContainer) { throw 'Workspace must be a directory.' }
  $ws = [IO.Path]::GetFullPath($resolved).TrimEnd([char[]]@('\','/'))
  if ($ws.Equals($repo, [StringComparison]::OrdinalIgnoreCase) -or $ws.StartsWith("$repo\", [StringComparison]::OrdinalIgnoreCase)) {
    throw 'Workspace must be outside the repository.'
  }
  return $ws
}

switch ($Action) {
  'Start' {
    Assert-Id $Id
    if ([string]::IsNullOrWhiteSpace($Goal) -or [string]::IsNullOrWhiteSpace($Criteria) -or [string]::IsNullOrWhiteSpace($Next)) {
      throw 'Start requires -Goal, -Criteria and -Next.'
    }
    $ws = Resolve-Workspace $Workspace
    Invoke-WithLock $Id {
      $path = Join-Path $tasksDir "$Id.json"
      if (Test-Path -LiteralPath $path) { throw "Task '$Id' already exists." }
      $rec = [pscustomobject][ordered]@{
        id = $Id; goal = $Goal; criteria = $Criteria; next = $Next
        evidence = $(if ($hasEvidence) { $Evidence } else { '' })
        workspace = $ws; base = (Get-Head); status = 'open'; sessionId = ''; lastTask = ''; updatedUtc = ''
      }
      Save-Task $rec
      "Started task '$Id'."
    }
  }
  'Show' {
    $head = Get-Head
    $gitStatus = Get-GitStatusShort
    if ($Id) {
      Assert-Id $Id
      $rec = Read-Task $Id
      $rec | ConvertTo-Json -Depth 6
    } else {
      $open = @()
      if (Test-Path -LiteralPath $tasksDir) {
        foreach ($file in (Get-ChildItem -LiteralPath $tasksDir -Filter '*.json' -File | Sort-Object Name)) {
          $t = Read-Task $file.BaseName
          if ($t.status -ne 'closed') { $open += $t }
        }
      }
      if ($open.Count -eq 0) { 'No unclosed tasks.' }
      foreach ($t in $open) {
        $stale = if ([string]$t.base -ne $head) { 'yes' } else { 'no' }
        "[{0}] {1} (updated {2})" -f $t.id, $t.status, $t.updatedUtc
        "  goal: {0}" -f $t.goal
        "  next: {0}" -f $t.next
        "  criteria: {0}" -f $t.criteria
        "  evidence: {0}" -f $t.evidence
        "  workspace: {0}" -f $t.workspace
        "  sessionId: {0}" -f $t.sessionId
        "  base: {0} (stale: {1})" -f $t.base, $stale
        "  lastTask: {0}" -f $t.lastTask
      }
    }
    'Note: lastTask stores the last Run instruction for troubleshooting; never include secrets or credentials in task instructions.'
    "Current git HEAD: $head"
    'git status --short:'
    if ($gitStatus) { $gitStatus } else { '(clean)' }
  }
  'Note' {
    Assert-Id $Id
    if (-not $hasEvidence -and -not $hasNext -and -not $AcceptHead) {
      throw 'Note requires -Evidence, -Next or -AcceptHead.'
    }
    Invoke-WithLock $Id {
      $rec = Read-Task $Id
      if ($rec.status -eq 'closed') { throw "Task '$Id' is closed." }
      if ($hasEvidence) { $rec.evidence = $Evidence }
      if ($hasNext) { $rec.next = $Next }
      if ($AcceptHead) { $rec.base = Get-Head }
      if ($rec.status -in @('running', 'failed')) { $rec.status = 'open' }
      Save-Task $rec
      "Updated task '$Id'."
    }
  }
  'Close' {
    Assert-Id $Id
    if (-not $hasEvidence -or [string]::IsNullOrWhiteSpace($Evidence)) {
      throw 'Close requires a non-empty -Evidence value in this call.'
    }
    Invoke-WithLock $Id {
      $rec = Read-Task $Id
      if ($rec.status -eq 'closed') { throw "Task '$Id' is already closed." }
      $rec.evidence = $Evidence
      if ($hasNext) { $rec.next = $Next }
      $rec.status = 'closed'
      Save-Task $rec
      "Closed task '$Id'."
    }
  }
  'Run' {
    Assert-Id $Id
    if ([string]::IsNullOrWhiteSpace($Task)) { throw 'Run requires -Task.' }
    Invoke-WithLock $Id {
      $rec = Read-Task $Id
      if ($rec.status -eq 'closed') { throw "Task '$Id' is closed." }
      if ($rec.status -in @('running', 'failed')) {
        throw "Task '$Id' is $($rec.status); run Note first."
      }
      $currentHead = Get-Head
      if ($currentHead -ne $rec.base) {
        throw "Baseline changed ($($rec.base) -> $currentHead); run Note -AcceptHead first."
      }
      $instruction = $Task
      if (-not $rec.sessionId -or $Fresh) {
        $instruction = @"
$Task

--- Task Context ---
Id: $($rec.id)
Goal: $($rec.goal)
Criteria: $($rec.criteria)
Evidence: $($rec.evidence)
Next: $($rec.next)
"@
      }
      $rec.status = 'running'
      $rec.lastTask = $Task
      Save-Task $rec
      $dispatch = Join-Path $env:LOCALAPPDATA 'NAWA\dev-agent\dispatch.ps1'
      $pwshArgs = @('-NoProfile', '-File', $dispatch, '-Workspace', $rec.workspace, '-Task', $instruction)
      if ($rec.sessionId -and -not $Fresh) { $pwshArgs += @('-SessionId', $rec.sessionId) }
      $parsed = $null
      try {
        $prevEap = $ErrorActionPreference
        $ErrorActionPreference = 'Continue'
        try {
          $raw = @(& pwsh @pwshArgs 2>$null)
          $exit = $LASTEXITCODE
        } finally {
          $ErrorActionPreference = $prevEap
        }
        if ($exit -ne 0) { throw "Dispatch exited with code $exit." }
        $lines = @($raw | ForEach-Object { "$_".Trim() } | Where-Object { $_ })
        if ($lines.Count -eq 0) { throw 'Dispatch produced no output.' }
        try { $parsed = $lines[-1] | ConvertFrom-Json } catch { throw 'Dispatch output was not valid JSON.' }
        if ([string]::IsNullOrWhiteSpace([string]$parsed.sessionId) -or -not ($parsed.PSObject.Properties.Name -contains 'reply')) {
          throw 'Dispatch JSON must contain sessionId and reply.'
        }
      } catch {
        $rec.status = 'failed'
        Save-Task $rec
        throw
      }
      $rec.sessionId = [string]$parsed.sessionId
      $rec.status = 'review'
      Save-Task $rec
      Write-Output ([string]$parsed.reply)
    }
  }
}
