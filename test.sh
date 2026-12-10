#!/usr/bin/env bash
set -euo pipefail

ACTION="unlock"
HOLD="${SERPENT_HOLD:-0}"
for arg in "$@"; do
    case "$arg" in
        unlock|lock) ACTION="$arg" ;;
        --hold) HOLD=1 ;;
        -h|--help)
            echo "usage: $0 [unlock|lock] [--hold]" >&2
            exit 0
            ;;
        *)
            echo "usage: $0 [unlock|lock] [--hold]" >&2
            exit 2
            ;;
    esac
done

SERPENT_HOLD="$HOLD" ./build.sh

adb push serpent.sh /data/local/tmp/serpent.sh >/dev/null
adb shell "su -c 'sh /data/local/tmp/serpent.sh ${ACTION}'"
rc=$?
adb shell "rm -f /data/local/tmp/serpent.sh" >/dev/null 2>&1 || true
exit "$rc"
