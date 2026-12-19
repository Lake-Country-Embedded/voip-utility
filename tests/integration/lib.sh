#!/bin/bash
#
# Shared helpers for the multi-instance integration harness.
#
# The harness spawns separate voip-utility processes that call each other
# through the lab Asterisk (self-testing), and asserts positive and negative
# outcomes per feature. Requires: the built binary, a reachable Asterisk, and
# jq. Config is generated from testing/config/environment.json.

set -u

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_DIR="$(cd "$SCRIPT_DIR/../.." && pwd)"
BIN="$PROJECT_DIR/build/voip-utility"
WORK="/tmp/vu-itest"
DBUS_NAME="com.lce.VoipUtility"
DBUS_OBJ="/com/lce/VoipUtility"
DBUS_IFACE="com.lce.VoipUtility.Manager"

# Accounts (from environment.json)
CALLER=ext6010          # short-lived `call`/`register` caller
CALLEE=ext6011          # `receive` callee
DAEMON_ACCT=ext6006     # long-lived daemon caller (disjoint from callee)
TLS_ACCT=ext6050

PASS=0
FAIL=0
declare -a BG_PIDS=()

# ------------------------------------------------------------------ colours
if [ -t 1 ]; then G=$'\e[32m'; R=$'\e[31m'; Y=$'\e[33m'; B=$'\e[1m'; N=$'\e[0m'
else G=; R=; Y=; B=; N=; fi

log()  { echo "${B}$*${N}"; }
info() { echo "  $*"; }

pass() { PASS=$((PASS+1)); echo "${G}[PASS]${N} $1"; }
fail() { FAIL=$((FAIL+1)); echo "${R}[FAIL]${N} $1 ${2:+-- $2}"; }

# ------------------------------------------------------------- process mgmt
BG_LAST=""
spawn() {   # spawn "logfile" cmd... ; sets BG_LAST and records PID for cleanup
    local logf="$1"; shift
    "$@" >"$logf" 2>&1 &
    BG_LAST=$!
    BG_PIDS+=("$BG_LAST")
}

kill_pid() { [ -n "${1:-}" ] && kill -TERM "$1" 2>/dev/null; }

cleanup() {
    for p in "${BG_PIDS[@]:-}"; do [ -n "$p" ] && kill -TERM "$p" 2>/dev/null; done
    sleep 1
    for p in "${BG_PIDS[@]:-}"; do [ -n "$p" ] && kill -KILL "$p" 2>/dev/null; done
    BG_PIDS=()
}
trap cleanup EXIT

# --------------------------------------------------------------- config gen
gen_configs() {
    mkdir -p "$WORK"
    "$PROJECT_DIR/tests/setup_test_env.sh" >/dev/null 2>&1
    local base=/tmp/voip-util-conf/config.json
    [ -f "$base" ] || { echo "base config not generated"; exit 1; }
    SERVER="$(jq -r '.accounts[0].server' "$base")"

    # Daemon caller: only its own account, so it doesn't grab the callee's.
    jq --arg id "$DAEMON_ACCT" '.accounts |= map(select(.id==$id))' "$base" > "$WORK/daemon.json"
    # CLI config: all accounts (each invocation selects one with -a).
    cp "$base" "$WORK/cli.json"
    # Bad-password caller for the registration negative test.
    jq --arg id "$CALLER" \
       '.accounts |= (map(select(.id==$id)) | map(.password="wrong-password-xyz"))' \
       "$base" > "$WORK/badpass.json"
}

# --------------------------------------------------------------- PBX checks
require_pbx() {
    ping -c1 -W2 "$SERVER" >/dev/null 2>&1 || { echo "PBX $SERVER unreachable"; exit 1; }
    command -v jq   >/dev/null || { echo "jq required"; exit 1; }
    command -v busctl >/dev/null || { echo "busctl required"; exit 1; }
    [ -x "$BIN" ] || { echo "binary not built: $BIN"; exit 1; }
}

# ----------------------------------------------------------------- daemon
DAEMON_PID=""
start_daemon() {   # start_daemon <config>
    "$BIN" -c "$1" daemon --session >"$WORK/daemon.log" 2>&1 &
    DAEMON_PID=$!
    BG_PIDS+=("$DAEMON_PID")
    for _ in $(seq 1 20); do
        busctl --user list 2>/dev/null | grep -q "$DBUS_NAME" && { sleep 1; return 0; }
        sleep 0.5
    done
    echo "daemon failed to acquire $DBUS_NAME"; return 1
}
stop_daemon() {
    [ -n "$DAEMON_PID" ] && kill -TERM "$DAEMON_PID" 2>/dev/null
    sleep 2
    DAEMON_PID=""
}
bctl() { busctl --user call "$DBUS_NAME" "$DBUS_OBJ" "$DBUS_IFACE" "$@" 2>/dev/null; }

