#!/bin/bash
# aa-bridge-close -- finish the open trip and the open charge now, then upload every queued record without the usual 4 h merge hold.
#
#   sudo aa-bridge-close
#
# Normally a charge is saved when the cable comes out (or the truck says it is done), a trip when the truck stops for a while, and the uploader holds the
# newest record for hold_s (4 h) in case the next drive or charge continues it. This does all of that now:
#   1. sends "close" to the bridge's control FIFO: the open trip ("ended") and the open charge ("closed", or "complete" at its target) are finished on the
#      next 1 Hz tick, with their last readings. A charge the truck went quiet on ends when it went quiet. If the truck is still charging, a new charge starts.
#   2. runs aa-bridge-upload --now: the same gates as always (telemetry.conf, an allowlisted Wi-Fi, no phone session unless upload_during_session=1), no hold.
# A record that was uploaded is never merged with a later one, so the next drive or charge starts a record of its own.
# Safe to run any time: with nothing open it only uploads. Needs root (the database, the logs and telemetry.conf are root's).
set -u
FIFO=${AA_CONTROL_FIFO:-/run/aa-bridge/control}
LOG=${AA_BRIDGE_LOG:-/var/log/aa-bridge.log}
ULOG=${AA_UPLOAD_LOG:-/var/log/aa-bridge-upload.log}
UPLOAD=${AA_UPLOAD:-/usr/local/bin/aa-bridge-upload}
DB=${AA_DB:-/var/lib/aa-bridge/trips.db}

[ "$(id -u)" = 0 ] || { echo "Run it as root: sudo $0"; exit 1; }

lines() { [ -f "$1" ] && grep -a -c '' "$1" || echo 0; }
newlines() { tail -n +"$(( $2 + 1 ))" "$1" 2>/dev/null; }   # the lines added to $1 since it had $2

# ---- 1. close what is open
if systemctl is-active -q aa-bridge && [ -p "$FIFO" ]; then
    n=$(lines "$LOG")
    if timeout 5 sh -c 'echo close > "$1"' _ "$FIFO"; then
        done=""
        for _ in $(seq 1 30); do                                   # the bridge acts on its next tick (about 1 s); the record is written right after
            sleep 0.5
            if newlines "$LOG" "$n" | grep -a -q '\[Trip\] close requested'; then done=1; sleep 2; break; fi
        done
        if [ -n "$done" ]; then
            newlines "$LOG" "$n" | grep -a -E '\[Trip\] (close requested|finished)' | sed 's/^\[Trip\] /  /'
        else
            echo "  the bridge did not answer the close request within 15 s (it may be starting up): uploading what is already saved"
        fi
    else
        echo "  could not write to $FIFO: uploading what is already saved"
    fi
else
    echo "  aa-bridge is not running: nothing open to close, uploading what is already saved"
fi

# ---- 2. upload
queued() { python3 - "$DB" <<'PY'
import sqlite3, sys
try:
    c = sqlite3.connect("file:%s?mode=ro" % sys.argv[1], uri=True)
    print(c.execute("SELECT count(*) FROM records WHERE up = 0").fetchone()[0])
except Exception:
    print("?")
PY
}
[ -x "$UPLOAD" ] || { echo "  $UPLOAD is not installed"; exit 1; }
before=$(queued); u=$(lines "$ULOG")
"$UPLOAD" --now
after=$(queued)
msg=$(newlines "$ULOG" "$u" | sed 's/^[0-9-]* [0-9:]* //')
if [ "$before" = 0 ]; then echo "  upload: nothing to send"
else echo "  upload: ${msg:-nothing was sent (telemetry not set up, not on an allowed Wi-Fi, or a phone session is running)}"; fi
echo "  records waiting to upload: $before before, $after now"
[ "$after" = 0 ]
