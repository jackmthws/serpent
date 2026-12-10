#!/system/bin/sh
set -e

STAGE1_DIR="$(cd "$(dirname "$0")" && pwd)"
SERPENT_DIR="$(cd "${STAGE1_DIR}/.." && pwd)"
PATH="${STAGE1_DIR}/bin:${PATH}"

. "${SERPENT_DIR}/common.sh"

if [ "${SERPENT_IN_RECOVERY:-0}" = "1" ]; then
    log_error "stage1 must not run inside recovery"
    exit 1
fi

usage() {
    cat >&2 <<'EOF'
Usage: serpent [unlock|lock]

Actions:
  unlock    Unlock the bootloader (default)
  lock      Re-lock the bootloader (requires stock partitions)

Environment:
  SERPENT_ACTION=unlock|lock   Action override (CLI arg takes precedence)
  SERPENT_FORCE=1              Bypass lock-state and battery preflight checks
  SERPENT_MIN_BATTERY=20       Minimum battery percentage required
  LOG_LEVEL=DEBUG|INFO|WARN|ERROR
EOF
}

ACTION="${SERPENT_ACTION:-unlock}"
if [ "$#" -eq 1 ]; then
    case "$1" in
        -h|--help)
            usage
            exit 0
            ;;
        unlock|lock)
            ACTION="$1"
            ;;
        *)
            log_error "Unknown argument: $1"
            usage
            exit 2
            ;;
    esac
elif [ "$#" -gt 1 ]; then
    log_error "Too many arguments"
    usage
    exit 2
fi

case "$ACTION" in
    unlock|lock) ;;
    *) log_error "Invalid SERPENT_ACTION: ${ACTION}"; exit 1 ;;
esac
SERPENT_ACTION="$ACTION"

print_banner

init_common

. "${STAGE1_DIR}/preflight.sh"
. "${STAGE1_DIR}/backup.sh"
. "${STAGE1_DIR}/prepare.sh"
. "${STAGE1_DIR}/flash.sh"
. "${SERPENT_DIR}/stage2/restore.sh"
. "${SERPENT_DIR}/stage2/verify_stock.sh"

# Read-only preflight checks run before installing the rollback trap or writing
# anything, so unsupported devices/builds/partitions fail fast and cleanly.
run_preflight

# Locking is only safe on a fully stock device. Stage1 runs in Android, where
# the active slot's dynamic partitions are mapped, so verify everything here;
# stage2 (recovery) re-checks the static partitions and trusts this token for
# the dynamic ones.
if [ "$ACTION" = "lock" ]; then
    verify_stock full "${SERPENT_DIR}/stage2/stock_hashes.txt" || {
        log_error "Refusing to lock: partitions do not match known-stock hashes"
        exit 1
    }
fi

COMMITTED=0

# Any failure before the final reboot leaves a partially patched device.
# Roll back to the verified backups so there is no state where the GPT is
# modified but the recovery image (or tail payload) is not, and so the
# SERPENT1 trailer guard in backup_recovery() cannot block a retry.
rollback_on_failure() {
    [ "$COMMITTED" -eq 1 ] && return 0

    log_error "Stage 1 failed; rolling back to stock partitions"
    if [ -f "${BACKUP_DIR}/sha256sums.txt" ]; then
        restore_gpt || log_warn "GPT rollback failed"
        "${SERPENT_DIR}/stage2/bin/bcb" --clear || log_warn "BCB rollback failed"
        restore_recovery || log_warn "Recovery rollback failed"
        log_info "Rollback complete; device left in stock state"
    else
        "${SERPENT_DIR}/stage2/bin/bcb" --clear || log_warn "BCB rollback failed"
        log_warn "No complete backup available; cannot roll back"
    fi
    cleanup_work_dir
}
trap rollback_on_failure EXIT
trap 'exit 130' INT
trap 'exit 143' TERM

run_backup
run_prepare
run_flash

cleanup_work_dir
COMMITTED=1
log_info "Rebooting to recovery"
reboot
