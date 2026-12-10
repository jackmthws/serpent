create_backup_dir() {
    BACKUP_DIR="${WORK_DIR}/backup"
    mkdir -p "$BACKUP_DIR"

    log_debug "Created backup directory: ${BACKUP_DIR}"
}

backup_gpt() {
    create_backup_dir

    local total
    total=$(blockdev --getsz /dev/block/mmcblk0) || {
        log_error "Failed to get sector count for /dev/block/mmcblk0"
        return 1
    }

    dd if=/dev/block/mmcblk0 of="${BACKUP_DIR}/gpt_primary.bin" bs=512 count=34 status=none || return 1
    dd if=/dev/block/mmcblk0 of="${BACKUP_DIR}/gpt_backup.bin" bs=512 skip=$((total - 33)) count=33 status=none || return 1
    sync

    log_info "Backed up GPT to ${BACKUP_DIR}"
}

backup_recovery() {
    create_backup_dir

    local part_name="recovery${SLOT}"
    local total
    total=$(blockdev --getsz "$RECOVERY_DEV") || {
        log_error "Failed to get sector count for ${RECOVERY_DEV}"
        return 1
    }

    local magic
    magic=$(dd if="$RECOVERY_DEV" bs="$TRAILER_BYTES" skip=$((total - 1)) count=1 status=none | tr -d '\0' | sed -n '1p')
    if [ "$magic" = "$TRAILER_MAGIC" ]; then
        log_error "${RECOVERY_DEV} already has a ${TRAILER_MAGIC} trailer; refusing to back up patched recovery as stock"
        log_error "A previous stage1 run was interrupted. Roll back with the stage2 restore functions (or reboot into the patched recovery so stage2 restores), then retry."
        return 1
    fi

    dd if="$RECOVERY_DEV" of="${BACKUP_DIR}/${part_name}.img" bs=4M status=none || return 1
    sync

    log_info "Backed up ${part_name} to ${BACKUP_DIR}/${part_name}.img"
}

generate_checksums() {
    rm -f "${BACKUP_DIR}/sha256sums.txt"
    (cd "$BACKUP_DIR" && sha256sum *) > "${WORK_DIR}/sha256sums.txt" || return 1
    mv "${WORK_DIR}/sha256sums.txt" "${BACKUP_DIR}/sha256sums.txt" || return 1
    sync

    log_info "Generated checksums at ${BACKUP_DIR}/sha256sums.txt"
}

run_backup() {
    backup_gpt
    backup_recovery
    generate_checksums
}