start_monitor() {  # start_monitor <logfile>
    busctl --user monitor "$DBUS_NAME" >"$1" 2>&1 &
    MON_PID=$!
    BG_PIDS+=("$MON_PID")
    sleep 1
}
stop_monitor() { [ -n "${MON_PID:-}" ] && kill -TERM "$MON_PID" 2>/dev/null; sleep 1; }

# Count a signal member in a monitor log (grep -c already prints 0 if none).
count_signal() { grep -c "Member=$1" "$2" 2>/dev/null; true; }

# ---------------------------------------------------- peer-to-peer (no PBX)
# Two local (no-registrar) instances calling each other directly on localhost,
# so codec negotiation happens end-to-end with no Asterisk transcoding.
P2P_PORT_A=5082
P2P_PORT_B=5080
P2P_EXIT=""
P2P_CODEC=""

gen_p2p_configs() {
    mkdir -p "$WORK"
    cat > "$WORK/p2p_a.json" <<'EOF'
{ "accounts": [ { "id":"pa","username":"pa","server":"127.0.0.1","transport":"udp","register":false,"enabled":true } ] }
EOF
    cat > "$WORK/p2p_b.json" <<'EOF'
{ "accounts": [ { "id":"pb","username":"pb","server":"127.0.0.1","transport":"udp","register":false,"enabled":true } ] }
EOF
}

# p2p_call <caller_codecs> <callee_codecs> ; sets P2P_EXIT and P2P_CODEC.
p2p_call() {
    "$BIN" -c "$WORK/p2p_b.json" --sip-port "$P2P_PORT_B" --codecs "$2" \
        receive -a pb --auto-answer --hangup-after 5 >"$WORK/p2p_callee.log" 2>&1 &
    local cpid=$!; BG_PIDS+=("$cpid")
    sleep 2
    "$BIN" -c "$WORK/p2p_a.json" --sip-port "$P2P_PORT_A" --codecs "$1" \
        call -a pa -u "sip:pb@127.0.0.1:$P2P_PORT_B" --hangup-after 2 -t 8 \
        >"$WORK/p2p_caller.log" 2>&1
    P2P_EXIT=$?
    kill_pid "$cpid"; sleep 1
    P2P_CODEC=$(grep -oE 'negotiated codec: [^ ]+' "$WORK/p2p_caller.log" | head -1 | sed 's/negotiated codec: //')
}

# Concatenate DtmfReceived digit payloads (the first string of each signal).
dtmf_digits() {
    awk '/Member=DtmfReceived/ { want = 1; next }
         want && match($0, /STRING "[^"]*"/) {
             printf "%s", substr($0, RSTART + 8, RLENGTH - 9); want = 0 }' "$1" 2>/dev/null
}

# p2p_dtmf <callee_flags> <caller_flags> <digits> ; the callee sends <digits> after
# answering. Sets P2P_EXIT and P2P_DTMF to "digit:method ..." the caller received.
P2P_DTMF=""
p2p_dtmf() {
    # shellcheck disable=SC2086
    "$BIN" -c "$WORK/p2p_b.json" --sip-port "$P2P_PORT_B" $1 \
        receive -a pb --auto-answer -d "$3" --hangup-after 8 >"$WORK/p2p_callee.log" 2>&1 &
    local cpid=$!; BG_PIDS+=("$cpid")
    sleep 2
    # shellcheck disable=SC2086
    "$BIN" -c "$WORK/p2p_a.json" --sip-port "$P2P_PORT_A" -j $2 \
        call -a pa -u "sip:pb@127.0.0.1:$P2P_PORT_B" --hangup-after 5 -t 10 \
        >"$WORK/p2p_caller.log" 2>&1
    P2P_EXIT=$?
    kill_pid "$cpid"; sleep 1
    P2P_DTMF=$(grep '"call_result"' "$WORK/p2p_caller.log" | tail -1 \
        | jq -r '[.dtmf_events[]? | "\(.digit):\(.method)"] | join(" ")')
}
