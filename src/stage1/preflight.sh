preflight_device_props() {
    local device model board inc

    device=$(getprop ro.product.device)
    model=$(getprop ro.product.model)
    board=$(getprop ro.product.board)
    inc=$(getprop ro.build.version.incremental)

    if [ "$device" != "onn8Core" ] || [ "$model" != "36018340" ] || [ "$board" != "bengal" ]; then
        log_error "Unsupported device: device='${device}' model='${model}' board='${board}' (expected onn8Core / 36018340 / bengal)"
        return 1
    fi

    # Android ro.build.version.incremental values for known-stock builds:
    # 29_user=1766852184, 31_user=1769528376, 34_user=1777009190, 37_user=1784611930
    case "$inc" in
        1766852184|1769528376|1777009190|1784611930) ;;
        *)
            log_error "Unsupported firmware incremental: '${inc}' (known-good: 1766852184, 1769528376, 1777009190, 1784611930)"
            return 1
            ;;
    esac

    log_info "Preflight device props OK (device=${device}, model=${model}, board=${board}, incremental=${inc})"
}

preflight_lock_state() {
    local locked

    if [ "${SERPENT_FORCE:-0}" = "1" ]; then
        log_warn "SERPENT_FORCE=1 set; skipping bootloader lock-state preflight check"
        return 0
    fi

    locked=$(getprop ro.boot.flash.locked)
    case "${ACTION}:${locked}" in
        unlock:0)
            log_error "Bootloader is already unlocked (ro.boot.flash.locked=0); set SERPENT_FORCE=1 to override"
            return 1
            ;;
        lock:1)
            log_error "Bootloader is already locked (ro.boot.flash.locked=1); set SERPENT_FORCE=1 to override"
            return 1
            ;;
        unlock:1|lock:0)
            log_info "Preflight lock state OK (action=${ACTION}, ro.boot.flash.locked=${locked})"
            ;;
        *)
            log_warn "Unexpected ro.boot.flash.locked='${locked}'; continuing"
            ;;
    esac
}

preflight_battery() {
    local min_pct="${SERPENT_MIN_BATTERY:-20}"
    local cap=""

    if [ "${SERPENT_FORCE:-0}" = "1" ]; then
        log_warn "SERPENT_FORCE=1 set; skipping battery preflight check"
        return 0
    fi

    if [ -r /sys/class/power_supply/battery/capacity ]; then
        cap=$(tr -d ' \t\r\n' < /sys/class/power_supply/battery/capacity)
    elif command -v dumpsys >/dev/null 2>&1; then
        cap=$(dumpsys battery 2>/dev/null | sed -n 's/^[[:space:]]*level:[[:space:]]*//p' | head -n 1)
    fi

    case "$cap" in
        ''|*[!0-9]*)
            log_warn "Could not determine battery level (got '${cap}'); continuing"
            return 0
            ;;
    esac

    if [ "$cap" -lt "$min_pct" ]; then
        log_error "Battery level too low: ${cap}% (minimum required: ${min_pct}%; set SERPENT_FORCE=1 to override)"
        return 1
    fi

    log_info "Preflight battery OK (${cap}% >= ${min_pct}%)"
}

preflight_vab_clean() {
    local status

    status=$(SERPENT_CURRENT_SLOT="$SLOT" "${SERPENT_DIR}/stage2/bin/bcb" --merge-status 2>/dev/null) || status="unknown"

    case "$status" in
        none|cancelled|unsupported)
            log_info "Preflight OTA state OK (Virtual A/B MergeStatus=${status})"
            ;;
        snapshotted|merging)
            log_error "Virtual A/B snapshot merge in progress (MergeStatus=${status}); wait for the OTA merge to finish before running serpent"
            return 1
            ;;
        *)
            log_error "Cannot determine Virtual A/B merge status (got '${status}'); refusing to unlock"
            return 1
            ;;
    esac
}

preflight_free_space() {
    local min_kb=409600 avail_kb
    local _fs _tot _used _avail _rest

    avail_kb=$(df -Pk "$WORK_DIR" 2>/dev/null | tail -n 1 | { read -r _fs _tot _used _avail _rest && printf '%s\n' "$_avail"; })
    case "$avail_kb" in
        ''|*[!0-9]*)
            log_warn "Could not determine free space for ${WORK_DIR}; continuing"
            return 0
            ;;
    esac

    if [ "$avail_kb" -lt "$min_kb" ]; then
        log_error "Insufficient free space in ${WORK_DIR}: $((avail_kb / 1024)) MB available (need $((min_kb / 1024)) MB)"
        return 1
    fi

    log_info "Preflight free space OK ($((avail_kb / 1024)) MB available in ${WORK_DIR})"
}

preflight_block_devs() {
    local dev total magic

    if [ -e /dev/block/by-name/zbmeta_a ]; then
        log_error "Found /dev/block/by-name/zbmeta_a; a previous run left a patched GPT on disk"
        return 1
    fi

    for dev in \
        /dev/block/mmcblk0 \
        "$RECOVERY_DEV" \
        "$KEYMASTER_DEV" \
        /dev/block/by-name/misc \
        /dev/block/by-name/vbmeta_a
    do
        if [ ! -b "$dev" ]; then
            log_error "Missing required block device: ${dev}"
            return 1
        fi
    done

    total=$(blockdev --getsz "$RECOVERY_DEV") || {
        log_error "Failed to get sector count for ${RECOVERY_DEV}"
        return 1
    }
    magic=$(dd if="$RECOVERY_DEV" bs="$TRAILER_BYTES" skip=$((total - 1)) count=1 status=none | tr -d '\0' | sed -n '1p')
    if [ "$magic" = "$TRAILER_MAGIC" ]; then
        log_error "${RECOVERY_DEV} already has a ${TRAILER_MAGIC} trailer from an interrupted run"
        return 1
    fi

    log_info "Preflight block devices and GPT state OK"
}

preflight_recovery_hash() {
    local manifest="${SERPENT_DIR}/stage2/stock_hashes.txt"
    local set name size want got matched=""

    if [ ! -f "$manifest" ]; then
        log_error "Stock manifest missing: ${manifest}"
        return 1
    fi

    STOCK_CACHE="${WORK_DIR}/stock_cache"
    : > "$STOCK_CACHE"

    while read -r set name size want; do
        [ "$name" = "recovery" ] || continue
        got=$(stock_hash_dev "$RECOVERY_DEV" "$size") || {
            log_error "Failed to hash ${RECOVERY_DEV}"
            return 1
        }
        if [ "$got" = "$want" ]; then
            matched="$set"
            break
        fi
    done < "$manifest"

    if [ -z "$matched" ]; then
        log_error "${RECOVERY_DEV} does not match any known-good stock recovery hash (got ${got:-unknown})"
        return 1
    fi

    log_info "Preflight recovery hash OK (${RECOVERY_DEV} matches ${matched})"
}

run_preflight() {
    preflight_device_props || return 1
    preflight_lock_state || return 1
    preflight_battery || return 1
    preflight_vab_clean || return 1
    preflight_free_space || return 1
    preflight_block_devs || return 1
    preflight_recovery_hash || return 1
}
