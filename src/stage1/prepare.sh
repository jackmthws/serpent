unpack_recovery() {
    mkdir -p "$UNPACK_DIR" "$PATCH_DIR"

    (cd "$UNPACK_DIR" && magiskboot unpack "$RECOVERY_ORIG") || {
        log_error "Failed to unpack ${RECOVERY_ORIG}"
        return 1
    }

    magiskboot cpio "${UNPACK_DIR}/ramdisk.cpio" \
        "extract system/etc/init/hw/init.rc ${PATCH_DIR}/init.rc" \
        "extract prop.default ${PATCH_DIR}/prop.default" \
        "extract system/bin/init ${PATCH_DIR}/init" || {
        log_error "Failed to extract target files from ramdisk.cpio"
        return 1
    }

    log_info "Unpacked recovery ramdisk to ${UNPACK_DIR}"
}

patch_adbd() {
    local init_rc="${PATCH_DIR}/init.rc"
    local prop="${PATCH_DIR}/prop.default"

    sed -i '/^service adbd /,/^$/ {
        s/--root_seclabel=u:r:su:s0 //
        s/seclabel u:r:adbd:s0/seclabel u:r:recovery:s0/
    }' "$init_rc"

    grep -q '^service adbd /system/bin/adbd --device_banner=recovery$' "$init_rc" || {
        log_error "Failed to patch adbd service in init.rc"
        return 1
    }
    ! grep -q 'seclabel u:r:adbd:s0' "$init_rc" || {
        log_error "Failed to patch adbd seclabel in init.rc"
        return 1
    }

    # Stock recovery enables ADB from /system/bin/recovery once ro.debuggable=1.
    # Because patch_disable_recovery_ui disables that service, set
    # sys.usb.config=adb directly once init.recovery.qcom.rc has configured the
    # UDC (sys.usb.controller=*).
    cat >> "$init_rc" <<'EOF'

on property:sys.usb.controller=*
    setprop sys.usb.config adb
EOF

    sed -i \
        -e 's/^ro\.secure=1$/ro.secure=0/' \
        -e 's/^ro\.adb\.secure=1$/ro.adb.secure=0/' \
        -e 's/^ro\.debuggable=0$/ro.debuggable=1/' \
        "$prop"
    echo 'service.adb.root=1' >> "$prop"

    grep -q '^ro\.secure=0$' "$prop" && ! grep -q '^ro\.secure=1$' "$prop" || {
        log_error "Failed to patch ro.secure in prop.default"
        return 1
    }
    grep -q '^ro\.adb\.secure=0$' "$prop" && ! grep -q '^ro\.adb\.secure=1$' "$prop" || {
        log_error "Failed to patch ro.adb.secure in prop.default"
        return 1
    }
    grep -q '^ro\.debuggable=1$' "$prop" && ! grep -q '^ro\.debuggable=0$' "$prop" || {
        log_error "Failed to patch ro.debuggable in prop.default"
        return 1
    }

    log_info "Patched init.rc and prop.default for root ADB"
}

patch_bootstrap() {
    local init_rc="${PATCH_DIR}/init.rc"

    cat >> "$init_rc" <<'EOF'

service serpent /system/bin/serpent-bootstrap
    oneshot
    seclabel u:r:recovery:s0
EOF

    log_info "Added serpent bootstrap service to init.rc"
}

# Leave recovery as an ADB-only environment: disable the stock recovery UI so
# serpent_ui owns /dev/dri/card0 from boot. ADB comes from patch_adbd() and
# the property triggers, both independent of the recovery service.
patch_disable_recovery_ui() {
    local init_rc="${PATCH_DIR}/init.rc"

    awk '{ print; if ($0 == "service recovery /system/bin/recovery") print "    disabled" }' \
        "$init_rc" > "${init_rc}.new"
    mv "${init_rc}.new" "$init_rc"

    grep -A1 '^service recovery /system/bin/recovery$' "$init_rc" | grep -q '^    disabled$' || {
        log_error "Failed to disable recovery UI service in init.rc"
        return 1
    }

    log_info "Disabled recovery UI service (ADB-only recovery)"
}

patch_selinux_permissive() {
    magiskboot hexpatch "${PATCH_DIR}/init" \
        6f0b03941f04007100010054200080526f0b0394 \
        6f0b03941f00007100010054000080526f0b0394 || {
        log_error "Failed to patch SELinux setenforce in system/bin/init"
        return 1
    }

    log_info "Patched system/bin/init for SELinux permissive"
}

