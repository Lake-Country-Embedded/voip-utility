#!/bin/bash
#
# Example: drive the voip-utility daemon over D-Bus with busctl.
#
# Start the daemon first (session bus):
#   ./build/voip-utility -c /tmp/voip-util-conf/config.json daemon --session &
#
# Then run this script. It places a call, answers the inbound leg, plays a WAV,
# and hangs up, while a background monitor prints the live signals.
#
# Adjust ACCOUNT/URI/WAV for your environment.

set -u
BUS="--user"
NAME="com.lce.VoipUtility"
OBJ="/com/lce/VoipUtility"
IFACE="com.lce.VoipUtility.Manager"
ACCOUNT="${1:-ext6010}"
URI="${2:-sip:6011@192.168.10.10}"
WAV="${3:-test_audio/three_beeps.wav}"

call() { busctl $BUS call "$NAME" "$OBJ" "$IFACE" "$@"; }

echo "# watching signals (Ctrl+C to stop the monitor separately)"
busctl $BUS monitor "$NAME" &
MON=$!
trap 'kill $MON 2>/dev/null' EXIT
sleep 1

echo "# MakeCall $ACCOUNT -> $URI"
CALLER=$(call MakeCall ss "$ACCOUNT" "$URI" | awk '{print $2}')
echo "caller call id = $CALLER"
sleep 2

# Find the inbound leg (state 'incoming') and answer it.
RID=$(call ListCalls | grep -oE '[0-9]+ "incoming"' | grep -oE '^[0-9]+' | head -1)
if [ -n "${RID:-}" ]; then
    echo "# Answer inbound leg $RID"
    call Answer ii "$RID" 200
    sleep 2
    echo "# PlayFile $WAV into leg $RID"
    call PlayFile is "$RID" "$WAV"
    sleep 5
fi

echo "# call properties"
call GetCall i "$CALLER"

echo "# Hangup $CALLER"
call Hangup ii "$CALLER" 200
sleep 1
