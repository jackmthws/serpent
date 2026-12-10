LOG_LEVEL="${LOG_LEVEL:-INFO}"
TRAILER_MAGIC="SERPENT1"
TRAILER_BYTES=512

_log_priority() {
    case "$1" in
        DEBUG) echo 0 ;;
        INFO)  echo 1 ;;
        WARN)  echo 2 ;;
        ERROR) echo 3 ;;
        *)     echo 1 ;;
    esac
}

_use_color() {
    if [ "${SERPENT_COLOR:-}" = "1" ]; then
        return 0
    fi
    if [ "${SERPENT_COLOR:-}" = "0" ] || [ -n "${NO_COLOR:-}" ] || [ "${SERPENT_IN_RECOVERY:-0}" = "1" ]; then
        return 1
    fi
    [ -t 2 ]
}

log() {
    local level="$1"
    shift

    local msg_priority min_priority
    msg_priority=$(_log_priority "$level")
    min_priority=$(_log_priority "$LOG_LEVEL")

    if [ "$msg_priority" -lt "$min_priority" ]; then
        return 0
    fi

    local ts
    ts=$(date '+%Y-%m-%d %H:%M:%S')

    if _use_color; then
        local color
        case "$level" in
            DEBUG) color='36' ;;
            INFO)  color='32' ;;
            WARN)  color='33' ;;
            ERROR) color='1;31' ;;
            *)     color='0' ;;
        esac
        printf '\033[2m[%s]\033[0m \033[%sm[%s]\033[0m %s\n' "$ts" "$color" "$level" "$*" >&2
    else
        printf '[%s] [%s] %s\n' "$ts" "$level" "$*" >&2
    fi
}

log_debug() { log DEBUG "$@"; }
log_info()  { log INFO "$@"; }
log_warn()  { log WARN "$@"; }
log_error() { log ERROR "$@"; }

print_banner() {
    local ver=""
    if [ -n "${SERPENT_DIR:-}" ] && [ -r "${SERPENT_DIR}/VERSION" ]; then
        ver=$(tr -d ' \t\r\n' < "${SERPENT_DIR}/VERSION")
    fi

    if _use_color; then
        printf '\033[1;32m' >&2
    fi
    cat >&2 <<'EOF'

  ____  _____ ____  ____  _____ _   _ _____
 / ___|| ____|  _ \|  _ \| ____| \ | |_   _|
 \___ \|  _| | |_) | |_) |  _| |  \| | | |
  ___) | |___|  _ <|  __/| |___| |\  | | |
 |____/|_____|_| \_\_|   |_____|_| \_| |_|
EOF
    if [ -n "$ver" ]; then
        if _use_color; then
            printf '\033[0m\033[2m  v%s — onn. 8 Core Bootloader Tool\033[0m\n\n' "$ver" >&2
        else
            printf '  v%s — onn. 8 Core Bootloader Tool\n\n' "$ver" >&2
        fi
    else
        if _use_color; then
            printf '\033[0m\n' >&2
        else
            printf '\n' >&2
        fi
    fi
}

require_root() {
    if [ "$(id -u)" -ne 0 ]; then
        log_error "Must be run as root"
        exit 1
    fi
}

cleanup_work_dir() {
    if [ "${KEEP_WORK_DIR:-0}" = "1" ]; then
        log_debug "Keeping work directory: ${WORK_DIR}"
        return 0
    fi
    if [ -n "$WORK_DIR" ] && [ -d "$WORK_DIR" ]; then
        rm -rf "$WORK_DIR"
        log_debug "Cleaned up work directory: ${WORK_DIR}"
    fi
}

init_common() {
    require_root

    if [ "${SERPENT_IN_RECOVERY:-0}" = "1" ] || [ -x /system/bin/recovery ]; then
        WORK_DIR=$(mktemp -d /tmp/serpent.XXXXXX)
    elif [ -d /data/local/tmp ]; then
        WORK_DIR=$(mktemp -d /data/local/tmp/serpent.XXXXXX)
    else
        WORK_DIR=$(mktemp -d)
    fi
    trap cleanup_work_dir EXIT
    log_debug "Created work directory: ${WORK_DIR}"

    SLOT=$(getprop ro.boot.slot_suffix)
    case "$SLOT" in
        _a|_b) ;;
        *)
            log_error "Invalid or unset slot suffix: '${SLOT}'"
            exit 1
            ;;
    esac
    RECOVERY_DEV="/dev/block/by-name/recovery${SLOT}"
    KEYMASTER_DEV="/dev/block/by-name/keymaster${SLOT}"
    log_info "SLOT: ${SLOT} (${RECOVERY_DEV})"
}
