#!/usr/bin/env bash
set -euo pipefail

HOLD="${SERPENT_HOLD:-0}"
for arg in "$@"; do
    case "$arg" in
        --hold) HOLD=1 ;;
        -h|--help)
            echo "usage: $0 [--hold]" >&2
            exit 0
            ;;
        *)
            echo "unknown option: $arg" >&2
            echo "usage: $0 [--hold]" >&2
            exit 2
            ;;
    esac
done

sha256_file() {
    if command -v sha256sum >/dev/null 2>&1; then
        sha256sum "$1" | cut -d' ' -f1
    else
        shasum -a 256 "$1" | cut -d' ' -f1
    fi
}

VERSION=$(tr -d ' \t\r\n' < VERSION)
MAGISK_VER="v31.1"
MAGISK_URL="https://github.com/topjohnwu/Magisk/releases/download/${MAGISK_VER}/Magisk-${MAGISK_VER}.apk"
MAGISKBOOT_SHA256="97e9ec75731103d31c9e1effca7a50c6444309ce8f78c2ec27e9fe721da4bb54"
CACHE_DIR="cache"
MAGISKBOOT_CACHE="${CACHE_DIR}/magiskboot-${MAGISK_VER}"

NDK="${ANDROID_NDK_HOME:-/opt/homebrew/share/android-ndk}"
HOST_OS=$(uname -s)
case "$HOST_OS" in
    Darwin) HOST_TAG="darwin-x86_64" ;;
    Linux)  HOST_TAG="linux-x86_64" ;;
    *)      HOST_TAG="" ;;
esac

TOOLCHAIN="${NDK}/toolchains/llvm/prebuilt/${HOST_TAG}"
if [ -z "$HOST_TAG" ] || [ ! -d "$TOOLCHAIN" ]; then
    TOOLCHAIN=$(find "${NDK}/toolchains/llvm/prebuilt" -mindepth 1 -maxdepth 1 -type d 2>/dev/null | head -n 1 || true)
fi
CC="${TOOLCHAIN}/bin/aarch64-linux-android29-clang"
if [ ! -x "$CC" ]; then
    echo "build.sh: Android NDK compiler not found at ${CC}" >&2
    echo "Set ANDROID_NDK_HOME to your Android NDK installation." >&2
    exit 1
fi

rm -rf out serpent
cp -r src out
cp VERSION out/VERSION
rm -rf out/tools out/stage2/hold
find out -name '.DS_Store' -delete
mkdir -p out/stage1/bin out/stage2/bin out/stage2/lib "$CACHE_DIR"

if [ "$HOLD" = "1" ]; then
    printf 'Diagnostic hold enabled by build.sh\n' > out/stage2/hold
    echo "build.sh: WARNING — diagnostic hold enabled (stage2 will not wipe or reboot)" >&2
fi

if [ ! -f "$MAGISKBOOT_CACHE" ]; then
    apk_tmp="${CACHE_DIR}/Magisk-${MAGISK_VER}.apk"
    curl -fsSL "$MAGISK_URL" -o "$apk_tmp"
    unzip -p "$apk_tmp" lib/arm64-v8a/libmagiskboot.so > "$MAGISKBOOT_CACHE"
    rm -f "$apk_tmp"
fi

if [ "$(sha256_file "$MAGISKBOOT_CACHE")" != "$MAGISKBOOT_SHA256" ]; then
    echo "build.sh: magiskboot SHA-256 mismatch for ${MAGISKBOOT_CACHE}" >&2
    exit 1
fi
cp "$MAGISKBOOT_CACHE" out/stage1/bin/magiskboot
chmod +x out/stage1/bin/magiskboot

"$CC" -Os -static -ffunction-sections -fdata-sections -Wl,--gc-sections -Wl,--strip-all -Wall -Wextra src/tools/gpt_rename.c -o out/stage1/bin/gpt_rename
chmod +x out/stage1/bin/gpt_rename

"$CC" -Os -static -ffunction-sections -fdata-sections -Wl,--gc-sections -Wl,--strip-all -Wall -Wextra src/tools/devinfotool.c -o out/stage2/bin/devinfotool
chmod +x out/stage2/bin/devinfotool

"$CC" -Os -static -ffunction-sections -fdata-sections -Wl,--gc-sections -Wl,--strip-all -Wall -Wextra src/tools/bcb.c -o out/stage2/bin/bcb
chmod +x out/stage2/bin/bcb

# serpent_ui draws with DRM dumb buffers + the ramdisk's minui font atlas
# (decoded via libpng.so) + evdev input. Dynamic only for dlopen(libpng.so);
# libpng.so and libz.so already live in the ramdisk, so no payload cost.
"$CC" -Os -ffunction-sections -fdata-sections -Wl,--gc-sections \
    -Wl,--strip-all -Wall -Wextra src/tools/serpent_ui.c -o out/stage2/bin/serpent_ui
chmod +x out/stage2/bin/serpent_ui

"$CC" -Os -shared -fPIC -Wl,--strip-all -Wall -Wextra src/tools/logshim.c -o out/stage2/lib/logshim.so
chmod 644 out/stage2/lib/logshim.so

ln -s out serpent
COPYFILE_DISABLE=1 tar -chzf serpent.tar.gz serpent
rm serpent

# Build self-extracting single-file serpent.sh
TAR_SHA256=$(sha256_file serpent.tar.gz)
PAYLOAD_LINE=$(( $(wc -l < dist/stub.sh) + 1 ))
sed \
    -e "s/@@SHA256@@/${TAR_SHA256}/" \
    -e "s/@@LINE@@/${PAYLOAD_LINE}/" \
    dist/stub.sh > serpent.sh
cat serpent.tar.gz >> serpent.sh
chmod 755 serpent.sh

# Assemble end-user release bundle
RELEASE_TAG="v${VERSION}"
[ "$HOLD" = "1" ] && RELEASE_TAG="${RELEASE_TAG}-hold"
RELEASE_DIR="release"
STAGE_NAME="serpent-${RELEASE_TAG}"
STAGE_DIR="${RELEASE_DIR}/${STAGE_NAME}"
ZIP_PATH="${RELEASE_DIR}/${STAGE_NAME}.zip"

rm -rf "$STAGE_DIR" "$ZIP_PATH"
mkdir -p "$STAGE_DIR"
cp serpent.sh "$STAGE_DIR/serpent.sh"
cp dist/serpent-adb.sh "$STAGE_DIR/serpent-adb.sh"
cp dist/serpent-adb.bat "$STAGE_DIR/serpent-adb.bat"
chmod 755 "$STAGE_DIR/serpent.sh" "$STAGE_DIR/serpent-adb.sh"
[ -f README.md ] && cp README.md "$STAGE_DIR/README.md"
[ -f LICENSE ] && cp LICENSE "$STAGE_DIR/LICENSE"
[ -f THIRD_PARTY_LICENSES.md ] && cp THIRD_PARTY_LICENSES.md "$STAGE_DIR/THIRD_PARTY_LICENSES.md"

(
    cd "$STAGE_DIR"
    : > SHA256SUMS.txt
    for f in serpent.sh serpent-adb.sh serpent-adb.bat; do
        printf '%s  %s\n' "$(sha256_file "$f")" "$f" >> SHA256SUMS.txt
    done
)

(
    cd "$RELEASE_DIR"
    zip -q -r "${STAGE_NAME}.zip" "$STAGE_NAME"
)
rm -rf "$STAGE_DIR"

echo "build.sh: built serpent.tar.gz, serpent.sh, and ${ZIP_PATH}" >&2
