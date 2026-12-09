#!/usr/bin/env bash
#
# puara-server — start the show stack: soundworks server + OSC bridge.
#
# Linux and macOS (bash 3.2 is enough); on Windows use scripts\start.cmd.
#
# Both run in this one terminal; Ctrl-C stops both. ENV defaults to `dev`
# (HTTPS, written by scripts/install.sh) and falls back to `default` (plain
# HTTP, desktop testing only) when config/env-dev.yaml is absent.
#
# Usage:
#   ./scripts/start.sh                  server + bridge
#   ./scripts/start.sh --env default    plain HTTP, no certificate
#   ./scripts/start.sh --no-bridge      server only
#   ./scripts/start.sh --bridge <host>  send the OSC to <host> (IP or name)
#   ./scripts/start.sh --port <n>       send the OSC to UDP port <n>
#   ./scripts/start.sh --dump           also run oscdump on the first OSC port
#   ./scripts/start.sh --serve-ca       only serve the mkcert root CA to phones
#
# --bridge and --port replace the host and the port of the first entry of
# oscDestinations (config/puara.yaml) for this run and keep the other entries.
# Give both to change both (--bridge 192.168.1.60 --port 9001).
#
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
CA_PORT=8001

ENV_NAME=""
RUN_BRIDGE=1
RUN_DUMP=0
SERVE_CA_ONLY=0
OSC_HOST=""
OSC_PORT_ARG=""

while [ $# -gt 0 ]; do
  case "$1" in
    --env) ENV_NAME="${2:?--env needs a name}"; shift 2 ;;
    --no-bridge) RUN_BRIDGE=0; shift ;;
    --bridge)
      # a missing host would otherwise swallow the next option as one
      case "${2:-}" in
        ''|-*) echo "--bridge needs a host (IP or name)" >&2; exit 2 ;;
      esac
      OSC_HOST="$2"; shift 2 ;;
    --port) OSC_PORT_ARG="${2:?--port needs a UDP port number}"; shift 2 ;;
    --dump) RUN_DUMP=1; shift ;;
    --serve-ca) SERVE_CA_ONLY=1; shift ;;
    # the comment block at the top of this file, up to its first code line
    -h|--help) awk 'NR > 1 { if (/^#/) print; else exit }' "${BASH_SOURCE[0]}"; exit 0 ;;
    *) echo "unknown option: $1" >&2; exit 2 ;;
  esac
done

# 1 to 65535, digits only. The length test keeps an overlong number away from
# the arithmetic, where bash would wrap it.
valid_port() {
  case "$1" in ''|*[!0-9]*) return 1 ;; esac
  [ "${#1}" -le 5 ] && [ "$((10#$1))" -ge 1 ] && [ "$((10#$1))" -le 65535 ]
}

if [ -n "$OSC_PORT_ARG" ] && ! valid_port "$OSC_PORT_ARG"; then
  echo "--port needs a UDP port from 1 to 65535, got: ${OSC_PORT_ARG}" >&2
  exit 2
fi
if [ "$RUN_BRIDGE" -eq 0 ] && [ -n "${OSC_HOST}${OSC_PORT_ARG}" ]; then
  echo "--bridge and --port set where the bridge sends, and --no-bridge does not start it" >&2
  exit 2
fi

# Read by the bridge and by the --dump port lookup below, both through
# src/shared/load-puara-config.js.
if [ -n "$OSC_HOST" ]; then
  export PUARA_OSC_HOST="$OSC_HOST"
fi
if [ -n "$OSC_PORT_ARG" ]; then
  export PUARA_OSC_PORT="$((10#$OSC_PORT_ARG))"
fi

case "$(uname -s)" in
  Linux|Darwin) ;;
  *) echo "unsupported system: $(uname -s). On Windows, run scripts\\start.cmd." >&2; exit 1 ;;
esac

cd "$REPO_ROOT"

info() { printf '\033[1m%s\033[0m\n' "$1"; }
warn() { printf '\033[33m! %s\033[0m\n' "$1"; }

# skips docker/VM/VPN adapters; shared with install.sh and the Windows scripts
detect_lan_ip() {
  node scripts/lan-ip.mjs
}