repack_recovery() {
    magiskboot cpio "${UNPACK_DIR}/ramdisk.cpio" \
        "add 0644 system/etc/init/hw/init.rc ${PATCH_DIR}/init.rc" \
        "add 0644 prop.default ${PATCH_DIR}/prop.default" \
        "add 0755 system/bin/init ${PATCH_DIR}/init" \
        "add 0755 system/bin/serpent-bootstrap ${SERPENT_DIR}/bootstrap.sh" || {
        log_error "Failed to update ramdisk.cpio"
        return 1
    }

    (cd "$UNPACK_DIR" && magiskboot repack "$RECOVERY_ORIG" "$RECOVERY_PATCHED") || {
        log_error "Failed to repack recovery image"
        return 1
    }

    local ramdisk_sz rec_bytes
    ramdisk_sz=$(od -An -t u4 -j 12 -N 4 "$RECOVERY_PATCHED" | tr -d ' \n')
    rec_bytes=$(( 4096 + ((ramdisk_sz + 4095) / 4096) * 4096 ))
    truncate -s "$rec_bytes" "$RECOVERY_PATCHED" || {
        log_error "Failed to trim ${RECOVERY_PATCHED} to ${rec_bytes} bytes"
        return 1
    }
    sync

    RECOVERY_PATCHED_SHA256=$(sha256sum "$RECOVERY_PATCHED" | cut -d' ' -f1)
    log_info "Repacked patched recovery to ${RECOVERY_PATCHED} (${rec_bytes} bytes, sha256: ${RECOVERY_PATCHED_SHA256})"
}

prepare_gpt() {
    gpt_rename \
        --primary "${BACKUP_DIR}/gpt_primary.bin" \
        --backup "${BACKUP_DIR}/gpt_backup.bin" \
        --old "vbmeta_a" \
        --new "zbmeta_a" \
        --out-primary "$GPT_PRIMARY_PATCHED" \
        --out-backup "$GPT_BACKUP_PATCHED" || {
        log_error "Failed to prepare patched GPT"
        return 1
    }
    sync

    log_info "Prepared patched GPT (vbmeta_a -> zbmeta_a)"
}

_copy_dep() {
    local src="$1" dst="$2"
    if [ ! -e "$src" ]; then
        log_error "Missing required dependency on device: ${src}"
        return 1
    fi
    mkdir -p "$(dirname "$dst")"
    cp -L "$src" "$dst" || {
        log_error "Failed to copy dependency: ${src} -> ${dst}"
        return 1
    }
}

