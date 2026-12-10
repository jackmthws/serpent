# Android's init marks the individual by-name partitions read-only with
# BLKROSET (blockdev --getro returns 1 for recovery_b, boot_b, misc...).
# /dev/block/mmcblk0 itself stays RW, which is why GPT writes succeed while
# writes to recovery_b fail with EPERM. Clear the flag before any dd.
make_rw() {
    blockdev --setrw "$1" || {
        log_error "Failed to make ${1} writable"
        return 1
    }
    [ "$(blockdev --getro "$1")" = "0" ] || {
        log_error "${1} is still read-only"
        return 1
    }
}

flash_tail_payload() {
    local payload_sectors=$(( (PAYLOAD_SIZE + 511) / 512 ))

    make_rw "$RECOVERY_DEV" || return 1
    dd if="$PAYLOAD_ARCHIVE" of="$RECOVERY_DEV" bs=512 seek="$PAYLOAD_SKIP_SECTORS" conv=sync status=none || {
        log_error "Failed to write tail payload to ${RECOVERY_DEV}"
        return 1
    }
    sync
    blockdev --flushbufs "$RECOVERY_DEV" 2>/dev/null || true

    local actual_sha
    actual_sha=$(dd if="$RECOVERY_DEV" bs=512 skip="$PAYLOAD_SKIP_SECTORS" count="$payload_sectors" status=none \
        | head -c "$PAYLOAD_SIZE" | sha256sum | cut -d' ' -f1)
    if [ "$actual_sha" != "$PAYLOAD_SHA256" ]; then
        log_error "Tail payload read-back mismatch: expected ${PAYLOAD_SHA256}, got ${actual_sha}"
        return 1
    fi

    make_rw "$RECOVERY_DEV" || return 1
    dd if="$PAYLOAD_TRAILER" of="$RECOVERY_DEV" bs=512 seek="$TRAILER_SKIP_SECTORS" count=1 status=none || {
        log_error "Failed to write trailer to ${RECOVERY_DEV}"
        return 1
    }
    sync
    blockdev --flushbufs "$RECOVERY_DEV" 2>/dev/null || true

    local trailer_expected trailer_actual
    trailer_expected=$(sha256sum "$PAYLOAD_TRAILER" | cut -d' ' -f1)
    trailer_actual=$(dd if="$RECOVERY_DEV" bs=512 skip="$TRAILER_SKIP_SECTORS" count=1 status=none \
        | sha256sum | cut -d' ' -f1)
    if [ "$trailer_actual" != "$trailer_expected" ]; then
        log_error "Trailer read-back mismatch: expected ${trailer_expected}, got ${trailer_actual}"
        return 1
    fi

    log_info "Flashed and verified tail payload + trailer on ${RECOVERY_DEV}"
}

flash_recovery() {
    local rec_bytes rec_pages
    rec_bytes=$(stat -c %s "$RECOVERY_PATCHED")
    rec_pages=$(( rec_bytes / 4096 ))

    make_rw "$RECOVERY_DEV" || return 1
    dd if="$RECOVERY_PATCHED" of="$RECOVERY_DEV" bs=4096 seek=0 status=none || {
        log_error "Failed to flash patched recovery to ${RECOVERY_DEV}"
        return 1
    }
    sync
    blockdev --flushbufs "$RECOVERY_DEV" 2>/dev/null || true

    local actual_sha
    actual_sha=$(dd if="$RECOVERY_DEV" bs=4096 skip=0 count="$rec_pages" status=none \
        | sha256sum | cut -d' ' -f1)
    if [ "$actual_sha" != "$RECOVERY_PATCHED_SHA256" ]; then
        log_error "Patched recovery read-back mismatch: expected ${RECOVERY_PATCHED_SHA256}, got ${actual_sha}"
        return 1
    fi

    log_info "Flashed and verified patched recovery on ${RECOVERY_DEV}"
}

flash_gpt() {
    local dev="/dev/block/mmcblk0"
    local total primary_size backup_size
    make_rw "$dev" || return 1
    total=$(blockdev --getsz "$dev") || {
        log_error "Failed to get sector count for ${dev}"
        return 1
    }

    primary_size=$(stat -c %s "$GPT_PRIMARY_PATCHED")
    backup_size=$(stat -c %s "$GPT_BACKUP_PATCHED")
    if [ "$primary_size" -ne 17408 ] || [ "$backup_size" -ne 16896 ]; then
        log_error "Unexpected GPT sizes: primary=${primary_size}, backup=${backup_size}"
        return 1
    fi

    local backup_skip=$(( total - 33 ))

    # Ignore INT/TERM in a subshell so a stray signal cannot interrupt dd mid-GPT.
    (
        trap '' INT TERM
        dd if="$GPT_BACKUP_PATCHED" of="$dev" bs=512 seek="$backup_skip" count=33 status=none || {
            log_error "Failed to flash backup GPT to ${dev}"
            exit 1
        }
        sync
        blockdev --flushbufs "$dev" 2>/dev/null || true

        dd if="$GPT_PRIMARY_PATCHED" of="$dev" bs=512 seek=0 count=34 status=none || {
            log_error "Failed to flash primary GPT to ${dev}"
            exit 1
        }
        sync
        blockdev --flushbufs "$dev" 2>/dev/null || true
    ) || return 1

    local exp_p act_p exp_b act_b
    exp_p=$(sha256sum "$GPT_PRIMARY_PATCHED" | cut -d' ' -f1)
    act_p=$(dd if="$dev" bs=512 skip=0 count=34 status=none | sha256sum | cut -d' ' -f1)
    if [ "$act_p" != "$exp_p" ]; then
        log_error "Primary GPT read-back mismatch: expected ${exp_p}, got ${act_p}"
        return 1
    fi

    exp_b=$(sha256sum "$GPT_BACKUP_PATCHED" | cut -d' ' -f1)
    act_b=$(dd if="$dev" bs=512 skip="$backup_skip" count=33 status=none | sha256sum | cut -d' ' -f1)
    if [ "$act_b" != "$exp_b" ]; then
        log_error "Backup GPT read-back mismatch: expected ${exp_b}, got ${act_b}"
        return 1
    fi

    log_info "Flashed and verified patched GPT on ${dev}"
}

# "reboot recovery" writes the BCB through Android's init, which fails silently
# because init marked misc read-only. Write the BCB ourselves (bcb clears
# BLKROSET) BEFORE flashing the patched GPT so that once zbmeta_a hits disk,
# misc already directs ABL into patched recovery on the next boot.
flash_bcb() {
    "${SERPENT_DIR}/stage2/bin/bcb" --boot-recovery || {
        log_error "Failed to set boot-recovery in BCB"
        return 1
    }
    log_info "Set boot-recovery in BCB"
}

# Order of writes:
# 1. flash_tail_payload: persists the verified stock backup in the tail of
#    recovery before overwriting sector 0.
# 2. flash_recovery: writes the patched recovery image.
# 3. flash_bcb: sets boot-recovery in misc while rollback is still armed.
# 4. flash_gpt: writes the modified (noavb) GPT LAST — the point of no return.
#    Every earlier failure leaves stock vbmeta_a, so Android still boots and
#    run.sh rolls everything back on failure.
run_flash() {
    flash_tail_payload
    flash_recovery
    flash_bcb
    flash_gpt
}
