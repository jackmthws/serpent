# On-device stock-partition verification for stage1 and stage2 (shell).
#
# Manifest: <set> <image-name> <size> <sha256> (src/stage2/stock_hashes.txt).
# <size> is that set's local .img byte length (a few logical images differ in
# size between builds). Verification follows the OTA layout:
#   - Static (/dev/block/by-name/<name><slot>): if the eMMC partition is exactly
#     <size> bytes, hash the whole device; otherwise hash only the first <size>
#     bytes with head -c (OTA writes just the image length).
#   - Dynamic (/dev/block/mapper/<name><slot>): only the active slot is mapped
#     after a Virtual A/B merge; its dm device matches the image size of the
#     build on that slot, so sha256sum hashes the whole device.
#
# verify_stock <mode> <manifest>
#   mode=full     stage1 (Android): static for BOTH slots + dynamic for active.
#   mode=physical stage2 (recovery): static for BOTH slots only.
#
# A slot passes only if every checked partition matches the SAME stock set;
# the two slots may match different sets (e.g. 34_user on _a, 37_user on _b).
# Writes the result to ${WORK_DIR}/stock_result.

STOCK_LOGICAL="system vendor product odm system_ext system_dlkm vendor_dlkm"

stock_is_logical() {
    case " $STOCK_LOGICAL " in
        *" $1 "*) return 0 ;;
    esac
    return 1
}

stock_manifest_sha() {
    sha256sum "$1" | cut -d' ' -f1
}

# Hash <dev> over its first <size> bytes; cache by dev|size in $STOCK_CACHE.
stock_hash_dev() {
    local dev="$1" size="$2" key k v hash devsize
    key="${dev}|${size}"
    while read -r k v; do
        if [ "$k" = "$key" ]; then
            printf '%s\n' "$v"
            return 0
        fi
    done < "$STOCK_CACHE"
    devsize=$(blockdev --getsize64 "$dev") || return 1
    if [ "$devsize" = "$size" ]; then
        hash=$(sha256sum "$dev" | cut -d' ' -f1)
    else
        hash=$(head -c "$size" "$dev" | sha256sum | cut -d' ' -f1)
    fi
    printf '%s %s\n' "$key" "$hash" >> "$STOCK_CACHE"
    printf '%s\n' "$hash"
}

verify_stock() {
    local mode="$1" manifest="$2"
    local cur other slot set name dev size want got ok matched

    [ -f "$manifest" ] || {
        log_error "Stock manifest missing: $manifest"
        return 1
    }
    [ -n "$WORK_DIR" ] || {
        log_error "WORK_DIR unset; cannot verify stock partitions"
        return 1
    }
    cur="$SLOT"
    if [ "$cur" = "_a" ]; then other="_b"; else other="_a"; fi
    STOCK_CACHE="${WORK_DIR}/stock_cache"
    : > "$STOCK_CACHE"
    : > "${WORK_DIR}/stock_result"
    log_info "Verifying stock hashes (${mode}) against ${manifest}"

    for slot in "$cur" "$other"; do
        matched=""
        for set in $(cut -d' ' -f1 "$manifest" | sort -u); do
            ok=1
            while read -r s name size want; do
                [ "$s" = "$set" ] || continue
                if stock_is_logical "$name"; then
                    [ "$mode" = "full" ] && [ "$slot" = "$cur" ] || continue
                    dev="/dev/block/mapper/${name}${slot}"
                else
                    dev="/dev/block/by-name/${name}${slot}"
                fi
                if [ ! -e "$dev" ]; then
                    log_error "Missing device ${dev} for ${name}${slot}"
                    return 1
                fi
                got=$(stock_hash_dev "$dev" "$size") || {
                    log_error "Failed to hash ${dev}"
                    return 1
                }
                if [ "$got" != "$want" ]; then
                    ok=0
                    break
                fi
            done < "$manifest"
            if [ "$ok" -eq 1 ]; then
                matched="$set"
                break
            fi
        done
        if [ -z "$matched" ]; then
            log_error "Slot ${slot} does not match any known-stock set"
            return 1
        fi
        log_info "Slot ${slot} matches stock set ${matched}"
        printf 'slot %s set %s\n' "$slot" "$matched" >> "${WORK_DIR}/stock_result"
    done

    printf 'manifest %s\n' "$(stock_manifest_sha "$manifest")" >> "${WORK_DIR}/stock_result"
    return 0
}
