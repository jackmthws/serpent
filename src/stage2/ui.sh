RECOVERY_UI_TIMEOUT="${SERPENT_UI_TIMEOUT:-120}"

# Stage 1 disables the recovery service in the patched init.rc, so this boot
# is ADB-only: no stock recovery UI owns /dev/dri/card0 and there is nothing to
# stop or restart around serpent_ui.
#
# Returns 0 when the user confirmed, 1 on cancel/timeout, 2 on UI error.
prompt_unlock() {
    local state_file="$1" ui_rc=0

    serpent_ui --mode unlock --state "$state_file" --timeout "$RECOVERY_UI_TIMEOUT" || ui_rc=$?
    return "$ui_rc"
}

# Returns 0 when the user confirmed, 1 on cancel/timeout, 2 on UI error.
prompt_lock() {
    local state_file="$1" ui_rc=0

    serpent_ui --mode lock --state "$state_file" --timeout "$RECOVERY_UI_TIMEOUT" || ui_rc=$?
    return "$ui_rc"
}

# Informational notice shown when stock partition verification fails before lock.
# Returns 0 on dismiss/timeout, 2 on UI error.
show_verify_failed() {
    local ui_rc=0

    serpent_ui --mode verify-failed --timeout "$RECOVERY_UI_TIMEOUT" || ui_rc=$?
    return "$ui_rc"
}

# Generic error notice shown when qseecomd/devinfotool fails in stage2.
# Returns 0 on dismiss/timeout, 2 on UI error.
show_error() {
    local ui_rc=0

    serpent_ui --mode error --timeout "$RECOVERY_UI_TIMEOUT" || ui_rc=$?
    return "$ui_rc"
}
