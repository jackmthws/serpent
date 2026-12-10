#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
PAYLOAD="${SCRIPT_DIR}/serpent.sh"
REMOTE="/data/local/tmp/serpent.sh"

usage() {
    cat >&2 <<'EOF'
Usage: ./serpent-adb.sh [unlock|lock]

Pushes serpent.sh to a rooted Android device over ADB and runs stage 1.
  unlock    Unlock the bootloader (default)
  lock      Re-lock the bootloader (requires stock partitions)

Optional environment variables forwarded to the device:
  SERPENT_FORCE=1         Bypass lock-state and battery preflight checks
  SERPENT_MIN_BATTERY=20  Minimum battery percentage required
  LOG_LEVEL=DEBUG|INFO|WARN|ERROR
EOF
}

ACTION="unlock"
if [ "$#" -eq 1 ]; then
    case "$1" in
        -h|--help) usage; exit 0 ;;
        unlock|lock) ACTION="$1" ;;
        *) echo "Unknown argument: $1" >&2; usage; exit 2 ;;
    esac
elif [ "$#" -gt 1 ]; then
    echo "Too many arguments" >&2
    usage
    exit 2
fi

if [ ! -f "$PAYLOAD" ]; then
    echo "Error: serpent.sh not found next to this script (${PAYLOAD})" >&2
    exit 1
fi

if ! command -v adb >/dev/null 2>&1; then
    echo "Error: 'adb' not found in PATH. Install Android Platform Tools first." >&2
    exit 1
fi

state=$(adb get-state 2>&1) || {
    echo "Error: no Android device ready over ADB (${state})." >&2
    echo "Enable USB Debugging, connect the tablet, and authorize this computer." >&2
    exit 1
}
if [ "$state" != "device" ]; then
    echo "Error: device is in '${state}' mode; boot into Android first." >&2
    exit 1
fi

if ! adb shell "su -c id" 2>/dev/null | grep -q 'uid=0'; then
    echo "Error: root access via 'su' failed. Ensure the device is rooted and grant root to ADB shell." >&2
    exit 1
fi

cleanup_remote() {
    adb shell "rm -f ${REMOTE}" >/dev/null 2>&1 || true
}
trap cleanup_remote EXIT

echo "Pushing serpent.sh to device..."
adb push "$PAYLOAD" "$REMOTE" >/dev/null

env_prefix=""
[ -n "${SERPENT_FORCE:-}" ] && env_prefix="${env_prefix}SERPENT_FORCE=${SERPENT_FORCE} "
[ -n "${SERPENT_MIN_BATTERY:-}" ] && env_prefix="${env_prefix}SERPENT_MIN_BATTERY=${SERPENT_MIN_BATTERY} "
[ -n "${LOG_LEVEL:-}" ] && env_prefix="${env_prefix}LOG_LEVEL=${LOG_LEVEL} "

echo "Running serpent (${ACTION}) on device..."
adb shell "su -c '${env_prefix}sh ${REMOTE} ${ACTION}'"
