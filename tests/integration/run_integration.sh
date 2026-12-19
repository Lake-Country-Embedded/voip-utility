#!/bin/bash
#
# Multi-instance self-test integration suite.
#
# Spawns separate voip-utility processes (a `receive` callee, a `call` caller,
# and the D-Bus `daemon` as a controllable/observing caller) that exercise each
# other through the lab Asterisk. Every feature has a positive case (it works)
# and a negative case (a fault is correctly detected).
#
# Usage: tests/integration/run_integration.sh [name ...]
#   with no args, runs all scenarios.

source "$(dirname "${BASH_SOURCE[0]}")/lib.sh"

# ------------------------------------------------------------- scenarios

scn_register() {
    log "== Registration (single instance) =="
    local rc
    # positive: valid credentials register
    "$BIN" -c "$WORK/cli.json" register -a "$CALLER" -t 8 >"$WORK/reg.log" 2>&1; rc=$?
    [ $rc -eq 0 ] && pass "register valid account (positive)" \
                  || fail "register valid account (positive)" "exit $rc"
    sleep 1
    # negative: wrong password must fail
    "$BIN" -c "$WORK/badpass.json" register -a "$CALLER" -t 8 >"$WORK/regbad.log" 2>&1; rc=$?
    [ $rc -ne 0 ] && pass "register wrong password rejected (negative)" \
                  || fail "register wrong password rejected (negative)" "exit 0 (should fail)"
    sleep 1
    # positive: TLS account registers
    "$BIN" -c "$WORK/cli.json" register -a "$TLS_ACCT" -t 8 >"$WORK/regtls.log" 2>&1; rc=$?
    [ $rc -eq 0 ] && pass "register TLS account (positive)" \
                  || fail "register TLS account (positive)" "exit $rc"
    sleep 1
}

scn_connect() {
    log "== Call connectivity (call + receive instances) =="
    # positive: callee auto-answers, caller connects
    local cle
    spawn "$WORK/callee.log" "$BIN" -c "$WORK/cli.json" receive -a "$CALLEE" --auto-answer --hangup-after 6; cle=$BG_LAST
    sleep 3
    "$BIN" -c "$WORK/cli.json" call -a "$CALLER" -u "sip:6011@$SERVER" --hangup-after 2 -t 12 >"$WORK/call.log" 2>&1
    local rc=$?
    [ $rc -eq 0 ] && pass "call connects to answering callee (positive)" \
                  || fail "call connects to answering callee (positive)" "exit $rc"
    kill_pid "$cle"; sleep 2

    # negative: call to a non-existent extension must not connect
    "$BIN" -c "$WORK/cli.json" call -a "$CALLER" -u "sip:9999@$SERVER" -t 10 >"$WORK/callbad.log" 2>&1
    rc=$?
    [ $rc -ne 0 ] && pass "call to unknown extension rejected (negative)" \
                  || fail "call to unknown extension rejected (negative)" "exit 0 (should fail)"
    sleep 2
}

scn_daemon_makecall() {
    log "== Daemon MakeCall validation =="
    start_daemon "$WORK/daemon.json" || { fail "daemon start"; return; }
    # positive: valid account returns a call id >= 0
    local id
    id=$(bctl MakeCall ss "$DAEMON_ACCT" "sip:6011@$SERVER" | awk '{print $2}')
    if [ -n "$id" ] && [ "$id" -ge 0 ] 2>/dev/null; then
        pass "MakeCall with valid account returns id (positive)"
        bctl Hangup ii "$id" 200 >/dev/null
    else
        fail "MakeCall with valid account (positive)" "id='$id'"
    fi
    sleep 2
    # negative: unknown account returns -1
    id=$(bctl MakeCall ss "no_such_account" "sip:6011@$SERVER" | awk '{print $2}')
    [ "$id" = "-1" ] && pass "MakeCall with unknown account rejected (negative)" \
                     || fail "MakeCall unknown account (negative)" "id='$id'"
    stop_daemon
}

