QSEECOM_DEPS="${STAGE2_DIR}/deps"
QSEECOMD_LOG="/tmp/qseecomd.log"
QSEECOMD_PID=""

setup_qseecom_env() {
    local i=0
    while [ "$i" -lt 15 ]; do
        if [ -c /dev/qseecom ] && [ -c /dev/mmcblk0rpmb ]; then
            break
        fi
        sleep 1
        i=$((i + 1))
    done

    if [ ! -c /dev/qseecom ] || [ ! -c /dev/mmcblk0rpmb ]; then
        log_error "Missing QSEECom/RPMB device nodes (/dev/qseecom, /dev/mmcblk0rpmb)"
        return 1
    fi

    chmod 666 /dev/qseecom /dev/mmcblk0rpmb
    chmod 666 /dev/smcinvoke 2>/dev/null || true
    chmod 666 /dev/dma_heap/* 2>/dev/null || true

    chmod a+rx "$SERPENT_DIR" "$STAGE2_DIR"
    chmod -R a+rX "$QSEECOM_DEPS" "${STAGE2_DIR}/lib"

    mkdir -p /apex
    chmod 755 /apex
    rm -rf /apex/com.android.runtime /apex/com.android.i18n
    ln -s "${QSEECOM_DEPS}/apex/com.android.runtime" /apex/com.android.runtime
    ln -s "${QSEECOM_DEPS}/apex/com.android.i18n" /apex/com.android.i18n

    log_info "Prepared QSEECom runtime environment"
}

start_qseecomd() {
    setup_qseecom_env || return 1

    local ld_path="${QSEECOM_DEPS}/overrides:${QSEECOM_DEPS}/vendor/lib64:${QSEECOM_DEPS}/system/lib64:${QSEECOM_DEPS}/apex/com.android.i18n/lib64:${QSEECOM_DEPS}/apex/com.android.runtime/lib64/bionic"
    local linker="${QSEECOM_DEPS}/apex/com.android.runtime/bin/linker64"
    local daemon="${QSEECOM_DEPS}/vendor/bin/qseecomd"
    local logshim="${STAGE2_DIR}/lib/logshim.so"

    : > "$QSEECOMD_LOG"
    LD_LIBRARY_PATH="$ld_path" LD_PRELOAD="$logshim" "$linker" "$daemon" >"$QSEECOMD_LOG" 2>&1 &
    QSEECOMD_PID=$!

    local i=0 threads registered
    while [ "$i" -lt 15 ]; do
        if ! kill -0 "$QSEECOMD_PID" 2>/dev/null; then
            log_error "qseecomd exited unexpectedly; see ${QSEECOMD_LOG}"
            QSEECOMD_PID=""
            return 1
        fi

        threads=$(sed -n 's/^Threads:[[:space:]]*//p' "/proc/${QSEECOMD_PID}/status" 2>/dev/null)
        registered=$(getprop vendor.sys.listeners.registered 2>/dev/null || true)

        if [ "${threads:-0}" -ge 12 ] && { [ "$registered" = "true" ] || grep -q "QSEECOM DAEMON RUNNING" "$QSEECOMD_LOG"; }; then
            if ! grep -q "Listener ID = 8192" "$QSEECOMD_LOG"; then
                log_error "qseecomd started without RPMB listener (ID 8192); see ${QSEECOMD_LOG}"
                return 1
            fi
            log_info "qseecomd running (pid=${QSEECOMD_PID}, threads=${threads}, listeners_registered=${registered})"
            return 0
        fi

        sleep 1
        i=$((i + 1))
    done

    log_error "Timed out waiting for qseecomd listeners (pid=${QSEECOMD_PID}, threads=${threads:-0}); see ${QSEECOMD_LOG}"
    return 1
}

stop_qseecomd() {
    if [ -n "$QSEECOMD_PID" ] && kill -0 "$QSEECOMD_PID" 2>/dev/null; then
        kill "$QSEECOMD_PID" 2>/dev/null || true
        local i=0
        while [ "$i" -lt 3 ] && kill -0 "$QSEECOMD_PID" 2>/dev/null; do
            sleep 1
            i=$((i + 1))
        done
        if kill -0 "$QSEECOMD_PID" 2>/dev/null; then
            kill -9 "$QSEECOMD_PID" 2>/dev/null || true
        fi
        wait "$QSEECOMD_PID" 2>/dev/null || true
        log_info "Stopped qseecomd (pid=${QSEECOMD_PID})"
    fi
    QSEECOMD_PID=""
}
