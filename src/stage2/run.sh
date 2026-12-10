#!/system/bin/sh
set -e

STAGE2_DIR="$(cd "$(dirname "$0")" && pwd)"
SERPENT_DIR="$(cd "${STAGE2_DIR}/.." && pwd)"
PATH="${STAGE2_DIR}/bin:${PATH}"

. "${SERPENT_DIR}/common.sh"

if [ "${SERPENT_IN_RECOVERY:-0}" != "1" ] && [ ! -x /system/bin/recovery ]; then
    log_error "stage2 must only run inside recovery"
    exit 1
fi

init_common

BACKUP_DIR="${SERPENT_BACKUP_DIR:-${SERPENT_DIR}/backup}"
. "${STAGE2_DIR}/qseecomd.sh"
. "${STAGE2_DIR}/restore.sh"
. "${STAGE2_DIR}/ui.sh"
. "${STAGE2_DIR}/verify_stock.sh"

trap 'stop_qseecomd; cleanup_work_dir' EXIT

verify_backup

# Restore immediately: bootstrap.sh already extracted the whole tail payload
# (scripts, binaries, deps, backup) into /tmp/serpent-stage, so nothing in
# stage2 runs from the recovery partition or depends on the patched GPT.
#
# Clear BCB right after restoring the stock GPT and BEFORE restoring recovery:
# if power is lost during the ~2s recovery write (or if the user force-reboots
# during the UI), ABL boots Android normally instead of looping on a half-
# written recovery under stock AVB. If power is lost before restore_gpt, both
# zbmeta_a and boot-recovery are still intact so the next boot retries stage2.
restore_gpt
bcb --clear || log_warn "Failed to clear the bootloader control block"
restore_recovery

ACTION=$(cat "${STAGE2_DIR}/action" 2>/dev/null || echo unlock)
case "$ACTION" in
    unlock|lock) ;;
    *) log_error "Invalid action in ${STAGE2_DIR}/action: ${ACTION}"; exit 1 ;;
esac
log_info "Stage 2 action: ${ACTION}"

STATE_FILE="${WORK_DIR}/devinfo.state"
CONFIRMED=0
DONE=0
ERROR_UI_SHOWN=0
action_rc=0

# Locking is only allowed on a fully stock device. Stage1 (Android, where the
# active slot's dynamic partitions are mapped) verified logical + physical
# partitions and put a token in the payload; here we re-check the static
# partitions in recovery and validate that token against our own manifest.
stock_gate_ok() {
    local manifest="${STAGE2_DIR}/stock_hashes.txt"
    local token="${STAGE2_DIR}/stock_verified"
    local want

    verify_stock physical "$manifest" || return 1
    want="full $(stock_manifest_sha "$manifest")"
    if [ "$(cat "$token" 2>/dev/null)" != "$want" ]; then
        log_error "Missing or stale stage1 stock verification token"
        return 1
    fi
    log_info "Stage 1 full stock verification token accepted"
    return 0
}

if [ "$ACTION" = "lock" ]; then
    if ! stock_gate_ok; then
        action_rc=1
        ERROR_UI_SHOWN=1
        log_info "Showing failed partition verification UI"
        show_verify_failed || log_warn "Verify-failed UI failed (rc=$?)"
    fi
fi

# qseecomd is started once. Its 12 listeners idle while the UI waits:
# devinfotool closes /dev/qseecom and unloads the keymaster TA when it exits.
if [ "$action_rc" -eq 0 ]; then
    if start_qseecomd; then
        log_info "Reading DeviceInfo from ${KEYMASTER_DEV}"
        if devinfotool "$KEYMASTER_DEV" > "$STATE_FILE"; then
            log_info "Prompting for ${ACTION} confirmation"
            ui_rc=0
            if [ "$ACTION" = "unlock" ]; then
                prompt_unlock "$STATE_FILE" || ui_rc=$?
            else
                prompt_lock "$STATE_FILE" || ui_rc=$?
            fi
            if [ "$ui_rc" -eq 0 ]; then
                CONFIRMED=1
            elif [ "$ui_rc" -eq 2 ]; then
                log_error "Confirmation UI failed (${ACTION})"
                ERROR_UI_SHOWN=1
                action_rc=1
            else
                log_warn "${ACTION} cancelled (rc=${ui_rc}); DeviceInfo unchanged"
            fi
        else
            log_error "Failed to read DeviceInfo from ${KEYMASTER_DEV}"
            action_rc=1
        fi

        if [ "$action_rc" -eq 0 ] && [ "$CONFIRMED" -eq 1 ]; then
            log_info "Writing ${ACTION}ed DeviceInfo to ${KEYMASTER_DEV}"
            if devinfotool "$KEYMASTER_DEV" "--${ACTION}"; then
                DONE=1
            else
                action_rc=$?
            fi
        fi
    else
        action_rc=1
    fi
fi
stop_qseecomd

if [ "$action_rc" -ne 0 ] && [ "$ERROR_UI_SHOWN" -eq 0 ]; then
    log_info "Showing stage 2 error UI"
    show_error || log_warn "Error UI failed (rc=$?)"
fi

# Diagnostic hold: enabled by building with SERPENT_HOLD=1 ./build.sh (or
# ./build.sh --hold). Keeps ADB-only recovery alive instead of wiping/rebooting
# so /tmp/serpent-bootstrap.log and device state can be inspected.
if [ -f "${STAGE2_DIR}/hold" ]; then
    log_info "HOLD: skipping wipe/reboot; staying in recovery for inspection"
    log_info "HOLD: stage2 log is /tmp/serpent-bootstrap.log"
    exit "$action_rc"
fi

if [ "$action_rc" -ne 0 ]; then
    log_error "Stage 2 action failed (rc=${action_rc})"
else
    log_info "Stage 2 complete"
fi

if [ "$action_rc" -eq 0 ] && [ "$DONE" -eq 1 ]; then
    # Changing the unlock state invalidates the FBE/metadata keys, so data must
    # be erased before Android can boot again. Hand off to stock recovery's
    # --wipe_data path in this boot: it reformats /data, /cache and /metadata,
    # clears the BCB and reboots, with no extra prompt. get_args() writes the
    # args back to the BCB so the operation is restartable if interrupted.
    local_reason="serpent_${ACTION}"
    log_info "Wiping data via recovery --wipe_data (reason=${local_reason})"
    stop_qseecomd
    cleanup_work_dir
    exec /system/bin/recovery --wipe_data --reason="$local_reason"
fi

log_info "Rebooting"
reboot

exit "$action_rc"