scn_dtmf() {
    log "== DTMF transmission (daemon caller observes receive callee) =="
    start_daemon "$WORK/daemon.json" || { fail "daemon start"; return; }

    # positive: callee sends DTMF after answering; caller must receive it
    local cle id
    spawn "$WORK/callee.log" "$BIN" -c "$WORK/cli.json" receive -a "$CALLEE" --auto-answer -d "1234#" --hangup-after 9; cle=$BG_LAST
    sleep 3
    start_monitor "$WORK/sig_dtmf.log"
    id=$(bctl MakeCall ss "$DAEMON_ACCT" "sip:6011@$SERVER" | awk '{print $2}')
    sleep 7
    stop_monitor
    bctl Hangup ii "$id" 200 >/dev/null 2>&1
    kill_pid "$cle"; sleep 2
    local digits; digits=$(dtmf_digits "$WORK/sig_dtmf.log")
    [ "$digits" = "1234#" ] && pass "DTMF digits received correctly (positive)" \
                            || fail "DTMF received (positive)" "got '$digits' expected '1234#'"

    # negative: callee sends no DTMF; caller must receive none
    spawn "$WORK/callee2.log" "$BIN" -c "$WORK/cli.json" receive -a "$CALLEE" --auto-answer --hangup-after 6; cle=$BG_LAST
    sleep 3
    start_monitor "$WORK/sig_nodtmf.log"
    id=$(bctl MakeCall ss "$DAEMON_ACCT" "sip:6011@$SERVER" | awk '{print $2}')
    sleep 4
    stop_monitor
    bctl Hangup ii "$id" 200 >/dev/null 2>&1
    kill_pid "$cle"; sleep 2
    digits=$(dtmf_digits "$WORK/sig_nodtmf.log")
    [ -z "$digits" ] && pass "no spurious DTMF when none sent (negative)" \
                     || fail "no spurious DTMF (negative)" "got '$digits'"
    stop_daemon
}

scn_beep() {
    log "== Live beep detection (daemon caller hears receive callee) =="
    start_daemon "$WORK/daemon.json" || { fail "daemon start"; return; }

    # positive: callee plays three beeps; caller must detect 3
    local cle id n
    spawn "$WORK/callee.log" "$BIN" -c "$WORK/cli.json" receive -a "$CALLEE" --auto-answer -p test_audio/three_beeps.wav --hangup-after 9; cle=$BG_LAST
    sleep 3
    start_monitor "$WORK/sig_beep.log"
    id=$(bctl MakeCall ss "$DAEMON_ACCT" "sip:6011@$SERVER" | awk '{print $2}')
    sleep 7
    stop_monitor
    bctl Hangup ii "$id" 200 >/dev/null 2>&1
    kill_pid "$cle"; sleep 2
    n=$(count_signal BeepDetected "$WORK/sig_beep.log")
    [ "$n" = "3" ] && pass "3 beeps detected live over D-Bus (positive)" \
                   || fail "beep detection (positive)" "detected $n expected 3"

    # negative: callee plays silence; caller must detect 0
    spawn "$WORK/callee2.log" "$BIN" -c "$WORK/cli.json" receive -a "$CALLEE" --auto-answer -p test_audio/silence_1sec.wav --hangup-after 7; cle=$BG_LAST
    sleep 3
    start_monitor "$WORK/sig_silence.log"
    id=$(bctl MakeCall ss "$DAEMON_ACCT" "sip:6011@$SERVER" | awk '{print $2}')
    sleep 5
    stop_monitor
    bctl Hangup ii "$id" 200 >/dev/null 2>&1
    kill_pid "$cle"; sleep 2
    n=$(count_signal BeepDetected "$WORK/sig_silence.log")
    [ "$n" = "0" ] && pass "no beeps detected on silence (negative)" \
                   || fail "silence rejection (negative)" "detected $n expected 0"
    stop_daemon
}

scn_stepvocab() {
    log "== Live step vocabulary (step engine, via 'test -f') =="
    local dir="$PROJECT_DIR/tests/integration/steps" cfg="$WORK/cli.json" rc
    declare -A desc=( [dtmf]="expect_dtmf caller->callee" [audio]="expect_audio sustained" \
                      [cadence]="expect_beep cadence" [hangup]="expect_hangup" )
    for t in dtmf audio cadence hangup; do
        timeout 45 "$BIN" -c "$cfg" test -f "$dir/stepvocab_${t}_pos.json" >"$WORK/sv_${t}_pos.log" 2>&1; rc=$?
        [ $rc -eq 0 ] && pass "${desc[$t]} (positive)" \
                      || fail "${desc[$t]} (positive)" "exit $rc; see $WORK/sv_${t}_pos.log"
        sleep 2
        timeout 45 "$BIN" -c "$cfg" test -f "$dir/stepvocab_${t}_neg.json" >"$WORK/sv_${t}_neg.log" 2>&1; rc=$?
        [ $rc -ne 0 ] && pass "${desc[$t]} fault detected (negative)" \
                      || fail "${desc[$t]} (negative)" "test passed but should fail"
        sleep 2
    done
}

