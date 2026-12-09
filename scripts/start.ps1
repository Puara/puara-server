# puara-server - start the show stack on Windows: soundworks server + OSC
# bridge. The Windows twin of scripts/start.sh; keep the two in step.
#
# Run it through scripts\start.cmd, which starts it without changing the
# machine's PowerShell execution policy.
#
# Both run in this one window; Ctrl-C stops both. -Env defaults to `dev`
# (HTTPS, written by scripts\install.cmd) and falls back to `default` (plain
# HTTP, desktop testing only) when config\env-dev.yaml is absent.
#
# Usage:
#   scripts\start.cmd                  server + bridge
#   scripts\start.cmd -Env default     plain HTTP, no certificate
#   scripts\start.cmd -NoBridge        server only
#   scripts\start.cmd -Bridge <host>   send the OSC to <host> (IP or name)
#   scripts\start.cmd -Port <n>        send the OSC to UDP port <n>
#   scripts\start.cmd -Dump            also run oscdump on the first OSC port
#   scripts\start.cmd -ServeCa         only serve the mkcert root CA to phones
#
# -Bridge and -Port replace the host and the port of the first entry of
# oscDestinations (config\puara.yaml) for this run and keep the other entries.
# Give both to change both (-Bridge 192.168.1.60 -Port 9001).
#
# ASCII only and Windows PowerShell 5.1 syntax - see install.ps1.

param(
  [Alias('Env')][string]$EnvName = '',
  [switch]$NoBridge,
  [string]$Bridge = '',
  # 0 = not given. PowerShell checks the range only on a value passed in.
  [ValidateRange(1, 65535)][int]$Port = 0,
  [switch]$Dump,
  [switch]$ServeCa
)

$ErrorActionPreference = 'Stop'

$RepoRoot = Split-Path -Parent $PSScriptRoot
$CaPort = 8001

Set-Location $RepoRoot

function Info([string]$Message) { Write-Host $Message -ForegroundColor White }
function Warn([string]$Message) { Write-Host "! $Message" -ForegroundColor Yellow }
function Fail([string]$Message) { Write-Host $Message -ForegroundColor Red; exit 1 }

if ($NoBridge -and ($Bridge -or $Port)) {
  Fail '-Bridge and -Port set where the bridge sends, and -NoBridge does not start it'
}

# skips Hyper-V/WSL, VM and VPN adapters; shared with the macOS/Linux scripts
function Get-LanIp {
  $Ip = "$(& node scripts/lan-ip.mjs)".Trim()
  if ($LASTEXITCODE -ne 0 -or -not $Ip) {
    return '127.0.0.1'
  }
  return $Ip
}

# ------------------------------------------------------- serve the root CA
# Plain HTTP on purpose: a phone that does not trust the CA yet cannot fetch it
# over a certificate signed by that same CA. Only the public certificate is
# exposed here, never the CA private key.
if ($ServeCa) {
  $OnPath = Get-Command mkcert -ErrorAction SilentlyContinue
  $Local = Join-Path $env:LOCALAPPDATA 'puara-server\bin\mkcert.exe'
  if ($OnPath) {
    $Mkcert = $OnPath.Source
  } elseif (Test-Path $Local) {
    $Mkcert = $Local
  } else {
    Fail 'mkcert not found - run scripts\install.cmd'
  }
  $CaRoot = "$(& $Mkcert -CAROOT)".Trim()
  $CaFile = Join-Path $CaRoot 'rootCA.pem'
  if (-not (Test-Path $CaFile)) {
    Fail "no rootCA.pem in $CaRoot"
  }
  $LanIp = Get-LanIp

  Info "Serving the mkcert root CA on http://${LanIp}:$CaPort/rootCA.crt"
  Write-Host '  Open that URL on the phone, install it, then trust it:'
  Write-Host '    iOS      profile install, THEN Settings > General > About >'
  Write-Host '             Certificate Trust Settings > enable'
  Write-Host '    Android  Settings > Security > Install a certificate > CA certificate'
  Write-Host ''
  Warn "This CA lets whoever holds $CaRoot\rootCA-key.pem impersonate any"
  Warn 'HTTPS site to that phone. Own test devices only; remove it afterwards.'
  Write-Host ''
  Write-Host '  Ctrl-C to stop serving (do that as soon as the phone is enrolled).'
  & node scripts/serve-ca.mjs $CaFile $LanIp $CaPort
  exit $LASTEXITCODE
}

