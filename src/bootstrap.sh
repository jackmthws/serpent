#!/system/bin/sh
set -e

PATH="/system/bin:/bin:${PATH}"
LOG="/tmp/serpent-bootstrap.log"
exec >>"$LOG" 2>&1

log() {
    printf '[serpent-bootstrap] %s\n' "$*"
}

SLOT=$(getprop ro.boot.slot_suffix)
DEV="/dev/block/by-name/recovery${SLOT}"

i=0
while [ ! -b "$DEV" ] && [ "$i" -lt 30 ]; do
    sleep 1
    i=$((i + 1))
done

if [ ! -b "$DEV" ]; then
    log "Recovery block device not found: $DEV"
    exit 1
fi

TOTAL=$(blockdev --getsz "$DEV")
TRAILER=$(dd if="$DEV" bs=512 skip=$((TOTAL - 1)) count=1 status=none | tr -d '\0')
MAGIC=$(printf '%s\n' "$TRAILER" | sed -n '1p')

if [ "$MAGIC" != "SERPENT1" ]; then
    log "No SERPENT1 trailer found on $DEV"
    exit 1
fi

SIZE=$(printf '%s\n' "$TRAILER" | sed -n 's/^SIZE=//p')
SHA256=$(printf '%s\n' "$TRAILER" | sed -n 's/^SHA256=//p')

if [ -z "$SIZE" ] || [ -z "$SHA256" ]; then
    log "Malformed SERPENT1 trailer"
    exit 1
fi

SECTORS=$(( (SIZE + 511) / 512 ))
SKIP=$(( TOTAL - 1 - SECTORS ))

STAGE="/tmp/serpent-stage"
rm -rf "$STAGE"
mkdir -p "$STAGE"

dd if="$DEV" bs=512 skip="$SKIP" count="$SECTORS" status=none | head -c "$SIZE" > "${STAGE}/payload.tar.gz"

ACTUAL=$(sha256sum "${STAGE}/payload.tar.gz" | cut -d' ' -f1)
if [ "$ACTUAL" != "$SHA256" ]; then
    log "Payload SHA-256 mismatch: expected $SHA256 got $ACTUAL"
    exit 1
fi

tar -xzf "${STAGE}/payload.tar.gz" -C "$STAGE"
rm -f "${STAGE}/payload.tar.gz"

export SERPENT_IN_RECOVERY=1
export SERPENT_BACKUP_DIR="${STAGE}/backup"
log "Launching ${STAGE}/stage2/run.sh"
exec "${STAGE}/stage2/run.sh"
