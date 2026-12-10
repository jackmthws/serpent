verify_backup() {
    if [ ! -f "${BACKUP_DIR}/sha256sums.txt" ]; then
        log_error "Missing backup checksums: ${BACKUP_DIR}/sha256sums.txt"
        return 1
    fi

    (cd "$BACKUP_DIR" && sha256sum -c sha256sums.txt) || {
        log_error "Backup checksum verification failed"
        return 1
    }

    log_info "Verified backup checksums in ${BACKUP_DIR}"
}

restore_gpt() {
    local dev="/dev/block/mmcblk0"
    local primary="${BACKUP_DIR}/gpt_primary.bin"
    local backup="${BACKUP_DIR}/gpt_backup.bin"
    local total primary_size backup_size

    total=$(blockdev --getsz "$dev") || {
        log_error "Failed to get sector count for ${dev}"
        return 1
    }

    primary_size=$(stat -c %s "$primary")
    backup_size=$(stat -c %s "$backup")
    if [ "$primary_size" -ne 17408 ] || [ "$backup_size" -ne 16896 ]; then
        log_error "Unexpected backup GPT sizes: primary=${primary_size}, backup=${backup_size}"
        return 1
    fi

    local backup_skip=$(( total - 33 ))

    # Ignore INT/TERM in a subshell so a stray signal cannot interrupt dd mid-GPT.
    (
        trap '' INT TERM
        dd if="$backup" of="$dev" bs=512 seek="$backup_skip" count=33 status=none || {
            log_error "Failed to restore backup GPT to ${dev}"
            exit 1
        }
        sync
        blockdev --flushbufs "$dev" 2>/dev/null || true

        dd if="$primary" of="$dev" bs=512 seek=0 count=34 status=none || {
            log_error "Failed to restore primary GPT to ${dev}"
            exit 1
        }
        sync
        blockdev --flushbufs "$dev" 2>/dev/null || true
    ) || return 1

    local exp_p act_p exp_b act_b
    exp_p=$(sha256sum "$primary" | cut -d' ' -f1)
    act_p=$(dd if="$dev" bs=512 skip=0 count=34 status=none | sha256sum | cut -d' ' -f1)
    if [ "$act_p" != "$exp_p" ]; then
        log_error "Primary GPT restore mismatch: expected ${exp_p}, got ${act_p}"
        return 1
    fi

    exp_b=$(sha256sum "$backup" | cut -d' ' -f1)
    act_b=$(dd if="$dev" bs=512 skip="$backup_skip" count=33 status=none | sha256sum | cut -d' ' -f1)
    if [ "$act_b" != "$exp_b" ]; then
        log_error "Backup GPT restore mismatch: expected ${exp_b}, got ${act_b}"
        return 1
    fi

    # The recovery kernel booted with the patched GPT (vbmeta_a -> zbmeta_a),
    # so ueventd created by-name/zbmeta_a. Rename the symlinks back now that
    # the stock GPT is restored so later steps (e.g. verify_stock) see vbmeta_a.
    local d
    for d in /dev/block/by-name /dev/block/bootdevice/by-name; do
        if [ -L "${d}/zbmeta_a" ] && [ ! -e "${d}/vbmeta_a" ]; then
            mv "${d}/zbmeta_a" "${d}/vbmeta_a"
        fi
    done

    log_info "Restored and verified GPT on ${dev}"
}

restore_recovery() {
    local img="${BACKUP_DIR}/recovery${SLOT}.img"

    # Android marks by-name partitions read-only (BLKROSET); clear it so the
    # rollback in stage1 and the restore in stage2 can write recovery.
    blockdev --setrw "$RECOVERY_DEV" || {
        log_error "Failed to make ${RECOVERY_DEV} writable"
        return 1
    }

    dd if="$img" of="$RECOVERY_DEV" bs=4M status=none || {
        log_error "Failed to restore ${img} to ${RECOVERY_DEV}"
        return 1
    }
    sync
    blockdev --flushbufs "$RECOVERY_DEV" 2>/dev/null || true

    local exp act
    exp=$(sha256sum "$img" | cut -d' ' -f1)
    act=$(dd if="$RECOVERY_DEV" bs=4M status=none | sha256sum | cut -d' ' -f1)
    if [ "$act" != "$exp" ]; then
        log_error "Recovery restore mismatch: expected ${exp}, got ${act}"
        return 1
    fi

    log_info "Restored and verified ${img} on ${RECOVERY_DEV}"
}