# -------------------------------------------------------------- env pick
if (-not $EnvName) {
  if (Test-Path 'config\env-dev.yaml') {
    $EnvName = 'dev'
  } else {
    $EnvName = 'default'
    Warn 'no config\env-dev.yaml - falling back to plain HTTP.'
    Warn 'Phone sensors need HTTPS: run scripts\install.cmd to set it up.'
  }
}

if (-not (Test-Path "config\env-$EnvName.yaml")) {
  Fail "config\env-$EnvName.yaml not found"
}
if (-not (Test-Path '.build\server.js')) {
  Fail '.build\server.js missing - run npm run build (or scripts\install.cmd)'
}

# ---------------------------------------------------------- certificate
# A new network, a new machine or a copied folder leaves the certificate
# without the address phones now use, and they refuse it. Reissued here with
# the same mkcert CA, so phones that trusted it still do (scripts/https.mjs).
& node scripts/https.mjs --env $EnvName
if ($LASTEXITCODE -ne 0) {
  Warn 'HTTPS not set up for this address - phones may refuse the connection'
}

# ---------------------------------------------------------- run, teardown
# The children share this console, so Ctrl-C reaches them directly; `finally`
# then stops whatever is still running, as start.sh's trap does.
$PreviousEnv = $env:ENV
$PreviousOscHost = $env:PUARA_OSC_HOST
$PreviousOscPort = $env:PUARA_OSC_PORT
$env:ENV = $EnvName
# Read by the bridge and by the -Dump port lookup below, both through
# src/shared/load-puara-config.js.
if ($Bridge) {
  $env:PUARA_OSC_HOST = $Bridge
}
if ($Port) {
  $env:PUARA_OSC_PORT = "$Port"
}
$Processes = @()
try {
  Info "Starting server (ENV=$EnvName)"
  $Processes += Start-Process -FilePath 'node' -ArgumentList '.build/server.js' -WorkingDirectory $RepoRoot -NoNewWindow -PassThru

  # The bridge is a soundworks client and needs the server up before it connects.
  Start-Sleep -Seconds 2

  if (-not $NoBridge) {
    Info 'Starting OSC bridge'
    $Processes += Start-Process -FilePath 'node' -ArgumentList '.build/clients/puara-bridge.js' -WorkingDirectory $RepoRoot -NoNewWindow -PassThru
  }

  if ($Dump) {
    $OscDump = Get-Command oscdump -ErrorAction SilentlyContinue
    if (-not $OscDump) {
      Warn 'oscdump not found (it ships with liblo) - skipping -Dump'
    } else {
      # the first destination as the bridge sees it, -Bridge and -Port included
      $Target = "$(& node -e "import('./src/shared/load-puara-config.js').then(m => { const d = m.loadPuaraConfig().oscDestinations[0]; console.log(d.host + ' ' + d.port) })")".Trim()
      $Parts = @($Target -split ' ')
      if ($LASTEXITCODE -ne 0 -or $Parts.Count -ne 2) {
        $Parts = @('127.0.0.1', '9000')
      }
      $DumpHost = $Parts[0]
      $OscPort = $Parts[1]
      if ($DumpHost -notmatch '^(127\.|localhost$|::1$)') {
        Warn "oscdump listens on this machine and the first OSC destination is $DumpHost,"
        Warn 'so it stays silent unless that host is this machine.'
      }
      Warn "oscdump binds UDP $OscPort exclusively - ossia score cannot also"
      Warn 'listen there. Add a second entry to oscDestinations for both at once.'
      Info "Starting oscdump on $OscPort"
      $Processes += Start-Process -FilePath $OscDump.Source -ArgumentList $OscPort -WorkingDirectory $RepoRoot -NoNewWindow -PassThru
    }
  }

  Write-Host ''
  Info 'Running. Ctrl-C to stop everything.'
  while (@($Processes | Where-Object { -not $_.HasExited }).Count -gt 0) {
    Start-Sleep -Milliseconds 500
  }
} finally {
  foreach ($Process in $Processes) {
    if (-not $Process.HasExited) {
      Stop-Process -Id $Process.Id -Force -ErrorAction SilentlyContinue
    }
  }
  $env:ENV = $PreviousEnv
  $env:PUARA_OSC_HOST = $PreviousOscHost
  $env:PUARA_OSC_PORT = $PreviousOscPort
  Write-Host ''
  Info 'stopped'
}