harvest_deps() {
    local deps_dir="${PAYLOAD_STAGE}/stage2/deps"
    local f icu_count=0

    _copy_dep /vendor/bin/qseecomd "${deps_dir}/vendor/bin/qseecomd" || return 1

    for f in \
        librpmb.so libgpt.so libssd.so libsecureui.so \
        libdrmtime.so libdrmfs.so libqisl.so libGPreqcancel.so \
        libspl.so libops.so \
        libQSEEComAPI.so libGPreqcancel_svc.so libStDrvInt.so \
        libdiag.so libdisplayconfig.qti.so libdrm.so \
        libsecureui_svcsock.so libtime_genoff.so \
        vendor.display.config@1.0.so vendor.display.config@2.0.so \
        vendor.qti.hardware.tui_comm@1.0.so
    do
        _copy_dep "/vendor/lib64/${f}" "${deps_dir}/vendor/lib64/${f}" || return 1
    done

    mkdir -p "${deps_dir}/overrides"
    cp "${deps_dir}/vendor/lib64/libGPreqcancel.so" "${deps_dir}/overrides/libGPreqcancel.so.1" || return 1

    for f in \
        libc++.so libcutils.so libutils.so liblog.so \
        libbase.so libvndksupport.so libion.so \
        libdmabufheap.so libxml2.so libbinder.so libhidlbase.so \
        libapexsupport.so libdl_android.so
    do
        _copy_dep "/system/lib64/${f}" "${deps_dir}/system/lib64/${f}" || return 1
    done

    _copy_dep /apex/com.android.runtime/bin/linker64 "${deps_dir}/apex/com.android.runtime/bin/linker64" || return 1
    for f in libc.so libm.so libdl.so libdl_android.so; do
        _copy_dep "/apex/com.android.runtime/lib64/bionic/${f}" \
            "${deps_dir}/apex/com.android.runtime/lib64/bionic/${f}" || return 1
    done

    for f in libandroidicu.so libicuuc.so libicui18n.so; do
        _copy_dep "/apex/com.android.i18n/lib64/${f}" \
            "${deps_dir}/apex/com.android.i18n/lib64/${f}" || return 1
    done

    for f in /apex/com.android.i18n/etc/icu/*.dat; do
        if [ -e "$f" ]; then
            _copy_dep "$f" "${deps_dir}/apex/com.android.i18n/etc/icu/$(basename "$f")" || return 1
            icu_count=$((icu_count + 1))
        fi
    done
    if [ "$icu_count" -eq 0 ]; then
        log_error "No ICU .dat file found in /apex/com.android.i18n/etc/icu"
        return 1
    fi

    chmod -R a+rX "$deps_dir"
    chmod 755 "${deps_dir}/vendor/bin/qseecomd" "${deps_dir}/apex/com.android.runtime/bin/linker64"
    log_info "Harvested qseecomd dependencies into ${deps_dir}"
}

pack_payload() {
    rm -rf "$PAYLOAD_STAGE"
    mkdir -p "$PAYLOAD_STAGE"

    cp -r "${SERPENT_DIR}/stage2" "${PAYLOAD_STAGE}/stage2"
    cp "${SERPENT_DIR}/common.sh" "${PAYLOAD_STAGE}/common.sh"
    cp -r "$BACKUP_DIR" "${PAYLOAD_STAGE}/backup"
    harvest_deps || return 1

    # Tell stage2 whether this is an unlock or a lock boot. For lock boots,
    # stage1 already verified every logical + physical partition on the device;
    # carry that result in the payload so stage2 can trust it (the payload is
    # SHA-verified by bootstrap.sh before run.sh executes).
    printf '%s\n' "${SERPENT_ACTION:-unlock}" > "${PAYLOAD_STAGE}/stage2/action"
    if [ "${SERPENT_ACTION:-unlock}" = "lock" ]; then
        printf 'full %s\n' "$(stock_manifest_sha "${SERPENT_DIR}/stage2/stock_hashes.txt")" \
            > "${PAYLOAD_STAGE}/stage2/stock_verified"
        log_info "Embedded stage1 full stock verification in payload"
    fi

    tar -cf - -s --mtime="@0" --owner=0 --group=0 --numeric-owner -C "$PAYLOAD_STAGE" stage2 common.sh backup \
        | gzip -c > "$PAYLOAD_ARCHIVE" || {
        log_error "Failed to create tail payload archive"
        return 1
    }

    PAYLOAD_SIZE=$(stat -c %s "$PAYLOAD_ARCHIVE")
    PAYLOAD_SHA256=$(sha256sum "$PAYLOAD_ARCHIVE" | cut -d' ' -f1)

    {
        printf '%s\nSIZE=%s\nSHA256=%s\n' "$TRAILER_MAGIC" "$PAYLOAD_SIZE" "$PAYLOAD_SHA256"
        dd if=/dev/zero bs="$TRAILER_BYTES" count=1 status=none
    } | head -c "$TRAILER_BYTES" > "$PAYLOAD_TRAILER"

    local total_sectors rec_size rec_sectors payload_sectors
    total_sectors=$(blockdev --getsz "$RECOVERY_DEV")
    rec_size=$(stat -c %s "$RECOVERY_PATCHED")
    rec_sectors=$(( (rec_size + 511) / 512 ))
    payload_sectors=$(( (PAYLOAD_SIZE + 511) / 512 ))

    if [ $((rec_sectors + payload_sectors + 1)) -gt "$total_sectors" ]; then
        log_error "Patched recovery (${rec_sectors}s) + payload (${payload_sectors}s + 1s) exceeds ${RECOVERY_DEV} (${total_sectors}s)"
        return 1
    fi

    PAYLOAD_SKIP_SECTORS=$(( total_sectors - 1 - payload_sectors ))
    TRAILER_SKIP_SECTORS=$(( total_sectors - 1 ))
    sync

    log_info "Packed tail payload (${PAYLOAD_SIZE} bytes, sha256: ${PAYLOAD_SHA256})"
    log_debug "Layout on ${RECOVERY_DEV}: recovery=0..$((rec_sectors - 1)), payload=${PAYLOAD_SKIP_SECTORS}..$((TRAILER_SKIP_SECTORS - 1)), trailer=${TRAILER_SKIP_SECTORS}"
}

run_prepare() {
    PREPARE_DIR="${WORK_DIR}/prepare"
    UNPACK_DIR="${PREPARE_DIR}/unpack"
    PATCH_DIR="${PREPARE_DIR}/files"
    PAYLOAD_STAGE="${PREPARE_DIR}/payload_stage"
    RECOVERY_ORIG="${BACKUP_DIR}/recovery${SLOT}.img"
    RECOVERY_PATCHED="${WORK_DIR}/recovery_patched.img"
    GPT_PRIMARY_PATCHED="${WORK_DIR}/gpt_primary_patched.bin"
    GPT_BACKUP_PATCHED="${WORK_DIR}/gpt_backup_patched.bin"
    PAYLOAD_ARCHIVE="${WORK_DIR}/payload.tar.gz"
    PAYLOAD_TRAILER="${WORK_DIR}/payload_trailer.bin"

    unpack_recovery
    patch_adbd
    patch_bootstrap
    patch_disable_recovery_ui
    patch_selinux_permissive
    repack_recovery
    prepare_gpt
    pack_payload
}