scn_codec() {
    log "== Codec negotiation (peer-to-peer, no PBX) =="
    gen_p2p_configs
    # positive: when both offer the same codec, that codec is negotiated
    local pairs=("PCMU/8000/1:PCMU/8000" "PCMA/8000/1:PCMA/8000" \
                 "GSM/8000/1:GSM/8000" "G722/16000/1:G722/16000" "opus/48000/2:opus/48000")
    for p in "${pairs[@]}"; do
        local offer="${p%%:*}" want="${p##*:}"
        p2p_call "$offer" "$offer"
        [ "$P2P_CODEC" = "$want" ] && pass "P2P negotiates ${want} (positive)" \
                                   || fail "P2P codec ${want} (positive)" "got '$P2P_CODEC' exit $P2P_EXIT"
    done
    # positive: with a codec list, the common codec is selected
    p2p_call "PCMU/8000/1,GSM/8000/1,G722/16000/1" "G722/16000/1"
    [ "$P2P_CODEC" = "G722/16000" ] && pass "P2P selects common codec from a list (positive)" \
                                    || fail "P2P common-codec selection (positive)" "got '$P2P_CODEC'"
    # negative: no shared codec -> no media negotiated
    p2p_call "PCMU/8000/1" "GSM/8000/1"
    [ -z "$P2P_CODEC" ] && pass "P2P incompatible codecs -> no media (negative)" \
                        || fail "P2P incompatible codecs (negative)" "negotiated '$P2P_CODEC'"
}

scn_dtmf_methods() {
    log "== DTMF methods (peer-to-peer, no PBX) =="
    gen_p2p_configs
    local want_rtp="1:rfc4733 5:rfc4733 9:rfc4733 #:rfc4733"
    local want_info="1:info 5:info 9:info #:info"
    local want_tone="1:inband 5:inband 9:inband #:inband"
    # positive: each method arrives, tagged with the method it used
    p2p_dtmf "--dtmf-method rfc4733" "" "159#"
    [ "$P2P_DTMF" = "$want_rtp" ] && pass "RFC 4733 digits received (positive)" \
                                  || fail "RFC 4733 digits (positive)" "got '$P2P_DTMF'"
    p2p_dtmf "--dtmf-method info" "" "159#"
    [ "$P2P_DTMF" = "$want_info" ] && pass "SIP INFO digits received (positive)" \
                                   || fail "SIP INFO digits (positive)" "got '$P2P_DTMF'"
    p2p_dtmf "--dtmf-method info --dtmf-info-type dtmf" "" "159#"
    [ "$P2P_DTMF" = "$want_info" ] && pass "SIP INFO application/dtmf received (positive)" \
                                   || fail "SIP INFO application/dtmf (positive)" "got '$P2P_DTMF'"
    p2p_dtmf "--dtmf-method rfc4733" "" "1R2"
    [ "$P2P_DTMF" = "1:rfc4733 R:rfc4733 2:rfc4733" ] && pass "RFC 4733 hook flash received (positive)" \
                                                     || fail "RFC 4733 hook flash (positive)" "got '$P2P_DTMF'"
    p2p_dtmf "--dtmf-method info" "" "1R2"
    [ "$P2P_DTMF" = "1:info R:info 2:info" ] && pass "SIP INFO hook flash received (positive)" \
                                             || fail "SIP INFO hook flash (positive)" "got '$P2P_DTMF'"
    local codec
    for codec in PCMU/8000/1 G722/16000/1 opus/48000/2; do
        p2p_dtmf "--codecs $codec --dtmf-method inband" "--codecs $codec --detect-inband-dtmf" "159#"
        [ "$P2P_DTMF" = "$want_tone" ] && pass "in-band digits detected over ${codec%%/*} (positive)" \
                                       || fail "in-band over ${codec%%/*} (positive)" "got '$P2P_DTMF'"
    done
    # negative: tones are not reported unless detection is on
    p2p_dtmf "--dtmf-method inband" "" "159#"
    [ -z "$P2P_DTMF" ] && pass "in-band tones ignored without detection (negative)" \
                       || fail "in-band without detection (negative)" "got '$P2P_DTMF'"
    # negative: out-of-band digits are not double-reported by the tone detector
    p2p_dtmf "--dtmf-method rfc4733" "--detect-inband-dtmf" "159#"
    [ "$P2P_DTMF" = "$want_rtp" ] && pass "RFC 4733 not double-counted by detector (negative)" \
                                  || fail "RFC 4733 with detector (negative)" "got '$P2P_DTMF'"
}

# ------------------------------------------------------------------ main
ALL=(register connect daemon_makecall dtmf beep stepvocab codec dtmf_methods)

cd "$PROJECT_DIR"    # so relative audio paths (test_audio/*) resolve
gen_configs
require_pbx

log "voip-utility multi-instance integration suite (PBX $SERVER)"
echo

sel=("$@")
[ ${#sel[@]} -eq 0 ] && sel=("${ALL[@]}")
for s in "${sel[@]}"; do
    "scn_$s" || true
    echo
done

echo "------------------------------------------------------------"
echo "${B}Results:${N} ${G}$PASS passed${N}, ${R}$FAIL failed${N}"
[ "$FAIL" -eq 0 ]