# ------------------------------------------------------- serve the root CA
# Plain HTTP on purpose: a phone that does not trust the CA yet cannot fetch it
# over a certificate signed by that same CA. Only the public certificate is
# exposed here, never the CA private key.
if [ "$SERVE_CA_ONLY" -eq 1 ]; then
  MKCERT="$(command -v mkcert || echo "${HOME}/.local/bin/mkcert")"
  [ -x "$MKCERT" ] || { echo "mkcert not found — run ./scripts/install.sh" >&2; exit 1; }
  CAROOT="$("$MKCERT" -CAROOT)"
  [ -f "${CAROOT}/rootCA.pem" ] || { echo "no rootCA.pem in ${CAROOT}" >&2; exit 1; }

  LAN_IP="$(detect_lan_ip || echo 127.0.0.1)"

  info "Serving the mkcert root CA on http://${LAN_IP}:${CA_PORT}/rootCA.crt"
  echo "  Open that URL on the phone, install it, then trust it:"
  echo "    iOS      profile install, THEN Settings > General > About >"
  echo "             Certificate Trust Settings > enable"
  echo "    Android  Settings > Security > Install a certificate > CA certificate"
  echo
  warn "This CA lets whoever holds ${CAROOT}/rootCA-key.pem impersonate any"
  warn "HTTPS site to that phone. Own test devices only; remove it afterwards."
  echo
  echo "  Ctrl-C to stop serving (do that as soon as the phone is enrolled)."
  exec node scripts/serve-ca.mjs "${CAROOT}/rootCA.pem" "$LAN_IP" "$CA_PORT"
fi

# -------------------------------------------------------------- env pick
if [ -z "$ENV_NAME" ]; then
  if [ -f "config/env-dev.yaml" ]; then
    ENV_NAME="dev"
  else
    ENV_NAME="default"
    warn "no config/env-dev.yaml — falling back to plain HTTP."
    warn "Phone sensors need HTTPS: run ./scripts/install.sh to set it up."
  fi
fi

[ -f "config/env-${ENV_NAME}.yaml" ] \
  || { echo "config/env-${ENV_NAME}.yaml not found" >&2; exit 1; }

[ -f ".build/server.js" ] \
  || { echo ".build/server.js missing — run npm run build (or ./scripts/install.sh)" >&2; exit 1; }

# ---------------------------------------------------------- certificate
# A new network, a new machine or a copied folder leaves the certificate
# without the address phones now use, and they refuse it. Reissued here with
# the same mkcert CA, so phones that trusted it still do (scripts/https.mjs).
node scripts/https.mjs --env "$ENV_NAME" \
  || warn "HTTPS not set up for this address — phones may refuse the connection"

# ------------------------------------------------------------- teardown
PIDS=()
cleanup() {
  trap - INT TERM EXIT
  for pid in "${PIDS[@]:-}"; do
    [ -n "$pid" ] && kill "$pid" 2>/dev/null || true
  done
  wait 2>/dev/null || true
  echo
  info "stopped"
}
trap cleanup INT TERM EXIT

# --------------------------------------------------------------- server
info "Starting server (ENV=${ENV_NAME})"
ENV="$ENV_NAME" node .build/server.js &
PIDS+=($!)

# The bridge is a soundworks client and needs the server up before it connects.
sleep 2

# --------------------------------------------------------------- bridge
if [ "$RUN_BRIDGE" -eq 1 ]; then
  info "Starting OSC bridge"
  ENV="$ENV_NAME" node .build/clients/puara-bridge.js &
  PIDS+=($!)
fi

# -------------------------------------------------------------- oscdump
if [ "$RUN_DUMP" -eq 1 ]; then
  if ! command -v oscdump >/dev/null 2>&1; then
    warn "oscdump not found (apt install liblo-tools, or brew install liblo) — skipping --dump"
  else
    # the first destination as the bridge sees it, --bridge and --port included
    DUMP_TARGET="$(node -e "
      import('./src/shared/load-puara-config.js').then(m => {
        const { host, port } = m.loadPuaraConfig().oscDestinations[0];
        console.log(host + ' ' + port);
      });
    " 2>/dev/null || true)"
    [ -n "$DUMP_TARGET" ] || DUMP_TARGET="127.0.0.1 9000"
    DUMP_HOST="${DUMP_TARGET% *}"
    OSC_PORT="${DUMP_TARGET##* }"
    case "$DUMP_HOST" in
      127.*|localhost|::1) ;;
      *)
        warn "oscdump listens on this machine and the first OSC destination is ${DUMP_HOST},"
        warn "so it stays silent unless that host is this machine."
        ;;
    esac
    warn "oscdump binds UDP ${OSC_PORT} exclusively — ossia score cannot also"
    warn "listen there. Add a second entry to oscDestinations for both at once."
    info "Starting oscdump on ${OSC_PORT}"
    oscdump "$OSC_PORT" &
    PIDS+=($!)
  fi
fi

echo
info "Running. Ctrl-C to stop everything."
wait
