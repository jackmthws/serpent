#!/system/bin/sh
set -e

PAYLOAD_SHA256="@@SHA256@@"
PAYLOAD_LINE=@@LINE@@

if [ "${1:-}" != "-h" ] && [ "${1:-}" != "--help" ] && [ "$(id -u)" -ne 0 ]; then
    printf 'serpent: must be run as root (try: su -c "sh %s")\n' "$0" >&2
    exit 1
fi

if [ ! -r "$0" ]; then
    printf 'serpent: cannot read self (%s); invoke with a file path (e.g. sh /data/local/tmp/serpent.sh)\n' "$0" >&2
    exit 1
fi

ACTUAL_SHA=$(tail -n +"$PAYLOAD_LINE" "$0" | sha256sum | cut -d' ' -f1)
if [ "$ACTUAL_SHA" != "$PAYLOAD_SHA256" ]; then
    printf 'serpent: payload checksum mismatch (expected %s, got %s)\n' "$PAYLOAD_SHA256" "$ACTUAL_SHA" >&2
    printf 'serpent: the file may be truncated or corrupted; re-download and try again\n' >&2
    exit 1
fi

if [ -d /data/local/tmp ] && [ -w /data/local/tmp ]; then
    EXTRACT_DIR=$(mktemp -d /data/local/tmp/serpent-run.XXXXXX)
else
    EXTRACT_DIR=$(mktemp -d)
fi

cleanup() {
    rm -rf "$EXTRACT_DIR"
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM

tail -n +"$PAYLOAD_LINE" "$0" | gzip -d | tar -xf - -C "$EXTRACT_DIR"

rc=0
sh "${EXTRACT_DIR}/serpent/stage1/run.sh" "$@" || rc=$?
exit "$rc"
__SERPENT_ARCHIVE__
